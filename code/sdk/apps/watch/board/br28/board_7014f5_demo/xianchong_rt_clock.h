#ifndef XIANCHONG_RT_CLOCK_H
#define XIANCHONG_RT_CLOCK_H

#include "asm/br28.h"
#include "asm/timer.h"

/* BR28 udelay() leaves TIMER0 counting std_12M / 4 with a 32-bit period.
 * The upper two status/ack bits in CON are not part of its configuration. */
static inline int xc_rt_clock_valid(void)
{
    return (JL_TIMER0->CON & 0x3fffu) == ((5u << 10) | (1u << 4) | 1u)
           && JL_TIMER0->PRD == 0xffffffffu;
}

/* The capture owns the origin, not the SDK timer. Start and all readers
 * live in the same translation unit. Publish the origin before arming ADC. */
static u32 xc_rt_clock_origin;

static inline int xc_rt_clock_start(void)
{
    if (!(JL_TIMER0->CON & 3u)) {
        udelay(1);  /* Let the SDK initialize its own delay clock. */
    }
    if (!xc_rt_clock_valid()) {
        return -1;
    }
    xc_rt_clock_origin = JL_TIMER0->CNT;
    return 0;
}

/* One MMIO read, safe in the ADC ISR and in the worker. The session clock
 * starts at zero and wraps after 2^32 / 3 us (about 23.9 minutes). */
static inline u32 xc_rt_clock_us(void)
{
    return (JL_TIMER0->CNT - xc_rt_clock_origin) / 3u;
}

/* All measured block/queue intervals are shorter than one timer period. */
static inline u32 xc_rt_elapsed_us(u32 start, u32 end)
{
    return end >= start ? end - start : (0xffffffffu / 3u + 1u - start) + end;
}

#endif
