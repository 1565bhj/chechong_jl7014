#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/timer.h"
#include "app_main.h"
#include "audio_config.h"
#include "audio_dec/audio_dec.h"
#include "audio_dec/audio_dec_bt.h"
#include "tone_player.h"
#include "xianchong_opus_play.h"

/* BR28 SDK profile 1 expects an 80-byte SILK packet and outputs 16 kHz PCM. */
struct __OPUSLIB_DEC_OPS {
    u32 (*need_buf)(void);
    u32 (*open)(u32 *work, int bitrate_index);
    u32 (*run)(u32 *work, char *packet, s16 *pcm);
};
extern const struct __OPUSLIB_DEC_OPS *getopuslibdec_ops(void);

enum {
    CLOUD_PACKET_BYTES = 48, SDK_PACKET_BYTES = 80, DECODER_GUARD_BYTES = 2,
    FRAME_SAMPLES = 320, SAMPLE_RATE = 16000
};
static const u8 phrase[][CLOUD_PACKET_BYTES] = {
#include "xianchong_joyinside_reply.inc"
};
#define PACKET_COUNT (sizeof(phrase) / sizeof(phrase[0]))

/* RFC 6716 section 3.2.5. Keep the encoded SILK frame intact and express the
 * extra bytes as Opus padding. Accept only this probe's 20 ms mono WB format. */
static int pad_cloud_packet(const u8 *src, u8 *dst)
{
    unsigned header = 1, end = CLOUD_PACKET_BYTES;
    if (src[0] == 0x4b) {
        if ((src[1] & 0x3f) != 1) {
            return -1;
        }
        header = 2;
        if (src[1] & 0x40) {
            header = 3;
            if (src[2] >= end - header) {
                return -1;
            }
            end -= src[2];
        }
    } else if (src[0] != 0x48) {
        return -1;
    }
    unsigned frame_bytes = end - header;
    dst[0] = 0x4b; /* SILK WB mono, 20 ms, code 3 */
    dst[1] = 0x41; /* one frame with padding */
    dst[2] = SDK_PACKET_BYTES - 3 - frame_bytes;
    memcpy(dst + 3, src + header, frame_bytes);
    /* The SDK's range decoder may also read two bytes past its packet. */
    memset(dst + 3 + frame_bytes, 0, dst[2] + DECODER_GUARD_BYTES);
    return 0;
}

struct opus_playback {
    const struct __OPUSLIB_DEC_OPS *ops;
    struct audio_mixer_ch channel;
    u32 *work;
    u32 last_write_ms;
    u16 timer, index, offset, peak;
    u8 channel_open;
    u8 packet[SDK_PACKET_BYTES + DECODER_GUARD_BYTES];
    s16 pcm[FRAME_SAMPLES];
};
static struct opus_playback *playing;

static void finish(const char *result)
{
    struct opus_playback *p = playing;
    if (!p) {
        return;
    }
    playing = NULL;
    if (p->timer) {
        sys_timer_del(p->timer);
    }
    if (p->channel_open) {
        audio_mixer_ch_close(&p->channel);
        app_audio_state_exit(APP_AUDIO_STATE_WTONE);
    }
    printf("[OPUS-PLAY] END result=%s packets=%u samples=%u peak=%u\n",
           result, (unsigned)p->index, (unsigned)p->index * FRAME_SAMPLES, (unsigned)p->peak);
    free(p->work);
    free(p);
}

static void play_tick(void *priv)
{
    struct opus_playback *p = playing;
    if (!p) {
        return;
    }
    if (app_var.goto_poweroff_flag || tone_get_status() || bt_audio_is_running()) {
        finish("interrupted");
        return;
    }
    u32 now = timer_get_ms();
    if (p->index == PACKET_COUNT && p->offset == sizeof(p->pcm)) {
        /* Allow the mixer and hardware FIFO to finish playing the last block. */
        if (!audio_mixer_ch_data_len(&p->channel) && now - p->last_write_ms >= 150) {
            finish(p->peak ? "played" : "silent_pcm");
            return;
        }
    } else {
        if (p->offset == sizeof(p->pcm)) {
            if (pad_cloud_packet(phrase[p->index], p->packet)) {
                finish("packet_format");
                return;
            }
            if (p->ops->run(p->work, (char *)p->packet, p->pcm) != FRAME_SAMPLES) {
                finish("decode_error");
                return;
            }
            for (unsigned i = 0; i < FRAME_SAMPLES; ++i) {
                int sample = p->pcm[i];
                unsigned magnitude = sample < 0 ? -sample : sample;
                if (magnitude > p->peak) {
                    p->peak = magnitude;
                }
            }
            p->index++;
            p->offset = 0;
        }
        struct audio_data_frame in = {
            .channel = 1, .sample_rate = SAMPLE_RATE,
            .data = p->pcm + p->offset / sizeof(s16),
            .data_len = sizeof(p->pcm) - p->offset,
        };
        int used = p->channel.entry.data_handler(&p->channel.entry, &in, NULL);
        if (used < 0 || used > in.data_len || (used & 1)) {
            finish("mixer_error");
            return;
        }
        if (used) {
            p->offset += used;
            p->last_write_ms = now;
        }
    }
    if (now - p->last_write_ms > 1500) {
        finish("mixer_timeout");
    }
}

int xianchong_opus_play_start(void)
{
    if (playing || app_var.goto_poweroff_flag || tone_get_status() || bt_audio_is_running()) {
        return -1;
    }
    struct opus_playback *p = zalloc(sizeof(*p));
    if (!p) {
        return -1;
    }
    playing = p;
    p->ops = getopuslibdec_ops();
    p->work = zalloc(p->ops->need_buf());
    if (!p->work || p->ops->open(p->work, 1)) {
        finish("decoder_open");
        return -1;
    }
    if (audio_mixer_ch_open_head(&p->channel, &mixer)) {
        finish("mixer_open");
        return -1;
    }
    p->channel_open = 1;
    app_audio_state_switch(APP_AUDIO_STATE_WTONE, get_tone_vol());
    audio_mixer_ch_set_src(&p->channel, 1, 0);
    p->offset = sizeof(p->pcm);
    p->last_write_ms = timer_get_ms();
    p->timer = sys_timer_add(NULL, play_tick, 10);
    if (!p->timer) {
        finish("no_timer");
        return -1;
    }
    printf("[OPUS-PLAY] BEGIN source=joyinside_capture rate=16000 frame_ms=20 packet_bytes=%u sdk_bytes=%u packets=%u\n",
           (unsigned)CLOUD_PACKET_BYTES, (unsigned)SDK_PACKET_BYTES, (unsigned)PACKET_COUNT);
    return 0;
}

int xianchong_opus_play_busy(void)
{
    return playing != NULL;
}

void xianchong_opus_play_stop(void)
{
    finish("stopped");
}
#endif
