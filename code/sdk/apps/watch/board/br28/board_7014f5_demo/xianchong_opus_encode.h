#ifndef XIANCHONG_OPUS_ENCODE_H
#define XIANCHONG_OPUS_ENCODE_H

#include "system/includes.h"

// BR28 media.a (opus_encoder.c.o) uses this synchronous ROM interface.
// The input count is in s16 samples; the output count is in bytes.
struct xc_opus_encoder_io {
    void *priv;
    u16 (*input)(void *priv, s16 *pcm, u16 count);
    void (*output)(void *priv, u8 *packet, u16 bytes);
};

struct xc_opus_encoder_ops {
    u32 (*need_buf)(u16 rate);
    u32 (*open)(u8 *work, struct xc_opus_encoder_io *io, u8 quality, u16 rate);
    u32 (*run)(u8 *work);
};

extern const struct xc_opus_encoder_ops *get_opus_enc_ops(void);

enum { XC_OPUS_RATE = 16000, XC_OPUS_FRAME = 320, XC_OPUS_PACKET_LIMIT = 480 };

static struct {
    const struct xc_opus_encoder_ops *ops;
    u8 *work;
    void (*read)(u32 pos, s16 *pcm, u16 count);
    int (*store)(unsigned index, const u8 *packet, u16 bytes);
    u32 id, samples, pos, seq, bytes, crc;
    u16 packet_bytes;
    u8 bad_packet;
    char hex[XC_OPUS_PACKET_LIMIT * 2 + 1];
} xc_opus_enc;

static u16 xc_opus_pcm_in(void *priv, s16 *pcm, u16 count)
{
    if (count > xc_opus_enc.samples - xc_opus_enc.pos) {
        return 0;
    }
    xc_opus_enc.read(xc_opus_enc.pos, pcm, count);
    xc_opus_enc.pos += count;
    return count;
}

static void xc_opus_packet_out(void *priv, u8 *packet, u16 bytes)
{
    static const char hex[] = "0123456789abcdef";
    if (!packet || !bytes || bytes > XC_OPUS_PACKET_LIMIT || xc_opus_enc.packet_bytes) {
        xc_opus_enc.bad_packet = 1;
        return;
    }
    if (xc_opus_enc.store && xc_opus_enc.store(xc_opus_enc.seq, packet, bytes)) {
        xc_opus_enc.bad_packet = 1;
        return;
    }
    for (u16 i = 0; i < bytes; i++) {
        u8 value = packet[i];
        if (!xc_opus_enc.store) {
            xc_opus_enc.hex[2 * i] = hex[value >> 4];
            xc_opus_enc.hex[2 * i + 1] = hex[value & 15];
        }
        xc_opus_enc.crc ^= value;
        for (int bit = 0; bit < 8; bit++) {
            xc_opus_enc.crc = (xc_opus_enc.crc >> 1) ^ ((xc_opus_enc.crc & 1) ? 0xedb88320u : 0);
        }
    }
    xc_opus_enc.hex[2 * bytes] = '\0';
    xc_opus_enc.packet_bytes = bytes;
}

static void xc_opus_encode_stop(void)
{
    if (xc_opus_enc.work) {
        free(xc_opus_enc.work);
        xc_opus_enc.work = NULL;
    }
}

// The caller owns the source until completion or stop. Start, tick and stop
// all run in app_core; no codec callback survives a call to run().
static int xc_opus_encode_start(u32 id, u32 samples, void (*read)(u32, s16 *, u16),
                                int (*store)(unsigned, const u8 *, u16))
{
    static struct xc_opus_encoder_io io = {
        .input = xc_opus_pcm_in,
        .output = xc_opus_packet_out,
    };
    if (xc_opus_enc.work || !read || !samples || samples % XC_OPUS_FRAME) {
        printf("[OPUS] ABORT id=%u reason=invalid_input\n", id);
        return -1;
    }
    xc_opus_enc.ops = get_opus_enc_ops();
    if (!xc_opus_enc.ops || !xc_opus_enc.ops->need_buf || !xc_opus_enc.ops->open || !xc_opus_enc.ops->run) {
        printf("[OPUS] ABORT id=%u reason=codec_unavailable\n", id);
        return -1;
    }
    u32 size = xc_opus_enc.ops->need_buf(XC_OPUS_RATE);
    xc_opus_enc.work = size ? zalloc(size) : NULL;
    if (!xc_opus_enc.work) {
        printf("[OPUS] ABORT id=%u reason=codec_alloc bytes=%u\n", id, size);
        return -1;
    }
    xc_opus_enc.id = id;
    xc_opus_enc.samples = samples;
    xc_opus_enc.read = read;
    xc_opus_enc.store = store;
    xc_opus_enc.pos = xc_opus_enc.seq = xc_opus_enc.bytes = 0;
    xc_opus_enc.crc = 0xffffffffu;
    // Quality 1 selects 32 kbit/s. Upper format bits zero select raw Opus.
    if (xc_opus_enc.ops->open(xc_opus_enc.work, &io, 1, XC_OPUS_RATE)) {
        printf("[OPUS] ABORT id=%u reason=codec_open\n", id);
        xc_opus_encode_stop();
        return -1;
    }
    printf("[OPUS] BEGIN id=%u rate=16000 samples=%u bitrate=32000\n", id, samples);
    return 0;
}

// Encode and export one 20 ms vendor packet per timer callback so the power
// key and other events can run between packets on the 115200 baud console.
static int xc_opus_encode_tick(void)
{
    if (!xc_opus_enc.work) {
        return -1;
    }
    u32 start = xc_opus_enc.pos;
    xc_opus_enc.bad_packet = 0;
    xc_opus_enc.packet_bytes = 0;
    u32 result = xc_opus_enc.ops->run(xc_opus_enc.work);
    u32 points = xc_opus_enc.pos - start;
    if (result || points != XC_OPUS_FRAME || !xc_opus_enc.packet_bytes || xc_opus_enc.bad_packet) {
        printf("[OPUS] ABORT id=%u reason=codec_frame seq=%u result=%u samples=%u bytes=%u\n",
               xc_opus_enc.id, xc_opus_enc.seq, result, points, (unsigned)xc_opus_enc.packet_bytes);
        xc_opus_encode_stop();
        return -1;
    }
    if (!xc_opus_enc.store) {
        printf("[OPUS] DATA id=%u seq=%u samples=%u bytes=%u hex=%s\n",
               xc_opus_enc.id, xc_opus_enc.seq, points, (unsigned)xc_opus_enc.packet_bytes, xc_opus_enc.hex);
    }
    xc_opus_enc.seq++;
    xc_opus_enc.bytes += xc_opus_enc.packet_bytes;
    if (xc_opus_enc.pos < xc_opus_enc.samples) {
        return 0;
    }
    printf("[OPUS] END id=%u packets=%u samples=%u bytes=%u crc32=%08x\n", xc_opus_enc.id,
           xc_opus_enc.seq, xc_opus_enc.pos, xc_opus_enc.bytes, ~xc_opus_enc.crc);
    xc_opus_encode_stop();
    return 1;
}

#endif
