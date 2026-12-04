#ifndef XIANCHONG_OPUS_PLAY_H
#define XIANCHONG_OPUS_PLAY_H

/* Call from the same application task as the wake-word and S4 timers. */
int xianchong_opus_play_start(void);
void xianchong_opus_play_stop(void);
int xianchong_opus_play_busy(void);

/* On the same app task, append one 20 ms CBR packet per complete WS message.
 * play() transfers ownership to the DAC playback timer. abort() drops only
 * unplayed network input, so the connection can close during playback. */
int xc_reply_append(const unsigned char *packet, unsigned bytes);
int xc_reply_play(void);
void xc_reply_abort(void);

#endif
