#ifndef CHENGCHONG_OPUS_ENCODE_H
#define CHENGCHONG_OPUS_ENCODE_H

#include "system/includes.h"

// BR28 media.a (opus_encoder.c.o) uses this synchronous ROM interface.
// The input count is in s16 samples; the output count is in bytes.
struct cc_opus_encoder_io {
    void *priv;
    u16 (*input)(void *priv, s16 *pcm, u16 count);
    void (*output)(void *priv, u8 *packet, u16 bytes);
};

struct cc_opus_encoder_ops {
    u32 (*need_buf)(u16 rate);
    u32 (*open)(u8 *work, struct cc_opus_encoder_io *io, u8 quality, u16 rate);
    u32 (*run)(u8 *work);
};

extern const struct cc_opus_encoder_ops *get_opus_enc_ops(void);

enum { CC_OPUS_RATE = 16000, CC_OPUS_FRAME = 320, CC_OPUS_PACKET_LIMIT = 480 };

static struct {
    const struct cc_opus_encoder_ops *ops;
    u8 *work;
    void (*read)(u32 pos, s16 *pcm, u16 count);
    int (*store)(unsigned index, const u8 *packet, u16 bytes);
    u32 id, samples, pos, seq, bytes, crc;
    u16 packet_bytes;
    u8 bad_packet;
    char hex[CC_OPUS_PACKET_LIMIT * 2 + 1];
} cc_opus_enc;

static u16 cc_opus_pcm_in(void *priv, s16 *pcm, u16 count)
{
    if (count > cc_opus_enc.samples - cc_opus_enc.pos) {
        return 0;
    }
    cc_opus_enc.read(cc_opus_enc.pos, pcm, count);
    cc_opus_enc.pos += count;
    return count;
}

static void cc_opus_packet_out(void *priv, u8 *packet, u16 bytes)
{
    static const char hex[] = "0123456789abcdef";
    if (!packet || !bytes || bytes > CC_OPUS_PACKET_LIMIT || cc_opus_enc.packet_bytes) {
        cc_opus_enc.bad_packet = 1;
        return;
    }
    if (cc_opus_enc.store && cc_opus_enc.store(cc_opus_enc.seq, packet, bytes)) {
        cc_opus_enc.bad_packet = 1;
        return;
    }
    for (u16 i = 0; i < bytes; i++) {
        u8 value = packet[i];
        if (!cc_opus_enc.store) {
            cc_opus_enc.hex[2 * i] = hex[value >> 4];
            cc_opus_enc.hex[2 * i + 1] = hex[value & 15];
        }
        cc_opus_enc.crc ^= value;
        for (int bit = 0; bit < 8; bit++) {
            cc_opus_enc.crc = (cc_opus_enc.crc >> 1) ^ ((cc_opus_enc.crc & 1) ? 0xedb88320u : 0);
        }
    }
    cc_opus_enc.hex[2 * bytes] = '\0';
    cc_opus_enc.packet_bytes = bytes;
}

static void cc_opus_encode_stop(void)
{
    if (cc_opus_enc.work) {
        free(cc_opus_enc.work);
        cc_opus_enc.work = NULL;
    }
}

// The caller owns the source until completion or stop. Start, tick and stop
// all run in app_core; no codec callback survives a call to run().
static int cc_opus_encode_start(u32 id, u32 samples, void (*read)(u32, s16 *, u16),
                                int (*store)(unsigned, const u8 *, u16))
{
    static struct cc_opus_encoder_io io = {
        .input = cc_opus_pcm_in,
        .output = cc_opus_packet_out,
    };
    if (cc_opus_enc.work || !read || !samples || samples % CC_OPUS_FRAME) {
        printf("[OPUS] ABORT id=%u reason=invalid_input\n", id);
        return -1;
    }
    cc_opus_enc.ops = get_opus_enc_ops();
    if (!cc_opus_enc.ops || !cc_opus_enc.ops->need_buf || !cc_opus_enc.ops->open || !cc_opus_enc.ops->run) {
        printf("[OPUS] ABORT id=%u reason=codec_unavailable\n", id);
        return -1;
    }
    u32 size = cc_opus_enc.ops->need_buf(CC_OPUS_RATE);
    cc_opus_enc.work = size ? zalloc(size) : NULL;
    if (!cc_opus_enc.work) {
        printf("[OPUS] ABORT id=%u reason=codec_alloc bytes=%u\n", id, size);
        return -1;
    }
    cc_opus_enc.id = id;
    cc_opus_enc.samples = samples;
    cc_opus_enc.read = read;
    cc_opus_enc.store = store;
    cc_opus_enc.pos = cc_opus_enc.seq = cc_opus_enc.bytes = 0;
    cc_opus_enc.crc = 0xffffffffu;
    // Quality 1 selects 32 kbit/s. Upper format bits zero select raw Opus.
    if (cc_opus_enc.ops->open(cc_opus_enc.work, &io, 1, CC_OPUS_RATE)) {
        printf("[OPUS] ABORT id=%u reason=codec_open\n", id);
        cc_opus_encode_stop();
        return -1;
    }
    printf("[OPUS] BEGIN id=%u rate=16000 samples=%u bitrate=32000\n", id, samples);
    return 0;
}

// Encode one 20 ms packet. The caller schedules short batches for dialogue
// and one packet per timer tick for HEX export on the 115200 baud console.
static int cc_opus_encode_tick(void)
{
    if (!cc_opus_enc.work) {
        return -1;
    }
    u32 start = cc_opus_enc.pos;
    cc_opus_enc.bad_packet = 0;
    cc_opus_enc.packet_bytes = 0;
    u32 result = cc_opus_enc.ops->run(cc_opus_enc.work);
    u32 points = cc_opus_enc.pos - start;
    if (result || points != CC_OPUS_FRAME || !cc_opus_enc.packet_bytes || cc_opus_enc.bad_packet) {
        printf("[OPUS] ABORT id=%u reason=codec_frame seq=%u result=%u samples=%u bytes=%u\n",
               cc_opus_enc.id, cc_opus_enc.seq, result, points, (unsigned)cc_opus_enc.packet_bytes);
        cc_opus_encode_stop();
        return -1;
    }
    if (!cc_opus_enc.store) {
        printf("[OPUS] DATA id=%u seq=%u samples=%u bytes=%u hex=%s\n",
               cc_opus_enc.id, cc_opus_enc.seq, points, (unsigned)cc_opus_enc.packet_bytes, cc_opus_enc.hex);
    }
    cc_opus_enc.seq++;
    cc_opus_enc.bytes += cc_opus_enc.packet_bytes;
    if (cc_opus_enc.pos < cc_opus_enc.samples) {
        return 0;
    }
    printf("[OPUS] END id=%u packets=%u samples=%u bytes=%u crc32=%08x\n", cc_opus_enc.id,
           cc_opus_enc.seq, cc_opus_enc.pos, cc_opus_enc.bytes, ~cc_opus_enc.crc);
    cc_opus_encode_stop();
    return 1;
}

#endif
