/* SPDX-License-Identifier: BSD-2-Clause
 * CPU0 TIMER1 diagnostic ring. No allocation, printing or lock in the IRQ.
 * Selected only by TEGRA30_PROFILE in kernel conf/files.
 */
#include <pexpert/arm/tegra30_profile.h>
#include <sys/sysctl.h>
extern int proc_selfpid(void);
extern uint64_t mach_absolute_time(void);
static int requested;
SYSCTL_INT(_debug, OID_AUTO, tegra_profile, CTLFLAG_RW | CTLFLAG_LOCKED,
    &requested, 0, "Enable bounded CPU0 graphics diagnostic samples");
static volatile uint32_t enabled,sequence,total;
static volatile struct Tegra30ProfileSample samples[Tegra30ProfileCapacity];
static void barrier(void) {__asm__ volatile("dmb ish" ::: "memory");}
void tegra30_profile_start(void) {barrier();enabled=requested!=0;}
void tegra30_profile_record(uint32_t pc,uint32_t lr) {
    if(!enabled)return;
    const uint64_t ticks=mach_absolute_time();
    uint32_t at=total;
    ++sequence;barrier();
    samples[at%Tegra30ProfileCapacity].pid=(uint32_t)proc_selfpid();
    samples[at%Tegra30ProfileCapacity].pc=pc;
    samples[at%Tegra30ProfileCapacity].lr=lr;
    samples[at%Tegra30ProfileCapacity].ticks=ticks;
    total=at+1;barrier();++sequence;
}
int tegra30_profile_snapshot(struct Tegra30ProfileSnapshot *out) {
    if(!out || !enabled)return 0;
    for(unsigned attempt=0;attempt<3;++attempt) {
        uint32_t before=sequence;barrier();if(before&1)continue;
        uint32_t end=total,count=end<Tegra30ProfileCapacity?end:Tegra30ProfileCapacity;
        out->first=end-count;out->count=count;
        for(unsigned i=0;i<count;++i) {
            unsigned at=(out->first+i)%Tegra30ProfileCapacity;
            out->samples[i].pid=samples[at].pid;out->samples[i].pc=samples[at].pc;
            out->samples[i].lr=samples[at].lr;out->samples[i].ticks=samples[at].ticks;
        }
        barrier();if(sequence==before)return 1;
    }
    return 0;
}

/* Timed only while the outer-cache lock has masked CPU0 IRQs. */
static int profile_cache,profile_cache_pid;
static uint64_t profile_bin_calls[7],profile_bin_ticks[7];
static uint64_t profile_clean_calls,profile_clean_ticks,profile_flush_calls,profile_flush_ticks;
static uint64_t profile_invalidate_calls,profile_invalidate_ticks;
static uint64_t profile_all_calls,profile_all_ticks;
SYSCTL_INT(_debug, OID_AUTO, tegra_l2_profile, CTLFLAG_RW | CTLFLAG_LOCKED,
    &profile_cache, 0, "Measure single-CPU outer cache maintenance");
SYSCTL_INT(_debug, OID_AUTO, tegra_l2_profile_pid, CTLFLAG_RW | CTLFLAG_LOCKED,
    &profile_cache_pid, 0, "Cache diagnostic PID filter (zero = all)");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin0_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[0], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin0_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[0], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin1_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[1], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin1_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[1], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin2_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[2], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin2_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[2], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin3_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[3], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin3_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[3], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin4_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[4], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin4_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[4], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin5_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[5], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin5_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[5], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin6_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_calls[6], "Measured critical sections by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_bin6_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_bin_ticks[6], "Measured ticks by original request size");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_clean_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_clean_calls, "Outer clean calls");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_clean_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_clean_ticks, "Outer clean absolute ticks");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_flush_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_flush_calls, "Outer flush calls");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_flush_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_flush_ticks, "Outer flush absolute ticks");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_invalidate_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_invalidate_calls, "Outer invalidate calls");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_invalidate_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_invalidate_ticks, "Outer invalidate absolute ticks");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_all_calls, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_all_calls, "Outer whole-cache flush calls");
SYSCTL_QUAD(_debug, OID_AUTO, tegra_l2_all_ticks, CTLFLAG_RD | CTLFLAG_LOCKED, &profile_all_ticks, "Outer whole-cache flush absolute ticks");
uint64_t tegra30_profile_cache_begin(unsigned cpus) {
    return profile_cache && cpus==1 && (!profile_cache_pid || proc_selfpid()==profile_cache_pid)?mach_absolute_time():0;
}
void tegra30_profile_cache_finish(uint64_t start,unsigned operation,uint32_t request_bytes) {
    if(!start)return;
    const uint64_t ticks=mach_absolute_time()-start;
    // This is a duration histogram, not a request counter: one original
    // request may have several page-sized critical sections.
    static const uint32_t limits[6]={64,1024,4096,16384,65536,1048576};
    unsigned bin=0;while(bin<6 && request_bytes>limits[bin])++bin;
    ++profile_bin_calls[bin];profile_bin_ticks[bin]+=ticks;
    if(operation==0){++profile_clean_calls;profile_clean_ticks+=ticks;}
    else if(operation==1){++profile_flush_calls;profile_flush_ticks+=ticks;}
    else if(operation==2){++profile_invalidate_calls;profile_invalidate_ticks+=ticks;}
    else {++profile_all_calls;profile_all_ticks+=ticks;}
}
