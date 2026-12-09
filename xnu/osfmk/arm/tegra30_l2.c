/* SPDX-License-Identifier: BSD-2-Clause */
#include <arm/tegra30_l2.h>
#include <arm/machine_routines.h>
#include <arm/pmap.h>
#include <arm/cpufunc.h>
#include <mach/machine.h>
#include <kern/debug.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#if TEGRA30_PROFILE
#include <pexpert/arm/tegra30_profile.h>
#endif
static TegraL2 controller;
static volatile uint32_t outer_lock;
static int outer_ready;
static uint32_t read_reg(void *p,unsigned reg) {return ((volatile uint32_t *)p)[reg/4];}
static void write_reg(void *p,unsigned reg,uint32_t value) {((volatile uint32_t *)p)[reg/4]=value;}
static void barrier(void *p) {(void)p;__asm__ volatile("dsb sy" ::: "memory");}
static boolean_t lock_outer(void) {
    boolean_t enabled=ml_set_interrupts_enabled(FALSE);
    while(outer_lock || !OSCompareAndSwap(0,1,&outer_lock))
        __asm__ volatile("yield" ::: "memory");
    __asm__ volatile("dmb ish" ::: "memory");return enabled;
}
static void unlock_outer(boolean_t enabled) {
    __asm__ volatile("dmb ish" ::: "memory");outer_lock=0;
    ml_set_interrupts_enabled(enabled);
}
void tegra30_l2_init(void) {
    controller.context=(void *)ml_io_map(0x50043000,0x1000);
    if(!controller.context)panic("Tegra30 L2: cannot map controller");
    controller.read=read_reg;controller.write=write_reg;controller.barrier=barrier;
    const uint32_t id=read_reg(controller.context,0),before=read_reg(controller.context,0x100);
    if(before&1)panic("Tegra30 L2: loader left unmanaged cache enabled");
    outer_ready=tegra_l2_initialize(&controller);
    kprintf("[tegra-l2] id=%08x before=%x enabled=%u aux=%08x bytes=%u\n",
        id,before,outer_ready,read_reg(controller.context,0x104),controller.bytes);
}
void tegra30_l2_range(uint32_t address,uint32_t bytes,unsigned operation) {
    if(!outer_ready || !bytes)return;
    uint64_t end=(uint64_t)address+bytes;
    if(end>0x100000000ULL)end=0x100000000ULL;
    // Above the implemented cache capacity, a way operation bounds work by
    // resident data instead of the size of a multi-megabyte DMA allocation.
    // Invalidate-only must stay local to the requested physical lines.
    if(tegra_l2_bulk_allowed(end-address,operation,controller.bytes,machine_info.max_cpus)) {
        boolean_t enabled=lock_outer();
#if TEGRA30_PROFILE
        const uint64_t start=tegra30_profile_cache_begin(machine_info.max_cpus);
#endif
        int ok=tegra_l2_all(&controller,operation);
#if TEGRA30_PROFILE
        tegra30_profile_cache_finish(start,operation,bytes);
#endif
        unlock_outer(enabled);
        if(!ok)panic("Tegra30 L2: bulk maintenance timeout");
        return;
    }
    // Translate under the IRQ mask without taking pmap locks: page-table
    // publication itself calls this routine. ATS preserves the current TTBR.
    while((uint64_t)address<end) {
        uint32_t count=4096-(address&4095),par;
        if(count>end-address)count=(uint32_t)(end-address);
        boolean_t enabled=lock_outer();
#if TEGRA30_PROFILE
        const uint64_t start=tegra30_profile_cache_begin(machine_info.max_cpus);
#endif
        __asm__ volatile("mcr p15, 0, %1, c7, c8, 0\n\tisb\n\tmrc p15, 0, %0, c7, c4, 0"
            : "=r"(par) : "r"(address) : "memory");
        int ok=1;
        if(!(par&1))ok=tegra_l2_physical(&controller,(par&0xfffff000U)|(address&4095),count,operation);
#if TEGRA30_PROFILE
        tegra30_profile_cache_finish(start,operation,bytes);
#endif
        unlock_outer(enabled);
        if(!ok)panic("Tegra30 L2: range maintenance timeout");
        if(count>0xffffffffU-address)break;
        address+=count;
    }
}
void tegra30_l2_flush_all(void) {
    if(!outer_ready)return;
    boolean_t enabled=lock_outer();
#if TEGRA30_PROFILE
    const uint64_t start=tegra30_profile_cache_begin(machine_info.max_cpus);
#endif
    int ok=tegra_l2_all(&controller,TegraL2Flush);
#if TEGRA30_PROFILE
    tegra30_profile_cache_finish(start,3,controller.bytes);
#endif
    unlock_outer(enabled);
    if(!ok)panic("Tegra30 L2: way maintenance timeout");
}
int tegra30_cache_flush_buffer(uint32_t bytes) {
    // Set/way maintenance is local to this CPU. Never substitute it for
    // broadcast range maintenance when another CPU can be brought online.
    if(!outer_ready || machine_info.max_cpus!=1 || bytes<controller.bytes)return 0;
    boolean_t enabled=ml_set_interrupts_enabled(FALSE);
    arm_dcache_wbinv_all();
    ml_set_interrupts_enabled(enabled);
    return 1;
}
