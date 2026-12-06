#ifndef XIANCHONG_VOICE_INPUT_H
#define XIANCHONG_VOICE_INPUT_H

#define XC_VOICE_FRAME_MS 20u
#define XC_VOICE_PACKET_LIMIT 480u
// BR28 quality 0 selects 16 kbit/s raw Opus for the live cellular uplink.
#define XC_DUPLEX_OPUS_QUALITY 0u
#define XC_DUPLEX_OPUS_BYTES (16000u * XC_VOICE_FRAME_MS / 8000u)

// Called from app_core. A successful recording retains its raw 20 ms Opus
// packets until release. Release also cancels capture or encoding in progress.
int xc_voice_record(void);   // 0 started, -1 busy or failed.
int xc_voice_ready(void);    // 0 processing, 1 ready, -1 empty or failed.
unsigned xc_voice_packets(void);
unsigned xc_voice_packet(unsigned index, const unsigned char **data);
void xc_voice_release(void);

// app_core owns the live stream. Returns XC_DUPLEX_OPUS_BYTES for one complete
// frame, zero while waiting, or a negative value on error.
int xc_duplex_mic_start(void);
// Reserve extra Opus frames while an explicitly requested dialogue is connecting.
int xc_duplex_mic_start_buffered(void);
int xc_duplex_mic_pending(void); // Number of unsent frames, or -1 if capture failed.
int xc_duplex_mic_active(void);
int xc_duplex_mic_packet(unsigned char *dst, unsigned capacity);
void xc_duplex_mic_stop(void);

#endif
