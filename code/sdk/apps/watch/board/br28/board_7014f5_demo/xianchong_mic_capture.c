#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/timer.h"
#include "app_main.h"
#include "audio_enc/audio_enc.h"
#include "audio_dec/audio_dec_bt.h"
#include "tone_player.h"
#include "xianchong_mic_capture.h"

#define MIC_RATE           16000u
#define MIC_SECONDS            3u
#define MIC_SAMPLES        (MIC_RATE * MIC_SECONDS)
#define MIC_GAIN               8
#define MIC_PREPARE_MS      1000u
#define MIC_TICK_MS           20u
#define MIC_EXPORT_BYTES      64u
#define MIC_TIMING_MARGIN_MS 100u

enum capture_phase { IDLE, WARMING, RECORDING, EXPORTING };
static enum capture_phase phase;
static u8 shutting_down;
static u32 capture_id;
static u16 timer_id;
static u32 started_at;
static u32 offset;
static u32 crc;
static s16 *samples;
static struct adc_mic_ch mic;
static struct audio_adc_output_hdl output;

// The app_core timer owns the session. The SDK serializes removal of this
// handler with any in-flight ADC callback before audio_mic_close returns.
static volatile u8 collecting;
static volatile u8 invalid_block;
static volatile u32 captured;
static u32 first_block_ms;
static u32 last_block_ms;
static u32 max_gap_ms;
static u32 block_count;

static void mic_input(void *priv, s16 *data, int len)
{
    if (!collecting || captured == MIC_SAMPLES) {
        return;
    }
    if (!data || len <= 0 || (len & 1)) {
        invalid_block = 1;
        return;
    }
    u32 now = timer_get_ms();
    if (!block_count) {
        first_block_ms = now;
    } else if (now - last_block_ms > max_gap_ms) {
        max_gap_ms = now - last_block_ms;
    }
    last_block_ms = now;
    block_count++;

    u32 count = MIN((u32)len / sizeof(s16), MIC_SAMPLES - captured);
    memcpy(samples + captured, data, count * sizeof(s16));
    captured += count;
}

static void release_capture(void)
{
    if (phase == WARMING || phase == RECORDING) {
        collecting = 0;
        audio_mic_close(&mic, &output);
    }
    phase = IDLE;
    if (timer_id) {
        sys_timer_del(timer_id);
        timer_id = 0;
    }
    free(samples);
    samples = NULL;
}

static void abort_capture(const char *reason)
{
    release_capture();
    printf("[MIC] ABORT id=%u reason=%s\n", capture_id, reason);
}

static void export_chunk(void)
{
    static const char hex[] = "0123456789ABCDEF";
    const u32 total = MIC_SAMPLES * sizeof(s16);
    const u8 *bytes = (const u8 *)samples;
    char line[MIC_EXPORT_BYTES * 2 + 1];
    u32 len = MIN(MIC_EXPORT_BYTES, total - offset);

    for (u32 i = 0; i < len; i++) {
        u8 value = bytes[offset + i];
        line[2 * i] = hex[value >> 4];
        line[2 * i + 1] = hex[value & 0xf];
        crc ^= value;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }
    line[2 * len] = '\0';
    printf("[MIC] DATA id=%u offset=%u hex=%s\n", capture_id, offset, line);
    offset += len;
    if (offset == total) {
        printf("[MIC] END id=%u bytes=%u crc32=%08x\n", capture_id, total, ~crc);
        release_capture();
    }
}

static void capture_tick(void *priv)
{
    if (app_var.goto_poweroff_flag) {
        xianchong_mic_capture_shutdown();
        return;
    }
    if (phase == EXPORTING) {
        export_chunk();
        return;
    }
    // Bluetooth calls may change the shared ADC rate. Keep calibration raw
    // and quiet, including when a call or a system tone starts mid-recording.
    if (bt_audio_is_running() || tone_get_status()) {
        abort_capture("audio_busy");
        return;
    }

    u32 elapsed = timer_get_ms() - started_at;
    if (phase == WARMING && elapsed >= MIC_PREPARE_MS) {
        printf("[MIC] SPEAK id=%u duration_ms=%u gain=%u\n",
               capture_id, MIC_SECONDS * 1000, (unsigned)MIC_GAIN);
        started_at = timer_get_ms();
        phase = RECORDING;
        collecting = 1;
    } else if (phase == RECORDING) {
        if (invalid_block) {
            abort_capture("invalid_adc_block");
        } else if (captured == MIC_SAMPLES) {
            collecting = 0;
            audio_mic_close(&mic, &output);
            phase = EXPORTING;
            u32 span = last_block_ms - first_block_ms;
            printf("[MIC] ADC id=%u blocks=%u span_ms=%u max_gap_ms=%u\n",
                   capture_id, block_count, span, max_gap_ms);
            // This clock check catches gross rate changes or long ADC stalls.
            if (span < MIC_SECONDS * 1000 - MIC_TIMING_MARGIN_MS ||
                span > MIC_SECONDS * 1000 + MIC_TIMING_MARGIN_MS ||
                max_gap_ms > MIC_TIMING_MARGIN_MS) {
                abort_capture("adc_timing");
                return;
            }
            offset = 0;
            crc = 0xffffffffu;
            printf("[MIC] BEGIN id=%u rate=%u samples=%u\n", capture_id, MIC_RATE, MIC_SAMPLES);
        } else if (elapsed >= MIC_SECONDS * 1000 + 500) {
            printf("[MIC] ADC timeout received=%u expected=%u\n", captured, MIC_SAMPLES);
            abort_capture("adc_timeout");
        }
    }
}

void xianchong_mic_capture_request(void)
{
    if (shutting_down || app_var.goto_poweroff_flag) {
        return;
    }
    if (phase != IDLE) {
        printf("[MIC] busy id=%u\n", capture_id);
        return;
    }
    capture_id++;
    if (bt_audio_is_running() || tone_get_status()) {
        printf("[MIC] ABORT id=%u reason=audio_busy\n", capture_id);
        return;
    }
    samples = malloc(MIC_SAMPLES * sizeof(s16));
    if (!samples) {
        printf("[MIC] ABORT id=%u reason=no_ram\n", capture_id);
        return;
    }
    captured = 0;
    invalid_block = 0;
    max_gap_ms = 0;
    block_count = 0;
    if (audio_mic_open(&mic, MIC_RATE, MIC_GAIN)) {
        abort_capture("adc_open");
        return;
    }
    phase = WARMING;
    output.handler = mic_input;
    audio_mic_add_output(&output);
    audio_mic_start(&mic);
    started_at = timer_get_ms();
    timer_id = sys_timer_add(NULL, capture_tick, MIC_TICK_MS);
    if (!timer_id) {
        abort_capture("no_timer");
        return;
    }
    printf("[MIC] PREPARE id=%u wait_ms=%u\n", capture_id, MIC_PREPARE_MS);
}

void xianchong_mic_capture_shutdown(void)
{
    shutting_down = 1;
    if (phase != IDLE) {
        abort_capture("shutdown");
    }
}
#endif
