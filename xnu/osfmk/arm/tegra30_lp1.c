/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 LP1 bridge. The DDR-off interval runs solely in tegra30_lp1_asm.s in
 * reserved IRAM; this file runs only while SDRAM is available. Hardware facts
 * are cross-checked against NVIDIA's Grouper pm.c / sleep-t3.S and rtc-tegra.c.
 */
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm/tegra30_power.h>
#include <arm/pmap.h>
#include <arm/debug.h>
#include <kern/thread.h>
#include <kern/misc_protos.h>
#include <kern/cpu_number.h>
#include <kern/clock.h>
#include "../../pexpert/arm/tegra30_lp1.h"
extern void IODelay(unsigned);
extern void *find_vfp_regs(thread_t);
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#define R(b,o) (*(volatile uint32_t *)((b)+(o)))
extern unsigned char tegra30_lp1_iram_start[],tegra30_lp1_iram_end[],tegra30_lp1_iram_entry[];
extern int tegra30_lp1_context_enter(volatile uint32_t *,uint32_t,uint32_t);
// The kernel linker fixes __bss section alignment to 4 KiB; a C 16-KiB
// alignment attribute alone cannot guarantee the final table's physical
// alignment. Align within an oversized, permanent linear-mapped buffer.
static unsigned char sleep_l1_storage[32768] __attribute__((aligned(4096)));
static uint32_t *sleep_l1;
static vm_offset_t iram,car,pmc,emc,flow,evp,l2,scu,gicd,gicc,lic,timer,rtc;
static uint32_t sleep_l1_phys;
static int initialized;
static unsigned wake_seconds;
static void sync_io(void) {__asm__ volatile("dsb sy" ::: "memory");}
static int rtc_write(unsigned offset,uint32_t value) {
    unsigned budget=1000;
    while((R(rtc,4)&1) && --budget)IODelay(1);
    if(!budget)return 0;
    R(rtc,offset)=value;sync_io();return 1;
}
static uint64_t rtc_ms(void) {
    uint32_t ms=R(rtc,0x10),sec=R(rtc,0xc);
    return (uint64_t)sec*1000+ms;
}
int tegra30_lp1_init(void) {
    if(initialized)return initialized>0;
    /* Called once from IOKit start, before the sleep policy is enabled. */
    if((unsigned)(tegra30_lp1_iram_end-tegra30_lp1_iram_start)>0x3000)return 0;
    iram=ml_io_map(LP1_IRAM,LP1_SIZE);
    car=ml_io_map(0x60006000,0x1000);pmc=ml_io_map(0x7000e000,0x1000)+0x400;
    emc=ml_io_map(0x7000f000,0x1000)+0x400;flow=ml_io_map(0x60007000,0x1000);
    evp=ml_io_map(0x6000f000,0x1000);l2=ml_io_map(0x50043000,0x1000);
    scu=ml_io_map(0x50040000,0x1000);gicd=ml_io_map(0x50041000,0x1000);
    gicc=ml_io_map(0x50040000,0x1000)+0x100;lic=ml_io_map(0x60004000,0x1000);
    timer=ml_io_map(0x60005000,0x1000);rtc=pmc-0x400;
    uint32_t storage_phys=pmap_extract(kernel_pmap,(vm_offset_t)sleep_l1_storage);
    unsigned padding=(-storage_phys)&0x3fff;
    sleep_l1=(uint32_t *)(sleep_l1_storage+padding);
    sleep_l1_phys=pmap_extract(kernel_pmap,(vm_offset_t)sleep_l1);
    if(!iram || !car || !emc || !flow || !evp || !l2 || !scu || !gicd || !lic || !timer ||
       !sleep_l1_phys || (sleep_l1_phys&0x3fff)) {initialized=-1;return 0;}
    for(unsigned offset=4096;offset<16384;offset+=4096)
        if(pmap_extract(kernel_pmap,(vm_offset_t)sleep_l1+offset)!=sleep_l1_phys+offset) {
            initialized=-1;return 0;
        }
    // The last 16 KiB of on-chip SRAM has no other owner in this port.
    bcopy(tegra30_lp1_iram_start,(void *)iram,tegra30_lp1_iram_end-tegra30_lp1_iram_start);
    sync_io();initialized=1;return 1;
}
int tegra30_lp1_configure(unsigned seconds) {
    if(!seconds) {wake_seconds=0;return 1;}
    if(seconds<2 || seconds>86400 || !tegra30_lp1_init())return 0;
    // RTC and PLLM must already be supplied by firmware. No clock guessing.
    if(!(R(car,0x10)&(1U<<4)) || !(R(car,0x90)&(1U<<30)) ||
       (R(pmc,0)&((1U<<8)|(1U<<10)|(1U<<12)|(1U<<15))))return 0;
    wake_seconds=seconds;return 1;
}
static void save_word(volatile uint32_t *ctx,unsigned offset,vm_offset_t base,unsigned reg) {
    ctx[offset/4]=R(base,reg);
}
int tegra30_lp1_enter(void) {
    if(initialized!=1 || !wake_seconds || get_cpu_number()!=0)return -1;
    boolean_t enabled=ml_set_interrupts_enabled(FALSE);
    // CPU-G only, all three secondaries powered down, display scanout stopped.
    if((R(flow,0x2c)&1) || (R(pmc,0x38)&0xe00) || (R(car,0x10)&(1U<<27)) ||
       (R(rtc,0x28)&1) || R(rtc,0x14) || (R(rtc,0x2c)&1) ||
       (R(gicd,0x204)&4) || R(emc,0xe0)) {
        ml_set_interrupts_enabled(enabled);return -2;
    }
    (void)find_vfp_regs(current_thread());
    bcopy((void *)kernel_pmap->pm_l1_virt,sleep_l1,16384);
    // Executable Normal noncacheable, shared, privileged-read-only section.
    // Instruction fetch must not use a Device/Strongly-Ordered descriptor.
    // Read-only also permits execution when the saved SCTLR.WXN is set;
    // physical IRAM writes happen only after disabling the MMU.
    sleep_l1[LP1_IRAM>>20]=0x40019402;
    volatile uint32_t *ctx=(volatile uint32_t *)(iram+0x3000);
    bzero((void *)ctx,512);
    const unsigned emc_regs[]={0xc,0x2e0,0x2a8,0x310,0x314};
    for(unsigned i=0;i<5;++i)save_word(ctx,LP1_EMC_CFG+4*i,emc,emc_regs[i]);
    const unsigned car_regs[]={0x20,0x24,0x28,0x2c,0x3b4};
    for(unsigned i=0;i<5;++i)save_word(ctx,LP1_CPU_BURST+4*i,car,car_regs[i]);
    const unsigned pll_regs[]={0x90,0x9c,0xa0,0xac,0xb0,0xbc,0x80,0x8c,0xe0,0xe4};
    for(unsigned i=0;i<10;++i)save_word(ctx,LP1_PLLM+4*i,car,pll_regs[i]);
    save_word(ctx,LP1_DPD,pmc,0x1bc);save_word(ctx,LP1_PLL_OVERRIDE,pmc,0xf8);
    save_word(ctx,LP1_PMC_CTRL,pmc,0);save_word(ctx,LP1_FLOW_CSR,flow,8);
    save_word(ctx,LP1_FLOW_HALT,flow,0);save_word(ctx,LP1_EVP,evp,0x100);
    save_word(ctx,LP1_SCRATCH41,pmc,0x140);save_word(ctx,LP1_CSITE,car,0x1d4);
    const unsigned l2_regs[]={0x100,0x104,0x108,0x10c,0xf60,0xf80,0xc00,0xc04};
    for(unsigned i=0;i<8;++i)save_word(ctx,LP1_L2_CTRL+4*i,l2,l2_regs[i]);
    const unsigned scu_regs[]={0,0x40,0x44,0x50,0x54};
    for(unsigned i=0;i<5;++i)save_word(ctx,LP1_SCU_CTRL+4*i,scu,scu_regs[i]);
    // Preserve the entire GIC distributor and banked CPU interface state that
    // can be lost with the CPU complex, including existing pending interrupts.
    uint32_t enables[5],pending[5],priorities[40],targets[40],configs[10];
    unsigned banks=(R(gicd,4)&31)+1;if(banks>5) {ml_set_interrupts_enabled(enabled);return -3;}
    for(unsigned i=0;i<banks;++i) {enables[i]=R(gicd,0x100+4*i);pending[i]=R(gicd,0x200+4*i);}
    for(unsigned i=0;i<8*banks;++i) {priorities[i]=R(gicd,0x400+4*i);targets[i]=R(gicd,0x800+4*i);}
    for(unsigned i=0;i<2*banks;++i)configs[i]=R(gicd,0xc00+4*i);
    uint32_t gd=R(gicd,0),gc=R(gicc,0),pmr=R(gicc,4),bpr=R(gicc,8);
    uint32_t rtc_mask=R(rtc,0x28),timer_control=R(timer,0),cpu_good=R(pmc,0xc8),cpu_off=R(pmc,0xcc);
    uint32_t wdt_control=R(timer,0x100),wdt_timer=R(timer,0x60),wdt_enabled=wdt_timer>>31;
    // Timer5 is exclusively the port's WDT0 timer. WDT_STS holds countdown/
    // expiration state; its low bit is not used as an activity indication.
    if(wdt_enabled && (wdt_control&15)!=5) {ml_set_interrupts_enabled(enabled);return -3;}
    uint32_t lic_enable[5];for(unsigned i=0;i<5;++i)lic_enable[i]=R(lic,i*0x100+0x20);
    uint64_t before=rtc_ms(),absolute;
    if(!rtc_write(0x14,(uint32_t)(before/1000)+wake_seconds) || !rtc_write(0x28,rtc_mask|1)) {
        rtc_write(0x14,0);rtc_write(0x28,rtc_mask);ml_set_interrupts_enabled(enabled);return -4;
    }
    // A privately owned RTC alarm (SPI2 = IRQ34) supplies the LP1 wake event.
    // Mask other SPIs during the transition, retaining their pending state.
    for(unsigned i=0;i<banks;++i)R(gicd,0x180+4*i)=0xffffffff;
    for(unsigned i=0;i<5;++i)R(lic,0x28+i*0x100)=0xffffffff;
    R(gicd,0x820)=(R(gicd,0x820)&~0x00ff0000U)|0x00010000;
    R(gicd,0xc08)&=~(3U<<4);R(gicd,0x104)=1U<<2;R(lic,0x24)=1U<<2;
    R(timer,0)=0;R(timer,4)=1U<<30;
    // The scheduler's feeder is stopped with the CPUs. Save/re-arm the same
    // WDT0 configuration across LP1 instead of letting a long sleep reset it.
    R(timer,0x10c)=0xc45a;sync_io();R(timer,0x108)=2;sync_io();R(timer,0x60)=0;
    // Grouper's CPU rail timers, rounded up at the 32 kHz LP1 clock.
    R(pmc,0xc8)=66;R(pmc,0xcc)=7;
    R(pmc,0)=((ctx[LP1_PMC_CTRL/4]|(1U<<16)|(1U<<9)|(1U<<11))&~(1U<<14));
    sync_io();IODelay(130);
    R(evp,0x100)=LP1_IRAM;sync_io();
    int result=-5;
    before=rtc_ms();absolute=tegra30_timebase_suspend();
    if(R(evp,0x100)==LP1_IRAM) {
        // In LP1, reset enters IRAM directly, never through a DRAM vector.
        R(pmc,0x140)=LP1_IRAM;R(car,0x1d4)=3U<<30;
        // GIC bit9 disables legacy IRQ passthrough into the sleeping CPU;
        // the interrupt-to-flow wake path continues to see the RTC alarm.
        R(gicc,0)=(gc&~1U)|(1U<<9);sync_io();
        result=tegra30_lp1_context_enter(ctx,sleep_l1_phys|0x4a,
            LP1_IRAM+(tegra30_lp1_iram_entry-tegra30_lp1_iram_start));
    }
    // Rebase before IODelay or any clock consumer can extend a reset TIMERUS
    // as a 2^32-us wrap. RTC resolution bounds the measurement error to 1ms.
    uint64_t after=rtc_ms();
    uint64_t span=(after+((uint64_t)1<<32)*1000-before)%(((uint64_t)1<<32)*1000);
    if(span>(uint64_t)(wake_seconds+60)*1000)span=0;
    tegra30_timebase_resume(absolute);
    // We only return here after confirmed DDR recovery. Every DDR-off timeout
    // instead resets the SoC from IRAM, with no access to the sleeping stack.
    R(evp,0x100)=ctx[LP1_EVP/4];R(pmc,0x140)=ctx[LP1_SCRATCH41/4];
    R(flow,8)=(ctx[LP1_FLOW_CSR/4]&~0xff1U)|0xc000;R(flow,0)=ctx[LP1_FLOW_HALT/4];
    R(car,0x1d4)=ctx[LP1_CSITE/4];R(pmc,0)=ctx[LP1_PMC_CTRL/4];
    R(pmc,0xc8)=cpu_good;R(pmc,0xcc)=cpu_off;sync_io();IODelay(130);
    rtc_write(0x28,rtc_mask);rtc_write(0x14,0);rtc_write(0x2c,1);
    R(gicd,0)=0;R(gicc,0)=0;
    for(unsigned i=0;i<banks;++i)R(gicd,0x180+4*i)=0xffffffff;
    R(gicd,0x284)=4; // only our RTC alarm's newly pending SPI
    for(unsigned i=0;i<8*banks;++i) {R(gicd,0x400+4*i)=priorities[i];if(i>=8)R(gicd,0x800+4*i)=targets[i];}
    for(unsigned i=0;i<2*banks;++i)R(gicd,0xc00+4*i)=configs[i];
    for(unsigned i=0;i<banks;++i) {R(gicd,0x200+4*i)=pending[i];R(gicd,0x100+4*i)=enables[i];}
    for(unsigned i=0;i<5;++i) {R(lic,i*0x100+0x28)=0xffffffff;R(lic,i*0x100+0x24)=lic_enable[i];}
    R(gicc,4)=pmr;R(gicc,8)=bpr;R(gicd,0)=gd;R(gicc,0)=gc;
    R(timer,4)=1U<<30;R(timer,0)=timer_control;sync_io();
    R(timer,0x64)=1U<<30;R(timer,0x60)=wdt_timer;R(timer,0x100)=wdt_control;
    if(wdt_enabled)R(timer,0x108)=1;
    sync_io();
    arm_debug_set(current_thread()->machine.DebugData);
    ml_set_interrupts_enabled(enabled);
    if(span)clock_account_platform_sleep(span*1000000);
    return result;
}
#endif
