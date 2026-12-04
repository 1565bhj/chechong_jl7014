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

#endif
