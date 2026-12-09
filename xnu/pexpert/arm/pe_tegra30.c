/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal Tegra30 / Nexus 7 (2012) platform expert.
 * Register facts: archived tegra30.dtsi, board-grouper.c and Tegra timer docs.
 * The loader must initialize SDRAM, UART pinmux/clock/divisor,
 * TIMERUS_USEC_CFG (1 MHz), disable secondary CPUs, and provide XNU boot_args.
 */
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm/protos.h>
#include <pexpert/arm/boot.h>
#include <pexpert/device_tree.h>
#include <machine/machine_routines.h>
#include <arm/pmap.h>
#include <libkern/OSAtomic.h>
#include <kern/debug.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/arm/tegra30_irq.h>
#include <pexpert/arm/tegra30_power.h>
#if TEGRA30_PROFILE
#include <pexpert/arm/tegra30_profile.h>
#endif
/* cpufunc.h is internal to osfmk and is not exported to pexpert. */
extern void arm_dcache_wbinv_all(void);

/* Android grouper defaults to UARTD. Override at compile time for UARTA pads. */
#ifndef NEXUS7_UART_PHYS
#define NEXUS7_UART_PHYS 0x70006300U
#endif
static uint32_t timer_phys, gicd_phys, gicc_phys, lic_phys, uart_phys, pmc_phys;
#define TIMER_IRQ 32U /* TIMER1 = GIC SPI 0 */
/* GPU completion and native UI deadlines use 1 ms timers. The periodic
 * platform interrupt must service those deadlines at that granularity;
 * a 10 ms tick adds a full tick to each serialized small GPU submission. */
#define TICK_US 1000U
#define REG(b, o) (*(volatile uint32_t *)((b) + (o)))
static vm_offset_t uart_base, timer_base, gicd_base, gicc_base, lic_base, pmc_base;
static vm_offset_t car_base, flow_base, evp_base, scu_base;
static volatile UInt32 timebase_lock;
static uint32_t last_usec;
static uint64_t elapsed_usec;
static boolean_t clock_ready;
static boolean_t uart_transition;
static char early_text[4096];
static unsigned int early_count;
static void *poweroff_target;
static tegra30_poweroff_fn poweroff_callback;
static volatile uint32_t secondary_parked[4] __attribute__((aligned(64)));
#if defined(TEGRA30_LP1)
extern int tegra30_lp1_init(void);
extern int tegra30_lp1_enter(void);
extern int tegra30_lp1_configure(unsigned);
#endif
int tegra30_arm_poweroff(void *target,tegra30_poweroff_fn callback)
{
    /* Publication happens once, in the serialized shutdown notification. */
    if (!target || !callback || poweroff_callback) return 0;
    poweroff_target = target;
    __asm__ volatile("dmb ish" ::: "memory");
    poweroff_callback = callback;
    return 1;
}
int tegra30_suspend_ready(void)
{
#if defined(TEGRA30_LP1)
    return tegra30_lp1_init();
#else
    return 0;
#endif
}
int tegra30_system_sleep(void)
{
#if defined(TEGRA30_LP1)
    return tegra30_lp1_enter();
#else
    return -1;
#endif
}
int tegra30_configure_suspend(unsigned seconds)
{
#if defined(TEGRA30_LP1)
    return tegra30_lp1_configure(seconds);
#else
    (void)seconds;return 0;
#endif
}
void tegra30_uart_init(void);
void tegra30_uart_suspend(void) { uart_transition = TRUE; }
extern void rtc_configure(uint64_t);
extern void rtclock_intr(arm_saved_state_t *);

/* Read while the flattened tree still exists. Keep scalar copies because
 * IODeviceTreeAlloc may release the loader's original blob later. */
static void dt_cells(const char *path, const char *key, uint32_t *cells, unsigned count)
{
    DTEntry entry;
    void *value;
    unsigned int size;
    if (DTLookupEntry(NULL, path, &entry) != kSuccess ||
        DTGetProperty(entry, key, &value, &size) != kSuccess || size != count*4)
        panic("Tegra30 DT: missing/invalid %s:%s", path, key);
    bcopy(value, cells, size);
}
void tegra30_dt_init(void)
{
    uint32_t reg[4], irq, hz;
    dt_cells("/arm-io/serial", "reg", reg, 2);
    /* Early output precedes DT parsing, so its compile-time UART must agree. */
    if (reg[0] != NEXUS7_UART_PHYS || reg[1] != 0x100)
        panic("Tegra30 DT: UART differs from early console");
    uart_phys = reg[0];
    dt_cells("/arm-io/timer", "reg", reg, 2);
    if ((reg[0]&0xfff) || reg[1]!=0x1000) panic("Tegra30 DT: invalid timer range");
    timer_phys = reg[0];
    dt_cells("/arm-io/pmc", "reg", reg, 2);
    if (reg[0] != 0x7000e400U || reg[1] != 0x400)
        panic("Tegra30 DT: invalid PMC range");
    pmc_phys = reg[0];
    dt_cells("/arm-io/timer", "interrupts", &irq, 1);
    if (irq != TIMER_IRQ) panic("Tegra30 DT: only TIMER1 IRQ is supported");
    dt_cells("/arm-io/interrupt-controller", "reg", reg, 4);
    if ((reg[0]&0xfff) || reg[1]!=0x1000 || (reg[2]&0xfff)!=0x100 || reg[3]!=0x100)
        panic("Tegra30 DT: invalid GIC ranges");
    gicd_phys = reg[0]; gicc_phys = reg[2];
    dt_cells("/arm-io/legacy-interrupt-controller", "reg", reg, 2);
    if ((reg[0]&0xfff) || reg[1]!=0x1000) panic("Tegra30 DT: invalid LIC range");
    lic_phys = reg[0];
    dt_cells("/cpus/cpu0", "timebase-frequency", &hz, 1);
    /* TIMERUS is a 1 MHz counter; a DT change cannot reprogram that clock. */
    if (hz != 1000000) panic("Tegra30 DT: TIMERUS must run at 1 MHz");
    gPEClockFrequencyInfo.timebase_frequency_hz = hz;
    gPEClockFrequencyInfo.dec_clock_rate_hz = hz;
    PE_early_puts("Tegra30 DT: UART/timer/GIC/LIC/timebase validated\n");
}

static void io_sync(void) { __asm__ volatile("dsb sy" ::: "memory"); }
/* The platform still owns IAR/EOIR and the timer/IPI path. IOKit owns only
 * registered device vectors. Both publication and dispatch exclude teardown;
 * the separate configuration lock permits a handler to mask its own vector. */
static volatile UInt32 io_irq_lock, io_irq_config_lock;
static tegra30_io_irq_handler io_irq_handler;
static void *io_irq_target;
static boolean_t irq_lock(volatile UInt32 *lock)
{
    boolean_t enabled = ml_set_interrupts_enabled(FALSE);
    /* Poll held locks with ordinary reads. Repeated exclusive/barrier
     * attempts needlessly compete with another core's cache maintenance. */
    while (*lock || !OSCompareAndSwap(0, 1, lock))
        __asm__ volatile("yield" ::: "memory");
    __asm__ volatile("dmb ish" ::: "memory");
    return enabled;
}
static void irq_unlock(volatile UInt32 *lock, boolean_t enabled)
{
    __asm__ volatile("dmb ish" ::: "memory");
    *lock = 0;
    ml_set_interrupts_enabled(enabled);
}
int tegra30_install_io_irq_handler(void *target, tegra30_io_irq_handler handler)
{
    if (!target || !handler || !gicd_base || !lic_base) return 0;
    boolean_t enabled = irq_lock(&io_irq_lock);
    int ok = !io_irq_handler;
    if (ok) { io_irq_target = target; io_irq_handler = handler; }
    irq_unlock(&io_irq_lock, enabled);
    return ok;
}
void tegra30_remove_io_irq_handler(void *target)
{
    boolean_t enabled = irq_lock(&io_irq_lock);
    if (io_irq_target == target) { io_irq_handler = 0; io_irq_target = 0; }
    irq_unlock(&io_irq_lock, enabled);
}
int tegra30_configure_io_irq(unsigned irq, int enable)
{
    if (irq < Tegra30FirstDeviceIRQ || irq >= Tegra30IRQCount ||
        !gicd_base || !lic_base) return 0;
    unsigned bank = irq / 32, bit = 1U << (irq % 32);
    unsigned lic = 0x100 * ((irq - 32) / 32);
    boolean_t enabled = irq_lock(&io_irq_config_lock);
    if (enable) {
        /* Device SPIs are level high and target CPU0. Preserve adjacent IRQs. */
        unsigned shift = (irq % 16) * 2, cfg = 0xc00 + 4 * (irq / 16);
        REG(gicd_base, cfg) &= ~(3U << shift);
        shift = (irq % 4) * 8;
        unsigned priority = 0x400 + 4 * (irq / 4), route = 0x800 + 4 * (irq / 4);
        REG(gicd_base, priority) = (REG(gicd_base, priority) & ~(255U << shift)) | (0xa0U << shift);
        REG(gicd_base, route) = (REG(gicd_base, route) & ~(255U << shift)) | (1U << shift);
        REG(lic_base, lic + 0x24) = bit;
        io_sync();
        REG(gicd_base, 0x100 + 4 * bank) = bit;
    } else {
        REG(gicd_base, 0x180 + 4 * bank) = bit;
        io_sync();
        REG(lic_base, lic + 0x28) = bit;
    }
    io_sync();
    irq_unlock(&io_irq_config_lock, enabled);
    return 1;
}
static int tegra_halt_restart(unsigned int type)
{
    switch (type) {
    case kPERestartCPU:
    case kPEPanicRestartCPU:
    case kPEHaltCPU:
    case kPEHangCPU:
        break;
    default:
        return 0;
    }
    /* UP: exclude both the feeder and interrupts. This path cannot depend on
     * IOKit, locks, allocation, a working scheduler, or the watchdog driver. */
    ml_set_interrupts_enabled(FALSE);
    __asm__ volatile("cpsid aif" ::: "memory");
    if (type == kPERestartCPU || type == kPEPanicRestartCPU) {
        /* PMC_CNTRL.MAIN_RST resets the SoC directly, independently of WDT0.
         * Preserve the PMC's other control bits and retained scratch state. */
        REG(pmc_base, 0) |= 1U << 4;
        io_sync();
    } else if (type == kPEHaltCPU) {
        /* An intentional halt must not be undone by an inherited watchdog. */
        REG(timer_base, 0x10c) = 0xc45a;
        io_sync();
        REG(timer_base, 0x108) = 2;
        io_sync();
        REG(timer_base, 0x60) = 0;
        io_sync();
        /* Storage and PM-plane shutdown have completed. An armed backend
         * owns a drained bus and can now send the final PMIC byte command. */
        if (poweroff_callback) (void)poweroff_callback(poweroff_target);
    }
    for (;;) __asm__ volatile("wfi");
}
void tegra30_early_putc(char c)
{
    vm_offset_t base;
    if (uart_transition) {
        if (early_count < sizeof(early_text)) early_text[early_count++] = c;
        return;
    }
    base = uart_base ? uart_base : NEXUS7_UART_PHYS;
    unsigned int budget = 100000;
    if (c == '\n') tegra30_early_putc('\r');
    while (!(REG(base, 0x14) & 0x20) && --budget) {}
    if (budget) { REG(base, 0) = (unsigned char)c; io_sync(); }
}
static int tegra_getc(void)
{
    if (!uart_base || !(REG(uart_base, 0x14) & 1)) return -1;
    return REG(uart_base, 0) & 0xff;
}
void tegra30_uart_init(void)
{
    if (!uart_base) {
        vm_offset_t page = ml_io_map(uart_phys & ~0xfffU, 0x1000);
        uart_base = page + (uart_phys & 0xfffU);
    }
    uart_transition = FALSE;
    for (unsigned int i = 0; i < early_count; ++i) tegra30_early_putc(early_text[i]);
    early_count = 0;
}
static void tegra_interrupt_init(void)
{
    uint32_t i, banks;
    gicd_base = ml_io_map(gicd_phys, 0x1000);
    gicc_base = ml_io_map(gicc_phys & ~0xfffU, 0x1000) + 0x100;
    lic_base = ml_io_map(lic_phys, 0x1000);
    timer_base = ml_io_map(timer_phys, 0x1000);
    pmc_base = ml_io_map(pmc_phys & ~0xfffU, 0x1000) + (pmc_phys & 0xfffU);
    car_base = ml_io_map(0x60006000, 0x1000);
    flow_base = ml_io_map(0x60007000, 0x1000);
    evp_base = ml_io_map(0x6000f000, 0x1000);
    scu_base = ml_io_map(0x50040000, 0x1000);
    /* locore enables the SCU before caching any kernel data. Invalidating
     * its duplicate tags here would lose tracking of the master's lines. */
    if (!(REG(scu_base, 0) & 1)) panic("Tegra30 SCU was not enabled at entry");
#if TEGRA30_CPU_ERRATA
    /* Also cover an entry with the loader's MMU already enabled. DIAG[0]
     * is RAZ on A9: never use readback to decide that the write is optional. */
    REG(scu_base, 0x30) = REG(scu_base, 0x30) | 1;
    io_sync();
#endif
    PE_halt_restart = tegra_halt_restart;
    REG(gicd_base, 0) = 0;
    REG(gicc_base, 0) = 0;
    banks = (REG(gicd_base, 4) & 31) + 1;
    for (i = 0; i < banks; ++i) {
        REG(gicd_base, 0x180 + 4*i) = 0xffffffffU;
        REG(gicd_base, 0x280 + 4*i) = 0xffffffffU;
    }
    /* Mask legacy interrupt controllers, then route only TIMER1 to CPU0. */
    for (i = 0; i < 5; ++i) {
        REG(lic_base, 0x28 + 0x100*i) = 0xffffffffU;
        REG(lic_base, 0x2c + 0x100*i) = 0; /* Route IRQ, not FIQ. */
        REG(lic_base, 0x1c + 0x100*i) = 0xffffffffU; /* Clear forced IRQs. */
    }
    REG(lic_base, 0x24) = 1;
    REG(timer_base, 0) = 0;
    REG(timer_base, 4) = 1U << 30;
    REG(gicd_base, 0x420) = 0x80808080U;
    REG(gicd_base, 0x820) = 0x01010101U;
    REG(gicd_base, 0xc08) &= ~3U; /* SPI0 level sensitive */
    REG(gicd_base, 0x104) = 1;
    REG(gicc_base, 4) = 0xff;
    REG(gicc_base, 8) = 0;
    io_sync();
    REG(gicd_base, 0) = 1;
    REG(gicc_base, 0) = 1;
    io_sync();
}
static uint64_t tegra_timebase(void)
{
    boolean_t enabled;
    uint32_t now;
    uint64_t result;
    if (!clock_ready) return 0;
    /* IRQ exclusion plus a raw atomic lock protects the shared wrap extension.
     * TIMER1 samples at least once every 2^32 us, including idle. */
    enabled = ml_set_interrupts_enabled(FALSE);
    while (timebase_lock || !OSCompareAndSwap(0, 1, &timebase_lock))
        __asm__ volatile("yield" ::: "memory");
    __asm__ volatile("dmb ish" ::: "memory");
    now = REG(timer_base, 0x10);
    elapsed_usec += (uint32_t)(now - last_usec);
    last_usec = now;
    result = elapsed_usec;
    __asm__ volatile("dmb ish" ::: "memory");
    timebase_lock = 0;
    ml_set_interrupts_enabled(enabled);
    return result;
}
uint64_t tegra30_timebase_suspend(void)
{
    return tegra_timebase();
}
void tegra30_timebase_resume(uint64_t value)
{
    /* No secondary or timer IRQ is active during this CPU0 transition. */
    elapsed_usec = value;
    last_usec = REG(timer_base, 0x10);
    io_sync();
}
static void tegra_timer_enabled(int enabled)
{
    if (!timer_base || get_cpu_number() != 0) return;
    REG(timer_base, 0) = enabled ? (0xc0000000U | (TICK_US - 1)) : 0;
    io_sync();
}
static uint64_t tegra_timer_value(void) { return REG(timer_base, 4) & 0x1fffffffU; }
static void tegra_timebase_init(void)
{
    last_usec = REG(timer_base, 0x10);
    elapsed_usec = 0;
    clock_ready = TRUE;
    gPEClockFrequencyInfo.timebase_frequency_hz = 1000000;
    gPEClockFrequencyInfo.dec_clock_rate_hz = 1000000;
    rtc_configure(1000000);
    tegra_timer_enabled(TRUE);
}
extern void tegra30_dispatch_ipi(unsigned);
extern unsigned arm_smp_timer_mask(void);
extern void arm_smp_tick(arm_saved_state_t *);
static void tegra_handle_interrupt(void *context)
{
    uint32_t ack = REG(gicc_base, 0xc), irq = ack & 0x3ff;
    if (irq >= 1020) return; /* GIC special/spurious IDs have no EOI. */
    if (irq == TIMER_IRQ) {
#if TEGRA30_PROFILE
        tegra30_profile_record(((arm_saved_state_t *)context)->pc,((arm_saved_state_t *)context)->lr);
#endif
        REG(timer_base, 4) = 1U << 30;
        io_sync();
        (void)tegra_timebase();
        arm_smp_tick((arm_saved_state_t *)context);
        rtclock_intr((arm_saved_state_t *)context);
        unsigned targets = arm_smp_timer_mask();
        if (targets) REG(gicd_base, 0xf00) = (targets << 16) | 1;
    } else if (irq == 0) {
        unsigned physical;
        __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(physical));
        tegra30_dispatch_ipi(physical & 3);
    } else if (irq == 1) {
        arm_smp_tick((arm_saved_state_t *)context);
        rtclock_intr((arm_saved_state_t *)context);
    } else {
        boolean_t enabled = irq_lock(&io_irq_lock);
        if (io_irq_handler && irq >= Tegra30FirstDeviceIRQ && irq < Tegra30IRQCount)
            io_irq_handler(io_irq_target, irq);
        else {
            /* Unclaimed IDs must not cause an interrupt storm. */
            REG(gicd_base, 0x180 + 4*(irq / 32)) = 1U << (irq % 32);
            if (irq >= Tegra30FirstDeviceIRQ && irq < Tegra30IRQCount)
                (void)tegra30_configure_io_irq(irq, 0);
        }
        irq_unlock(&io_irq_lock, enabled);
    }
    if (irq >= 32 && irq < 192)
        REG(lic_base, 0x1c + 0x100*((irq - 32)/32)) = 1U << ((irq - 32)%32);
    io_sync();
    REG(gicc_base, 0x10) = ack; /* Preserve the complete acknowledge token. */
    io_sync();
}
static void tegra_framebuffer_init(void)
{
    if (PE_state.video.v_baseAddr) {
        kprintf("Tegra30 framebuffer: %ux%u, depth %u, stride %u, PA 0x%lx\n",
            (unsigned)PE_state.video.v_width, (unsigned)PE_state.video.v_height,
            (unsigned)PE_state.video.v_depth, (unsigned)PE_state.video.v_rowBytes,
            PE_state.video.v_baseAddr & ~3UL);
    }
    initialize_screen(&PE_state.video, kPETextMode);
}
/* GIC SGI0 carries scheduler ASTs; SGI1 supplies periodic slave timer ticks.
 * Full TLB invalidations use the Cortex-A9 inner-shareable hardware path. */
void tegra30_signal_cpu(unsigned physical)
{
    io_sync();
    REG(gicd_base, 0xf00) = (1U << (16 + physical));
    io_sync();
}
void tegra30_init_cpu(void)
{
#if TEGRA30_CPU_ERRATA
    uint32_t midr, dscr, diagnostic = 0;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(midr));
    __asm__ volatile("mrc p14, 0, %0, c0, c1, 0" : "=r"(dscr));
    if (!(dscr & (1U << 18)))
        __asm__ volatile("mrc p15, 0, %0, c15, c0, 1" : "=r"(diagnostic));
    kprintf("[tegra-cpu] midr=%08x nonsecure=%u diagnostic=%08x\n",
        midr, (dscr >> 18) & 1, diagnostic);
#endif
    REG(gicc_base, 0) = 0;
    REG(gicd_base, 0x180) = 0xffff0000U;
    REG(gicd_base, 0x280) = 0xffffffffU;
    REG(gicd_base, 0x400) = 0x80808080U;
    REG(gicd_base, 0x100) = 3;
    REG(gicc_base, 4) = 0xff;
    REG(gicc_base, 8) = 0;
    REG(gicc_base, 0) = 1;
    io_sync();
}
void tegra30_park_cpu(void)
{
    /* The scheduler has published its sleep token. Publish reset-safe state
     * with D-cache off while SCU snooping still works, then leave coherency
     * without further memory accesses. CPU0 can assert reset after the ack. */
    ml_set_interrupts_enabled(FALSE);
    __asm__ volatile("cpsid aif" ::: "memory");
    unsigned cpu;
    __asm__ volatile("mrc p15,0,%0,c0,c0,5" : "=r"(cpu));
    cpu&=3;
    volatile uint32_t *ack=&secondary_parked[cpu];
    arm_dcache_wbinv_all();
    __asm__ volatile(
        "mrc p15,0,r0,c1,c0,0\n"
        "bic r0,r0,#4\n"
        "mcr p15,0,r0,c1,c0,0\n"
        "dsb sy\n isb sy\n"
        "mov r0,#1\n str r0,[%0]\n dsb sy\n"
        "mrc p15,0,r0,c1,c0,1\n"
        "bic r0,r0,#0x41\n"
        "mcr p15,0,r0,c1,c0,1\n"
        "dsb sy\n isb sy\n"
        "1: wfi\n b 1b\n" :: "r"(ack) : "r0","memory");
    __builtin_unreachable();
}
int tegra30_stop_cpu(unsigned cpu)
{
    if (!cpu || cpu>=4 || get_cpu_number()!=0) return 0;
    uint32_t begin=REG(timer_base,0x10);
    while (!secondary_parked[cpu])
        if ((uint32_t)(REG(timer_base,0x10)-begin)>100000) return 0;
    REG(car_base,0x340) = 0x1111U<<cpu;
    io_sync();
    unsigned domain=cpu+8;
    begin=REG(timer_base,0x10);
    while (REG(pmc_base,0x30)&0x100)
        if ((uint32_t)(REG(timer_base,0x10)-begin)>100000) return 0;
    if (REG(pmc_base,0x38)&(1U<<domain)) {
        REG(pmc_base,0x30)=0x100|domain;
        io_sync();
        begin=REG(timer_base,0x10);
        while (REG(pmc_base,0x38)&(1U<<domain))
            if ((uint32_t)(REG(timer_base,0x10)-begin)>100000) return 0;
    }
    return 1;
}
kern_return_t tegra30_start_cpu(unsigned cpu, vm_offset_t entry)
{
    unsigned domain = cpu + 8;
    uint32_t reset = 0x1111U << cpu;
    uint32_t begin;
    if (cpu == 0 || cpu >= 4) return KERN_INVALID_ARGUMENT;
    secondary_parked[cpu]=0;
    REG(car_base, 0x340) = reset;
    REG(flow_base, 0x14 + (cpu-1)*8) = 0;
    io_sync();
    if (!(REG(pmc_base, 0x38) & (1U << domain))) {
        /* START is a command bit, not a completion indication. Boot CPUs
         * sequentially and acknowledge each request through POWERGATE_STATUS. */
        REG(pmc_base, 0x30) = 0x100 | domain;
        io_sync();
        begin = REG(timer_base, 0x10);
        while (!(REG(pmc_base, 0x38) & (1U << domain)))
            if ((uint32_t)(REG(timer_base, 0x10)-begin) > 100000) {
                kprintf("[smp] CPU%u power timeout status=0x%x toggle=0x%x\n", cpu,
                    REG(pmc_base, 0x38), REG(pmc_base, 0x30));
                return KERN_FAILURE;
            }
    }
    REG(car_base, 0x4c) &= ~(1U << (8+cpu));
    io_sync();
    begin = REG(timer_base, 0x10);
    while ((uint32_t)(REG(timer_base, 0x10)-begin) < 10) {}
    REG(pmc_base, 0x34) = 1U << domain;
    io_sync();
    begin = REG(timer_base, 0x10);
    while ((uint32_t)(REG(timer_base, 0x10)-begin) < 10) {}
    REG(evp_base, 0x100) = entry;
    io_sync();
    if (REG(evp_base, 0x100) != entry) panic("Tegra30 reset vector is locked");
    REG(flow_base, 0x18 + (cpu-1)*8) = 0;
    REG(car_base, 0x344) = reset;
    io_sync();
    return KERN_SUCCESS;
}

void PE_init_SocSupport_stub(void)
{
    gPESocDispatch.uart_getc = tegra_getc;
    gPESocDispatch.uart_putc = tegra30_early_putc;
    gPESocDispatch.uart_init = tegra30_uart_init;
    gPESocDispatch.interrupt_init = tegra_interrupt_init;
    gPESocDispatch.timebase_init = tegra_timebase_init;
    gPESocDispatch.get_timebase = tegra_timebase;
    gPESocDispatch.handle_interrupt = tegra_handle_interrupt;
    gPESocDispatch.timer_value = tegra_timer_value;
    gPESocDispatch.timer_enabled = tegra_timer_enabled;
    gPESocDispatch.framebuffer_init = tegra_framebuffer_init;
    tegra30_uart_init();
    PE_early_puts("Tegra30 Nexus7: serial/GIC/TIMER1, Cortex-A9 SMP\n");
}
#endif
