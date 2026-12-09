/* SPDX-License-Identifier: BSD-2-Clause */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
extern "C" {
#include <kern/thread.h>
#include <kern/clock.h>
}
extern "C" void _disable_preemption(void);
extern "C" unsigned arm_smp_timer_count(unsigned);
extern "C" volatile UInt32 system_inshutdown;

/* WDT0 uses TIMER5, independently of XNU's TIMER1 and interrupt delivery.
 * Four expirations of (250 ms * period) cause a PMC reset. Never feed from
 * the clock IRQ: that would hide a scheduler/workloop stall. */
static const UInt32 timeoutSeconds = 10, feedMilliseconds = 1000;
static unsigned feeds;
static unsigned maxFeedGapMS, calloutAgeMS, maxCalloutGapMS, calloutStarvations;
static volatile int fault;
static int faultControl SYSCTL_HANDLER_ARGS
{
    int value = 0;
    int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 1 || value > 4) return EINVAL;
    fault = value; /* Aligned word; consumed by the heartbeat thread. */
    return 0;
}
static SYSCTL_UINT(_debug, OID_AUTO, tegra_watchdog_feeds,
    CTLFLAG_RD | CTLFLAG_NOAUTO | CTLFLAG_LOCKED, &feeds, 0, "Watchdog heartbeats");
static SYSCTL_UINT(_debug, OID_AUTO, tegra_watchdog_max_feed_gap_ms,
    CTLFLAG_RD | CTLFLAG_NOAUTO | CTLFLAG_LOCKED, &maxFeedGapMS, 0, "Longest scheduler heartbeat interval");
static SYSCTL_UINT(_debug, OID_AUTO, tegra_watchdog_callout_age_ms,
    CTLFLAG_RD | CTLFLAG_NOAUTO | CTLFLAG_LOCKED, &calloutAgeMS, 0, "Age of shared timer callout witness");
static SYSCTL_UINT(_debug, OID_AUTO, tegra_watchdog_max_callout_gap_ms,
    CTLFLAG_RD | CTLFLAG_NOAUTO | CTLFLAG_LOCKED, &maxCalloutGapMS, 0, "Longest shared timer callout interval");
static SYSCTL_UINT(_debug, OID_AUTO, tegra_watchdog_callout_starvations,
    CTLFLAG_RD | CTLFLAG_NOAUTO | CTLFLAG_LOCKED, &calloutStarvations, 0, "Shared callout gaps exceeding the hardware timeout");
/* Registered only on an explicitly opted-in DEVELOPMENT test boot. Writes
 * retain the sysctl default root-only permission (no CTLFLAG_ANYBODY). */
static SYSCTL_PROC(_debug, OID_AUTO, tegra_watchdog_fault,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_NOAUTO | CTLFLAG_LOCKED,
    0, 0, faultControl, "I", "1=no feed 2=IRQ off 3=scheduler stall 4=panic");

class Tegra30Watchdog : public IOService {
    OSDeclareDefaultStructors(Tegra30Watchdog)
    IOMemoryMap *mapping;
    volatile UInt32 *registers;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    IOLock *stateLock;
    bool workerStarted, stopping, workerExited, calloutLate;
    UInt32 lastFeedUsec, lastCalloutUsec;
    bool testEnabled, installed, published;
    static Tegra30Watchdog *active;
    void write(unsigned offset, UInt32 value) {
        registers[offset/4] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void disarm() {
        write(0x10c, 0xc45a);
        write(0x108, 2);
        write(0x60, 0);
    }
    static void heartbeat(OSObject *owner, IOTimerEventSource *source);
    static void feedThread(void *owner, wait_result_t);
    static IOReturn shutdown(OSObject *owner, void *, void *, void *, void *);
    void releaseResources();
public:
    virtual bool init(OSDictionary *properties = 0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
};
OSDefineMetaClassAndStructors(Tegra30Watchdog, IOService)
Tegra30Watchdog *Tegra30Watchdog::active;

bool Tegra30Watchdog::init(OSDictionary *properties)
{
    if (!IOService::init(properties)) return false;
    mapping = 0; registers = 0; loop = 0; timer = 0;
    stateLock = 0; workerStarted = stopping = workerExited = calloutLate = false;
    lastFeedUsec = lastCalloutUsec = 0;
    testEnabled = installed = published = false;
    return true;
}

bool Tegra30Watchdog::start(IOService *provider)
{
    if (active) return false;
    if (!IOService::start(provider)) return false;
    mapping = provider->mapDeviceMemoryWithIndex(0);
    if (!mapping || mapping->getLength() < 0x110) goto fail;
    registers = (volatile UInt32 *)mapping->getVirtualAddress();
    stateLock = IOLockAlloc();
    if (!stateLock) goto fail;
    loop = IOWorkLoop::workLoop();
    if (!loop) goto fail;
    timer = IOTimerEventSource::timerEventSource(this, heartbeat);
    if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) goto fail;
    installed = true;
    /* Reinitialize the inherited boot watchdog only after the software feed
     * path exists. No dependence on a particular loader or its deadline. */
    disarm();
    // IOTimerEventSource actions run on the shared HIGH thread-call group,
    // even with a private IOWorkLoop. Keep the hardware heartbeat independent
    // of that serialized group, but still dependent on a scheduled thread.
    IOLockLock(stateLock);
    retain();
    {
        thread_t thread;
        if (kernel_thread_start(feedThread, this, &thread) != KERN_SUCCESS) {
            release();
            IOLockUnlock(stateLock);
            goto fail;
        }
        thread_deallocate(thread);
    }
    workerStarted = true;
    write(0x64, 1U << 30);
    write(0x60, 0xc0000000U | 250000U);
    write(0x100, 0x8005U | (timeoutSeconds << 4));
    write(0x108, 1);
    feeds = 0; fault = 0;
    maxFeedGapMS = calloutAgeMS = maxCalloutGapMS = calloutStarvations = 0;
    lastFeedUsec = lastCalloutUsec = registers[0x10/4];
    sysctl_register_oid(&sysctl__debug_tegra_watchdog_feeds);
    sysctl_register_oid(&sysctl__debug_tegra_watchdog_max_feed_gap_ms);
    sysctl_register_oid(&sysctl__debug_tegra_watchdog_callout_age_ms);
    sysctl_register_oid(&sysctl__debug_tegra_watchdog_max_callout_gap_ms);
    sysctl_register_oid(&sysctl__debug_tegra_watchdog_callout_starvations);
    published = true;
    active = this;
#if DEVELOPMENT || DEBUG
    int optIn;
    testEnabled = PE_parse_boot_argn("watchdog_test", &optIn, sizeof(optIn)) && optIn == 1;
    if (testEnabled) sysctl_register_oid(&sysctl__debug_tegra_watchdog_fault);
#endif
    if (timer->setTimeoutMS(feedMilliseconds) != kIOReturnSuccess)
        panic("Tegra30 watchdog: cannot schedule callout witness");
    IOLockUnlock(stateLock);
    setProperty("WatchdogTimeoutSeconds", timeoutSeconds, 32);
    setProperty("WatchdogFeedMilliseconds", feedMilliseconds, 32);
    setProperty("WatchdogHeartbeat", "scheduled kernel thread");
    IOLog("[tegra-watchdog] armed timeout=%us feed=%ums test=%u dedicated-thread=1\n",
          (unsigned)timeoutSeconds, (unsigned)feedMilliseconds, testEnabled);
    registerService();
    return true;
fail:
    releaseResources();
    IOService::stop(provider);
    return false;
}

void Tegra30Watchdog::heartbeat(OSObject *owner, IOTimerEventSource *source)
{
    Tegra30Watchdog *self = (Tegra30Watchdog *)owner;
    // Witness the old feeding path without feeding from it. A gap longer
    // than ten seconds while feedThread keeps running proves callout
    // starvation rather than an unschedulable kernel.
    IOLockLock(self->stateLock);
    UInt32 now = self->registers[0x10/4];
    unsigned gap = (UInt32)(now-self->lastCalloutUsec)/1000;
    self->lastCalloutUsec = now;
    if (gap > maxCalloutGapMS) maxCalloutGapMS = gap;
    bool again = !self->stopping;
    IOLockUnlock(self->stateLock);
    if (again && source->setTimeoutMS(feedMilliseconds) != kIOReturnSuccess)
        panic("Tegra30 watchdog: callout witness lost");
}

void Tegra30Watchdog::feedThread(void *owner, wait_result_t)
{
    Tegra30Watchdog *self = (Tegra30Watchdog *)owner;
    bool shutdownSeen = false, shutdownExpired = false;
    UInt32 shutdownStart = 0;
    IOLockLock(self->stateLock);
    while (!self->stopping) {
        IOLockUnlock(self->stateLock);
        if (self->testEnabled && fault) {
            IOLog("[tegra-watchdog] fault=%d feeds=%u\n", fault, feeds);
            if (fault == 2) {
                ml_set_interrupts_enabled(FALSE);
                for (;;) __asm__ volatile("wfi");
            }
            if (fault == 3) {
                _disable_preemption();
                ml_set_interrupts_enabled(TRUE);
                for (;;) __asm__ volatile("nop");
            }
            if (fault == 4) panic("Tegra30 watchdog test panic");
            // No ping: preserve the explicitly opted-in watchdog fault behavior.
            for (;;) IOSleep(1000);
        }
        UInt32 now = self->registers[0x10/4];
        unsigned gap = (UInt32)(now-self->lastFeedUsec)/1000;
        /* A live feeder must not keep a stuck sync/unmount alive forever.
         * Allow 20 seconds of shutdown progress, then leave the existing
         * ten-second hardware deadline running. Never disable the watchdog
         * or restart it from an interrupt to get around a stalled shutdown. */
        if (system_inshutdown && !shutdownSeen) {
            shutdownSeen = true;
            shutdownStart = now;
        }
        if (shutdownSeen && (UInt32)(now-shutdownStart) >= 20000000U) {
            if (!shutdownExpired)
                kprintf("[tegra-watchdog] shutdown stalled; awaiting hardware reset\n");
            shutdownExpired = true;
        } else {
            self->lastFeedUsec = now;
            if (gap > maxFeedGapMS) maxFeedGapMS = gap;
            self->write(0x108, 1);
            ++feeds;
        }
        // Bounded opt-in telemetry for real SMP stall diagnosis. This is a
        // scheduled-thread observation, never an interrupt feeding path.
        if (self->testEnabled && !shutdownExpired && feeds <= 30) {
            unsigned ticks[4] = {0, 0, 0, 0};
            for (unsigned i = 0; i < 4; ++i)
                ticks[i] = arm_smp_timer_count(i);
            kprintf("[tegra-watchdog] sample feeds=%u gap=%u ticks=%u,%u,%u,%u\n",
                feeds, gap, ticks[0], ticks[1], ticks[2], ticks[3]);
        }
        IOLockLock(self->stateLock);
        calloutAgeMS = (UInt32)(self->registers[0x10/4]-self->lastCalloutUsec)/1000;
        if (calloutAgeMS >= timeoutSeconds*1000) {
            if (!self->calloutLate) {
                ++calloutStarvations;
                IOLog("[tegra-watchdog] shared callout stalled age=%ums feeds=%u\n",calloutAgeMS,feeds);
            }
            self->calloutLate = true;
        } else self->calloutLate = false;
        AbsoluteTime deadline;
        clock_interval_to_deadline(feedMilliseconds,kMillisecondScale,&deadline);
        if (!self->stopping)
            IOLockSleepDeadline(self->stateLock,&self->stopping,deadline,THREAD_UNINT);
    }
    self->workerExited = true;
    IOLockWakeup(self->stateLock,&self->workerExited,false);
    IOLockUnlock(self->stateLock);
    self->release();
    (void)thread_terminate(current_thread());
}

void Tegra30Watchdog::releaseResources()
{
    if (workerStarted) {
        IOLockLock(stateLock);
        stopping = true;
        IOLockWakeup(stateLock,&stopping,false);
        while (!workerExited) IOLockSleep(stateLock,&workerExited,THREAD_UNINT);
        IOLockUnlock(stateLock);
        workerStarted = false;
    }
    if (published) {
        active = 0;
        if (testEnabled) sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_fault);
        sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_feeds);
        sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_max_feed_gap_ms);
        sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_callout_age_ms);
        sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_max_callout_gap_ms);
        sysctl_unregister_oid(&sysctl__debug_tegra_watchdog_callout_starvations);
        loop->runAction(shutdown, this);
        published = false;
    }
    if (timer) timer->cancelTimeout();
    if (installed) {
        loop->removeEventSource(timer);
        installed = false;
    }
    if (timer) { timer->release(); timer = 0; }
    if (loop) { loop->release(); loop = 0; }
    if (mapping) { mapping->release(); mapping = 0; }
    if (stateLock) { IOLockFree(stateLock); stateLock = 0; }
    registers = 0;
}

IOReturn Tegra30Watchdog::shutdown(OSObject *owner, void *, void *, void *, void *)
{
    Tegra30Watchdog *self = (Tegra30Watchdog *)owner;
    self->timer->cancelTimeout();
    self->disarm();
    return kIOReturnSuccess;
}

void Tegra30Watchdog::stop(IOService *provider)
{
    releaseResources();
    IOService::stop(provider);
}
void Tegra30Watchdog::free()
{
    releaseResources();
    IOService::free();
}
