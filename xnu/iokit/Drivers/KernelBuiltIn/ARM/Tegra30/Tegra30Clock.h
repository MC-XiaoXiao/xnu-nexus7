/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_CLOCK_H
#define TEGRA30_CLOCK_H
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include "Tegra30LCDClock.h"

/* CAR stays powered in runtime idle. Only the exclusive DISPLAY1 leaf may be
 * reset/gated. PLLD, PWM and host1x retain their existing shared-root policy. */
class Tegra30Clock : public IOService {
    OSDeclareDefaultStructors(Tegra30Clock)
    IOMemoryMap *mapping;
    volatile uint32_t *registers;
    IOLock *lock;
    IOService *displayOwner;
    bool online,pmReady,displayFault;
    void cleanup();
public:
    static Tegra30Clock *copyController();
    virtual bool init(OSDictionary * = 0);
    virtual bool start(IOService *);
    virtual void stop(IOService *);
    virtual void free();
    virtual void joinPMtree(IOService *);
    virtual IOReturn setPowerState(unsigned long,IOService *);
    virtual unsigned long initialPowerStateForDomainState(IOPMPowerFlags);
    bool claimDisplay(IOService *);
    void releaseDisplay(IOService *);
    bool prepareDisplayPWM(IOService *,TegraLCD::ClockState &);
    bool setDisplayPower(IOService *,bool,uint32_t,TegraLCD::ClockState &);

    // Register adapter for the checked clock sequence, used only with lock held.
    uint32_t readBank(unsigned,unsigned);
    void writeBank(unsigned,unsigned,uint32_t);
    void delayUS(unsigned);
};
#endif
