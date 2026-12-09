/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROFILE_H
#define TEGRA30_PROFILE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { Tegra30ProfileCapacity=512 };
struct Tegra30ProfileSample {uint32_t pid,pc,lr;uint64_t ticks;};
struct Tegra30ProfileSnapshot {uint32_t first,count;struct Tegra30ProfileSample samples[Tegra30ProfileCapacity];};
// Cache diagnostics are called under the outer lock with IRQs masked.
uint64_t tegra30_profile_cache_begin(unsigned cpus);
void tegra30_profile_cache_finish(uint64_t start,unsigned operation,uint32_t request_bytes);
void tegra30_profile_start(void);
void tegra30_profile_record(uint32_t pc,uint32_t lr);
int tegra30_profile_snapshot(struct Tegra30ProfileSnapshot *);
#ifdef __cplusplus
}
#endif
#endif
