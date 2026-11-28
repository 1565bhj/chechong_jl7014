#ifndef XIANCHONG_RT_PLAYBACK_H
#define XIANCHONG_RT_PLAYBACK_H

#include "generic/typedef.h"

enum {
    XC_RT_DIGIT_COUNT = 6,
    XC_RT_DIGIT_START = 1,
    XC_RT_DIGIT_PCM   = 2,
    XC_RT_DIGIT_CLOSE = 4,
};

struct xc_rt_digit_timing {
    u32 start_us;
    u32 first_pcm_us;
    u32 close_us;
    u32 valid;
};

struct xc_rt_playback_stats {
    u32 files;
    u32 primed_files;
    u32 polls;
    u32 empty_polls;
    struct xc_rt_digit_timing digits[XC_RT_DIGIT_COUNT];
};

// All event timestamps use the capture session's clock origin.
u32 xc_rt_capture_time_us(void);

// Task context. An empty poll samples the DAC before new PCM within one file.
void xc_rt_playback_begin(void);
int xc_rt_playback_is_active(void);
void xc_rt_playback_end(struct xc_rt_playback_stats *stats);

#endif
