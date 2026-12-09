#ifndef CHENGCHONG_RESIDUAL_ECHO_H
#define CHENGCHONG_RESIDUAL_ECHO_H

#define CC_RESIDUAL_HOP   128
#define CC_RESIDUAL_DELAY 384

/* Allocate this many bytes with malloc, then initialize once per recording. */
unsigned cc_residual_bytes(void);
void cc_residual_init(void *state);

/* All buffers contain 128 signed 16-bit samples at 16 kHz. PG8 is the original
 * reference, before the x8 gain used by the linear AEC. A NULL input is an
 * all-zero hop. Output may alias either input. Discard the first three output
 * hops and feed three zero hops at end of stream to recover its last 384 samples. */
void cc_residual_process(void *state, const short *aec, const short *pg8, short *out);

#endif
