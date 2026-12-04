#ifndef XIANCHONG_OPUS_PLAY_H
#define XIANCHONG_OPUS_PLAY_H

/* Call from the same application task as the wake-word and S4 timers. */
int xianchong_opus_play_start(void);
void xianchong_opus_play_stop(void);
int xianchong_opus_play_busy(void);

#endif
