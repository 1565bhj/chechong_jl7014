#ifndef CHECHONG_OPUS_PLAY_H
#define CHECHONG_OPUS_PLAY_H

/* Call from the same application task as the wake-word and S4 timers. */
int chechong_opus_play_start(void);
void chechong_opus_play_stop(void);
int chechong_opus_play_busy(void);

/* On the same app task, append one 20 ms CBR packet per complete WS message.
 * Live microphone rounds start playing after prebuffering. play() seals the
 * successful reply, letting the timer drain it. abort() cancels an open reply. */
int cc_reply_append(const unsigned char *packet, unsigned bytes);
int cc_reply_play(void);
void cc_reply_abort(void);
/* Cancel this cloud turn even if its final frames are still draining. */
void cc_reply_interrupt(void);

#endif
