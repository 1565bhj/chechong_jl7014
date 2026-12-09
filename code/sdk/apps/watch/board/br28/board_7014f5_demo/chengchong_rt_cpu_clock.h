#ifndef CHENGCHONG_RT_CPU_CLOCK_H
#define CHENGCHONG_RT_CPU_CLOCK_H

#include "asm/clock.h"
#include "clock_cfg.h"

/* Request a temporary 96 MHz system-clock floor while the six-second real-time
 * AEC test is active. The clock manager adds this to active client requests,
 * rounds it to a supported frequency, and restores their needs on exit.
 * With the 10 MHz AEC client and 12 MHz idle client this selects 128 MHz.
 * During the 56 MHz tone decode the sum selects the watch maximum of 192 MHz.
 */
static u8 cc_rt_cpu_clock_active;

static inline int cc_rt_cpu_clock_start(u32 *before_hz, u32 *during_hz)
{
    if (!before_hz || !during_hz || cc_rt_cpu_clock_active) {
        return -1;
    }

    *before_hz = clk_get("sys");
    clock_add_set(CHENGCHONG_RT_CLK);
    *during_hz = clk_get("sys");
    if (*during_hz < 128000000u) {
        clock_remove_set(CHENGCHONG_RT_CLK);
        *during_hz = clk_get("sys");
        return -1;
    }

    cc_rt_cpu_clock_active = 1;
    return 0;
}

static inline u32 cc_rt_cpu_clock_stop(void)
{
    if (!cc_rt_cpu_clock_active) {
        return clk_get("sys");
    }

    clock_remove_set(CHENGCHONG_RT_CLK);
    cc_rt_cpu_clock_active = 0;
    return clk_get("sys");
}

#endif
