#ifndef XIANCHONG_VOICE_INPUT_H
#define XIANCHONG_VOICE_INPUT_H

#define XC_VOICE_FRAME_MS 20u
#define XC_VOICE_PACKET_LIMIT 480u

// Called from app_core. A successful recording retains its raw 20 ms Opus
// packets until release. Release also cancels capture or encoding in progress.
int xc_voice_record(void);   // 0 started, -1 busy or failed.
int xc_voice_ready(void);    // 0 processing, 1 ready, -1 empty or failed.
unsigned xc_voice_packets(void);
unsigned xc_voice_packet(unsigned index, const unsigned char **data);
void xc_voice_release(void);

// app_core owns the live stream. Pull one complete 20 ms, 32 kbit/s raw Opus
// packet. Returns 80 bytes, zero while waiting, or a negative value on error.
int xc_duplex_mic_start(void);
int xc_duplex_mic_active(void);
int xc_duplex_mic_packet(unsigned char *dst, unsigned capacity);
void xc_duplex_mic_stop(void);

#endif
