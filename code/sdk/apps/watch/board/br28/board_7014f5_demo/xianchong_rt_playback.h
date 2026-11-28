#ifndef XIANCHONG_RT_PLAYBACK_H
#define XIANCHONG_RT_PLAYBACK_H

#include "generic/typedef.h"

struct xc_rt_playback_stats {
    u32 files;
    u32 primed_files;
    u32 polls;
    u32 empty_polls;
};

// Task context. An empty poll samples the DAC before new PCM within one file.
void xc_rt_playback_begin(void);
void xc_rt_playback_end(struct xc_rt_playback_stats *stats);

#endif
