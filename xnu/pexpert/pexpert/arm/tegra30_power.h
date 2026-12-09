/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_POWER_H
#define TEGRA30_POWER_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The caller retains target permanently once armed, after draining I2C.
 * The final callback runs IRQ-off: no allocation, scheduler or IOKit locks. */
typedef int (*tegra30_poweroff_fn)(void *target);
int tegra30_arm_poweroff(void *target,tegra30_poweroff_fn callback);
int tegra30_suspend_ready(void);
int tegra30_configure_suspend(unsigned wake_seconds);
int tegra30_system_sleep(void);
void tegra30_park_cpu(void) __attribute__((noreturn));
int tegra30_stop_cpu(unsigned physical);
/* CPU0 only, with other CPUs stopped and interrupts disabled. TIMERUS may
 * stop/reset during LP1; rebase it without adding sleep to Mach uptime. */
uint64_t tegra30_timebase_suspend(void);
void tegra30_timebase_resume(uint64_t elapsed);
#ifdef __cplusplus
}
#endif
#endif
