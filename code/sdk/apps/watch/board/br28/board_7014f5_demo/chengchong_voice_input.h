#ifndef CHENGCHONG_VOICE_INPUT_H
#define CHENGCHONG_VOICE_INPUT_H

#define CC_VOICE_FRAME_MS 20u
#define CC_VOICE_PACKET_LIMIT 480u
// BR28 quality 0 selects 16 kbit/s raw Opus for the live cellular uplink.
#define CC_DUPLEX_OPUS_QUALITY 0u
#define CC_DUPLEX_OPUS_BYTES (16000u * CC_VOICE_FRAME_MS / 8000u)

// Called from app_core. A successful recording retains its raw 20 ms Opus
// packets until release. Release also cancels capture or encoding in progress.
int cc_voice_record(void);   // 0 started, -1 busy or failed.
int cc_voice_ready(void);    // 0 processing, 1 ready, -1 empty or failed.
unsigned cc_voice_packets(void);
unsigned cc_voice_packet(unsigned index, const unsigned char **data);
void cc_voice_release(void);

// app_core owns the live stream. Returns CC_DUPLEX_OPUS_BYTES for one complete
// frame, zero while waiting, or a negative value on error.
int cc_duplex_mic_start(void);
// Reserve extra Opus frames while an explicitly requested dialogue is connecting.
int cc_duplex_mic_start_buffered(void);
int cc_duplex_mic_pending(void); // Number of unsent frames, or -1 if capture failed.
int cc_duplex_mic_active(void);
int cc_duplex_mic_packet(unsigned char *dst, unsigned capacity);
void cc_duplex_mic_stop(void);

#endif
