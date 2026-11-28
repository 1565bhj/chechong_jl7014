#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/timer.h"
#include "app_main.h"
#include "audio_enc/audio_enc.h"
#include "audio_dec/audio_dec_bt.h"
#include "aec_user.h"
#include "tone_player.h"
#include "xianchong_mic_capture.h"
#include "xianchong_residual_echo.h"

#define MIC_RATE           16000u
#define TONE_LEAD_MS         400u
#define MIC_CAPTURE_MS      6000u
#define MIC_FRAMES         (MIC_RATE * MIC_CAPTURE_MS / 1000u)
#define ADC_CHANNELS            2u
#define TONE_AT_FRAME      (MIC_RATE * TONE_LEAD_MS / 1000u)
#define MIC_GAIN               8
#define REF_GAIN               0
#define AEC_EXPORT_REF_GAIN    8
#define MIC_PREPARE_MS      1000u
#define MIC_TICK_MS           20u
#define MIC_EXPORT_BYTES      64u
#define MIC_TIMING_MARGIN_MS 100u

// BR28 tone.cfg has six G.729 digit prompts with ~4.3 s of encoded speech.
static const char *speech_list[] = {
    TONE_NUM_1, TONE_NUM_2, TONE_NUM_3, TONE_NUM_4, TONE_NUM_5, TONE_NUM_6, NULL
};
enum test_case { PLAY_ONLY, DOUBLE_TALK, NEAR_ONLY, QUIET, CASE_COUNT };
static const char *const case_names[] = { "play_only", "double_talk", "near_only", "quiet" };
static enum test_case scenario;

struct export_frame {
    s16 mic0;
    s16 pg8;
    s16 aec;
};
static struct export_frame export_frames[XIANCHONG_AEC_FRAME_SAMPLES];
static s16 near_input[XIANCHONG_AEC_FRAME_SAMPLES];
static s16 far_input[XIANCHONG_AEC_FRAME_SAMPLES];
static s16 linear_output[XIANCHONG_AEC_FRAME_SAMPLES];
#define EXPORT_HOP_BYTES   (XC_RESIDUAL_HOP * sizeof(struct export_frame))
_Static_assert(sizeof(struct export_frame) == 6 &&
               MIC_FRAMES % XIANCHONG_AEC_FRAME_SAMPLES == 0 &&
               XIANCHONG_AEC_FRAME_SAMPLES % XC_RESIDUAL_HOP == 0 &&
               XC_RESIDUAL_DELAY % XC_RESIDUAL_HOP == 0 &&
               EXPORT_HOP_BYTES % MIC_EXPORT_BYTES == 0, "unaligned AEC export");

enum capture_phase { IDLE, SELF_TEST, WARMING, RECORDING, REF_DIAG, EXPORTING };
static enum capture_phase phase;
static u8 shutting_down;
static u32 capture_id;
static u16 timer_id;
static u32 started_at;
static u32 offset;
static u32 crc;
static u32 export_ref_clipped;
static u32 export_aec_changed;
static void *residual_state;
static u32 residual_input_frame, residual_compute_ms, residual_max_hop_ms;
static s16 *samples;
static struct audio_adc_output_hdl output;
static u32 tone_request_frame;
static u32 tone_end_frame;
static u8 tone_interrupted;

// Use the first wake after boot for a known echo. One frame per timer tick keeps
// power-key and call events responsive while using the same AEC as real captures.
enum { TEST_DELAY = 16, WINDOW_BLOCKS = 64, ECHO_WINDOWS = 5, NEAR_WINDOWS = 2 };
static u8 selftest_done;
static struct {
    u32 random;
    s16 delay[TEST_DELAY];
    unsigned blocks;
    const char *echo_result;
    struct {
        u64 ref_power, mic_power, out_power, error_power;
        unsigned changed, converged_blocks;
    } window;
} test;
_Static_assert(XIANCHONG_AEC_FRAME_SAMPLES % TEST_DELAY == 0, "echo delay ring");

// Sum of 256 squared s16 samples at -45 dBFS, rounded up.
#define REF_GATE_POWER 8692403u
_Static_assert(XIANCHONG_AEC_FRAME_SAMPLES == 256, "reference gate block size");
static struct {
    int gain;
    u32 frame, gate_blocks, changed, changed_total, clip_total, converged;
    u64 ref_power, mic_power, out_power;
    u32 last_gate_frame;
    int main_db10, shadow_db10;
} ref_diag;

// The app_core timer owns the session; the ADC callback only copies frames.
static volatile u8 collecting;
static volatile u8 invalid_block;
static volatile u8 adc_preempted;
static volatile u32 captured;
static u32 first_block_ms;
static u32 last_block_ms;
static u32 max_gap_ms;
static u32 block_count;

static void mic_input(void *priv, s16 *data, int len)
{
    if (!data && !len) {  // The shared ADC has been reclaimed by another client.
        adc_preempted = 1;
        return;
    }
    if (!collecting || captured == MIC_FRAMES) {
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

    // The SDK reports len per channel and interleaves MIC0 then PG8 in memory.
    u32 count = MIN((u32)len / sizeof(s16), MIC_FRAMES - captured);
    memcpy(samples + captured * ADC_CHANNELS, data, count * ADC_CHANNELS * sizeof(s16));
    captured += count;
}

static void release_capture(void)
{
    if (phase == WARMING || phase == RECORDING) {
        collecting = 0;
        xianchong_adc_pair_close(&output);
        if (tone_request_frame && !tone_end_frame) {
            tone_play_stop_by_path((char *)speech_list[0]);
        }
    } else if (phase == EXPORTING || phase == SELF_TEST || phase == REF_DIAG) {
        xianchong_aec_close();
    }
    phase = IDLE;
    if (timer_id) {
        sys_timer_del(timer_id);
        timer_id = 0;
    }
    free(samples);
    samples = NULL;
    free(residual_state);
    residual_state = NULL;
}

static void abort_capture(const char *reason)
{
    if (phase == SELF_TEST) {
        printf("[AEC-TEST] ABORT reason=%s blocks=%u\n", reason, test.blocks);
        release_capture();
        return;
    }
    release_capture();
    printf("[MIC] ABORT id=%u reason=%s\n", capture_id, reason);
}

// Keep the input and its power before the vendor call, whose PCM arguments
// are mutable. Use a separate output buffer just like the microphone path.
static void selftest_input(int echo)
{
    for (unsigned i = 0; i < XIANCHONG_AEC_FRAME_SAMPLES; i++) {
        test.random = test.random * 1664525u + 1013904223u;
        int noise = (int)(test.random >> 18) - 8192;
        int ref = echo ? noise : 0;
        int mic = echo ? test.delay[i % TEST_DELAY] / 2 : noise / 2;
        test.delay[i % TEST_DELAY] = ref;
        far_input[i] = ref;
        near_input[i] = mic;
        export_frames[i].mic0 = mic;
        linear_output[i] = (s16)~mic;
        test.window.ref_power += ref * ref;
        test.window.mic_power += mic * mic;
    }
}

static int erle_db10(float db)
{
    // Reserve a sentinel for a non-finite or implausible vendor metric.
    return (db >= -200.f && db <= 200.f) ? (int)(db * 10.f) : -9999;
}

// Each caller has already detached the ADC or closed the preceding AEC
// session. A zero probe_gain starts a fresh session for three-track export.
static void start_aec_pass(int probe_gain)
{
    int err = xianchong_aec_open();
    if (err) {
        printf("[MIC] AEC open result=%d\n", err);
        phase = IDLE;
        abort_capture("aec_open");
        return;
    }
    if (probe_gain) {
        phase = REF_DIAG;
        memset(&ref_diag, 0, sizeof(ref_diag));
        ref_diag.gain = probe_gain;
        ref_diag.main_db10 = ref_diag.shadow_db10 = -9999;
        printf("[AEC-REF] BEGIN id=%u gain=%d\n", capture_id, probe_gain);
        return;
    }
    phase = EXPORTING;
    unsigned state_bytes = xc_residual_bytes();
    residual_state = malloc(state_bytes);
    if (!residual_state) {
        printf("[MIC] RES id=%u state_bytes=%u\n", capture_id, state_bytes);
        abort_capture("residual_no_ram");
        return;
    }
    xc_residual_init(residual_state);
    residual_input_frame = residual_compute_ms = residual_max_hop_ms = 0;
    offset = 0;
    crc = 0xffffffffu;
    export_ref_clipped = 0;
    export_aec_changed = 0;
    printf("[MIC] AEC id=%u case=%s end_callback_frame=%u block=%u\n",
           capture_id, case_names[scenario], tone_end_frame, (unsigned)XIANCHONG_AEC_FRAME_SAMPLES);
    printf("[MIC] RES id=%u postfilter=v4 hop=%u delay=%u state_bytes=%u\n",
           capture_id, (unsigned)XC_RESIDUAL_HOP, (unsigned)XC_RESIDUAL_DELAY, state_bytes);
    printf("[MIC] BEGIN id=%u rate=%u samples=%u channels=3 order=mic0,pg8,aec aec_ref_gain=%u postfilter=v4\n",
           capture_id, MIC_RATE, MIC_FRAMES, (unsigned)AEC_EXPORT_REF_GAIN);
}

static s16 scale_aec_reference(int raw, int gain, u32 *clipped)
{
    int scaled = raw * gain;
    *clipped += scaled < -32768 || scaled > 32767;
    return MAX(-32768, MIN(32767, scaled));
}

// Keep the diagnostic call frame out of the common timer's other branches.
static __attribute__((noinline)) void reference_diag_tick(void)
{
    const unsigned block = XIANCHONG_AEC_FRAME_SAMPLES;
    const s16 *raw = samples + ref_diag.frame * ADC_CHANNELS;
    u64 ref_power = 0;
    for (unsigned i = 0; i < block; i++) {
        int ref = raw[2 * i + 1];
        ref_power += ref * ref;
        far_input[i] = scale_aec_reference(ref, ref_diag.gain, &ref_diag.clip_total);
        near_input[i] = raw[2 * i];
    }
    int gated = ref_diag.frame >= MIC_RATE * 2 && ref_diag.frame + block <= MIC_RATE * 9 / 2 &&
                ref_power >= REF_GATE_POWER;
    struct xianchong_aec_status status;
    if (xianchong_aec_process_with_status(near_input, far_input, linear_output, gated ? &status : NULL)) {
        abort_capture("aec_process");
        return;
    }
    unsigned changed = 0;
    for (unsigned i = 0; i < block; i++) {
        int mic = raw[2 * i];
        int out = linear_output[i];
        changed += out != mic;
        if (gated) {
            ref_diag.mic_power += mic * mic;
            ref_diag.out_power += out * out;
        }
    }
    ref_diag.changed_total += changed;
    if (gated) {
        ref_diag.gate_blocks++;
        ref_diag.changed += changed;
        ref_diag.converged += status.converged != 0;
        ref_diag.ref_power += ref_power;
        ref_diag.last_gate_frame = ref_diag.frame;
        ref_diag.main_db10 = erle_db10(status.main_erle_db);
        ref_diag.shadow_db10 = erle_db10(status.shadow_erle_db);
    }
    ref_diag.frame += block;
    if (ref_diag.frame != MIC_FRAMES) {
        return;
    }
    unsigned gated_samples = ref_diag.gate_blocks * block;
    unsigned divisor = gated_samples ? gated_samples : 1;
    printf("[AEC-REF] RESULT id=%u gain=%d gate_blocks=%u raw_ref_ms=%u mic_ms=%u out_ms=%u "
           "changed=%u changed_total=%u clip_total=%u converged=%u last_gate_frame=%u main_db10=%d shadow_db10=%d\n",
           capture_id, ref_diag.gain, ref_diag.gate_blocks, (u32)(ref_diag.ref_power / divisor),
           (u32)(ref_diag.mic_power / divisor), (u32)(ref_diag.out_power / divisor),
           ref_diag.changed, ref_diag.changed_total, ref_diag.clip_total, ref_diag.converged,
           ref_diag.last_gate_frame, ref_diag.main_db10, ref_diag.shadow_db10);
    xianchong_aec_close();
    start_aec_pass(ref_diag.gain == 1 ? AEC_EXPORT_REF_GAIN : 0);
}

static void selftest_tick(void)
{
    const unsigned window_samples = WINDOW_BLOCKS * XIANCHONG_AEC_FRAME_SAMPLES;
    int echo = test.blocks < ECHO_WINDOWS * WINDOW_BLOCKS;
    struct xianchong_aec_status status;
    selftest_input(echo);
    if (xianchong_aec_process_with_status(near_input, far_input, linear_output, &status)) {
        abort_capture("aec_process");
        return;
    }
    for (unsigned i = 0; i < XIANCHONG_AEC_FRAME_SAMPLES; i++) {
        int out = linear_output[i];
        int error = out - export_frames[i].mic0;  // |synthetic mic| <= 4096
        test.window.out_power += out * out;
        test.window.error_power += error * error;
        test.window.changed += error != 0;
    }
    test.window.converged_blocks += status.converged != 0;
    test.blocks++;
    if (test.blocks % WINDOW_BLOCKS) {
        return;
    }
    unsigned window = test.blocks / WINDOW_BLOCKS;
    printf("[AEC-TEST] WINDOW n=%u stage=%s ref_ms=%u mic_ms=%u out_ms=%u err_ms=%u "
           "changed=%u converged_blocks=%u main_db10=%d shadow_db10=%d\n",
           window, echo ? "echo" : "near", (unsigned)(test.window.ref_power / window_samples),
           (unsigned)(test.window.mic_power / window_samples), (unsigned)(test.window.out_power / window_samples),
           (unsigned)(test.window.error_power / window_samples), test.window.changed,
           test.window.converged_blocks, erle_db10(status.main_erle_db), erle_db10(status.shadow_erle_db));

    if (window == ECHO_WINDOWS) {
        test.echo_result = "weak";
        if (!test.window.changed) {
            test.echo_result = "unchanged";
        } else if (test.window.out_power * 4 <= test.window.mic_power) {
            test.echo_result = "attenuated";
        }
    }
    if (window == ECHO_WINDOWS + NEAR_WINDOWS) {
        const char *near_result = test.window.error_power * 100 <= test.window.mic_power ? "preserved" : "altered";
        printf("[AEC-TEST] END echo=%s near=%s blocks=%u\n", test.echo_result, near_result, test.blocks);
        selftest_done = 1;
        release_capture();
        return;
    }
    memset(&test.window, 0, sizeof(test.window));
}

// Each vendor call consumes a full block; preserve its output across V4 hops.
static int process_linear_block(u32 start_frame)
{
    const s16 *raw = samples + start_frame * ADC_CHANNELS;
    for (unsigned i = 0; i < XIANCHONG_AEC_FRAME_SAMPLES; i++) {
        near_input[i] = *raw++;
        far_input[i] = scale_aec_reference(*raw++, AEC_EXPORT_REF_GAIN, &export_ref_clipped);
    }
    return xianchong_aec_process(near_input, far_input, linear_output);
}

// One hop per app_core tick. Keep the ADC pair intact so the delayed output
// and raw track samples can be exported at the same original sample index.
static int prepare_export_hop(void)
{
    u32 start = residual_input_frame;
    const s16 *linear = NULL;
    const s16 *reference = NULL;
    if (start < MIC_FRAMES) {
        unsigned within_block = start % XIANCHONG_AEC_FRAME_SAMPLES;
        if (!within_block && process_linear_block(start)) {
            return -1;
        }
        for (unsigned i = 0; i < XC_RESIDUAL_HOP; i++) {
            near_input[i] = samples[(start + i) * ADC_CHANNELS + 1];
        }
        reference = near_input;
        linear = linear_output + within_block;
    }
    u32 begin = timer_get_ms();
    xc_residual_process(residual_state, linear, reference, far_input);
    u32 elapsed = timer_get_ms() - begin;
    residual_compute_ms += elapsed;
    residual_max_hop_ms = MAX(residual_max_hop_ms, elapsed);
    residual_input_frame += XC_RESIDUAL_HOP;
    if (start < XC_RESIDUAL_DELAY) {
        return 0;
    }
    const s16 *raw = samples + (start - XC_RESIDUAL_DELAY) * ADC_CHANNELS;
    for (unsigned i = 0; i < XC_RESIDUAL_HOP; i++) {
        export_frames[i].mic0 = *raw++;
        export_frames[i].pg8 = *raw++;
        export_frames[i].aec = far_input[i];
        export_aec_changed += far_input[i] != export_frames[i].mic0;
    }
    return 1;
}

static void export_chunk(void)
{
    static const char hex[] = "0123456789ABCDEF";
    const u32 total = MIC_FRAMES * sizeof(struct export_frame);
    u32 block_offset = offset % EXPORT_HOP_BYTES;
    if (!block_offset) {
        int ready = prepare_export_hop();
        if (ready < 0) {
            abort_capture("aec_process");
            return;
        }
        if (!ready) {
            return;
        }
    }
    const u8 *bytes = (const u8 *)export_frames + block_offset;
    // The app_core timer owns this buffer for the synchronous log write.
    static char line[MIC_EXPORT_BYTES * 2 + 1];
    u32 len = MIN(MIC_EXPORT_BYTES, total - offset);

    for (u32 i = 0; i < len; i++) {
        u8 value = bytes[i];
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
        printf("[MIC] RES END id=%u postfilter=v4 hops=%u compute_ms=%u max_hop_ms=%u\n",
               capture_id, residual_input_frame / (unsigned)XC_RESIDUAL_HOP,
               residual_compute_ms, residual_max_hop_ms);
        printf("[MIC] REF id=%u aec_ref_gain=%u clip_total=%u changed_total=%u\n",
               capture_id, (unsigned)AEC_EXPORT_REF_GAIN, export_ref_clipped, export_aec_changed);
        printf("[MIC] END id=%u bytes=%u crc32=%08x\n", capture_id, total, ~crc);
        scenario = (scenario + 1) % CASE_COUNT;
        release_capture();
    }
}

// The tone player dispatches this callback to the requesting app_core task.
static void test_tone_done(void *priv, int interrupted)
{
    if ((u32)priv == capture_id && phase == RECORDING) {
        tone_end_frame = captured;
        tone_interrupted = interrupted != 0;
    }
}

static void capture_tick(void *priv)
{
    if (app_var.goto_poweroff_flag) {
        xianchong_mic_capture_shutdown();
        return;
    }
    if (phase == SELF_TEST) {
        if (bt_audio_is_running() || tone_get_status()) {
            abort_capture("audio_busy");
        } else {
            selftest_tick();
        }
        return;
    }
    if (phase == EXPORTING) {
        export_chunk();
        return;
    }
    if (phase == REF_DIAG) {
        if (bt_audio_is_running() || tone_get_status()) {
            abort_capture("audio_busy");
        } else {
            reference_diag_tick();
        }
        return;
    }
    if (adc_preempted && captured < MIC_FRAMES) {
        abort_capture("adc_preempted");
        return;
    }
    if (bt_audio_is_running() || (tone_get_status() && (!tone_request_frame || tone_end_frame))) {
        abort_capture("audio_busy");
        return;
    }

    u32 elapsed = timer_get_ms() - started_at;
    if (phase == WARMING && elapsed >= MIC_PREPARE_MS) {
        printf("[MIC] RECORD id=%u case=%s duration_ms=%u mic_gain=%u ref_gain=%u\n",
               capture_id, case_names[scenario], MIC_CAPTURE_MS, (unsigned)MIC_GAIN, (unsigned)REF_GAIN);
        started_at = timer_get_ms();
        phase = RECORDING;
        collecting = 1;
    } else if (phase == RECORDING) {
        if (invalid_block) {
            abort_capture("invalid_adc_block");
        } else if (tone_interrupted) {
            abort_capture("tone_interrupted");
        } else if (scenario <= DOUBLE_TALK && !tone_request_frame && captured >= TONE_AT_FRAME) {
            tone_request_frame = captured;
            if (tone_request_frame > TONE_AT_FRAME + MIC_RATE / 10) {
                abort_capture("late_tone_request");
                return;
            }
            int err = tone_play_with_callback_by_list(speech_list, 1, test_tone_done, (void *)capture_id);
            printf("[MIC] SPEAKER id=%u digits=1-6 request_frame=%u result=%d\n",
                   capture_id, tone_request_frame, err);
            if (err) {
                abort_capture("tone_request");
            }
        } else if (captured == MIC_FRAMES) {
            collecting = 0;
            u32 span = last_block_ms - first_block_ms;
            printf("[MIC] ADC id=%u blocks=%u span_ms=%u max_gap_ms=%u\n",
                   capture_id, block_count, span, max_gap_ms);
            // This clock check catches gross rate changes or long ADC stalls.
            if (span < MIC_CAPTURE_MS - MIC_TIMING_MARGIN_MS ||
                span > MIC_CAPTURE_MS + MIC_TIMING_MARGIN_MS ||
                max_gap_ms > MIC_TIMING_MARGIN_MS) {
                abort_capture("adc_timing");
                return;
            }
            // The SDK can report a normal end even if decoder start failed.
            // Require a plausible interval and leave at least 100 ms of quiet tail.
            if (scenario <= DOUBLE_TALK &&
                (tone_end_frame < tone_request_frame + MIC_RATE * 4 ||
                 tone_end_frame > MIC_FRAMES - MIC_RATE / 10)) {
                abort_capture("tone_timing");
                return;
            }
            xianchong_adc_pair_close(&output);
            start_aec_pass(scenario == PLAY_ONLY ? 1 : 0);
        } else if (elapsed >= MIC_CAPTURE_MS + 500) {
            printf("[MIC] ADC timeout received=%u expected=%u\n", captured, MIC_FRAMES);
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
        if (phase == SELF_TEST) {
            puts("[AEC-TEST] busy\n");
        } else {
            printf("[MIC] busy id=%u\n", capture_id);
        }
        return;
    }
    if (!selftest_done) {
        if (bt_audio_is_running() || tone_get_status()) {
            puts("[AEC-TEST] ABORT reason=audio_busy blocks=0\n");
            return;
        }
        int err = xianchong_aec_open();
        if (err) {
            printf("[AEC-TEST] ABORT reason=aec_open result=%d blocks=0\n", err);
            return;
        }
        memset(&test, 0, sizeof(test));
        test.random = 1;
        phase = SELF_TEST;
        timer_id = sys_timer_add(NULL, capture_tick, MIC_TICK_MS);
        if (!timer_id) {
            abort_capture("no_timer");
            return;
        }
        printf("[AEC-TEST] BEGIN rate=%u block=%u delay_samples=%u gain=1/2 window_blocks=%u\n",
               MIC_RATE, (unsigned)XIANCHONG_AEC_FRAME_SAMPLES, (unsigned)TEST_DELAY, (unsigned)WINDOW_BLOCKS);
        return;
    }
    capture_id++;
    if (bt_audio_is_running() || tone_get_status()) {
        printf("[MIC] ABORT id=%u reason=audio_busy\n", capture_id);
        return;
    }
    samples = malloc(MIC_FRAMES * ADC_CHANNELS * sizeof(s16));
    if (!samples) {
        printf("[MIC] ABORT id=%u reason=no_ram\n", capture_id);
        return;
    }
    captured = 0;
    invalid_block = 0;
    adc_preempted = 0;
    max_gap_ms = 0;
    block_count = 0;
    tone_request_frame = 0;
    tone_end_frame = 0;
    tone_interrupted = 0;
    output.handler = mic_input;
    if (xianchong_adc_pair_open(&output, MIC_RATE, MIC_GAIN, REF_GAIN)) {
        abort_capture("adc_open");
        return;
    }
    phase = WARMING;
    started_at = timer_get_ms();
    timer_id = sys_timer_add(NULL, capture_tick, MIC_TICK_MS);
    if (!timer_id) {
        abort_capture("no_timer");
        return;
    }
    printf("[MIC] PREPARE id=%u case=%s wait_ms=%u\n", capture_id, case_names[scenario], MIC_PREPARE_MS);
}

void xianchong_mic_capture_shutdown(void)
{
    shutting_down = 1;
    if (phase != IDLE) {
        abort_capture("shutdown");
    }
}
#endif
