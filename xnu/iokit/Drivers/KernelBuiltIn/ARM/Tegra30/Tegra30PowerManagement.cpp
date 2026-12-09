/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 runtime clock ownership and PMC diagnostics using Apple IOKit PM.
 */
#include "Tegra30Clock.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSData.h>
#if defined(TEGRA30_PMIC) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
#include "Tegra30PMIC.h"
#include <pexpert/arm/tegra30_power.h>
#endif

namespace {
bool resource(IOService *provider,const char *profile,const char *expected,
              const uint32_t *ranges,unsigned size) {
    OSData *p=OSDynamicCast(OSData,provider->getProperty(profile));
    OSData *r=OSDynamicCast(OSData,provider->getProperty("reg"));
    unsigned length=(unsigned)strlen(expected)+1;
    return p && p->getLength()==length && !memcmp(p->getBytesNoCopy(),expected,length) &&
        r && r->getLength()==size && !memcmp(r->getBytesNoCopy(),ranges,size);
}
bool mappingMatches(IOMemoryMap *map,uint32_t address,uint32_t size) {
    return map && map->getPhysicalAddress()==address && map->getLength()==size && map->getAddress();
}
}

OSDefineMetaClassAndStructors(Tegra30Clock,IOService)
Tegra30Clock *Tegra30Clock::copyController() {
    OSDictionary *matching=serviceMatching("Tegra30Clock");
    if(!matching)return 0;
    IOService *service=waitForMatchingService(matching,5000000000ULL);
    matching->release();
    Tegra30Clock *clock=OSDynamicCast(Tegra30Clock,service);
    if(service && !clock)service->release();
    return clock;
}
bool Tegra30Clock::init(OSDictionary *dictionary) {
    mapping=0;registers=0;lock=0;displayOwner=0;online=pmReady=displayFault=false;
    return IOService::init(dictionary);
}
bool Tegra30Clock::start(IOService *provider) {
    if(!IOService::start(provider))return false;
    const uint32_t ranges[]={0x60006000,0x1000};
    if(!resource(provider,"ClockProfile","nvidia,tegra30-car-runtime",ranges,sizeof(ranges)))return false;
    lock=IOLockAlloc();mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
    if(!lock || !mappingMatches(mapping,ranges[0],ranges[1])) {cleanup();return false;}
    registers=(volatile uint32_t *)mapping->getAddress();
    IOPMPowerState states[2];bzero(states,sizeof(states));
    states[0].version=states[1].version=1;
    states[1].capabilityFlags=kIOPMDeviceUsable;
    states[1].inputPowerRequirement=states[1].outputPowerCharacter=kIOPMPowerOn;
    PMinit();pmReady=true;
    if(registerPowerDriver(this,states,2)!=kIOReturnSuccess) {cleanup();return false;}
    online=true;
    provider->joinPMtree(this);
    changePowerStateTo(1);
    setProperty("ClockPolicy","exclusive DISPLAY1; retain shared PLLD/PWM/host1x");
    setProperty("DVFSSupported",false);
    setProperty("ClockOscillatorHz",TegraLCD::oscillator(readBank(TegraLCD::CAR,0x50)),32);
    registerService();return true;
}
void Tegra30Clock::joinPMtree(IOService *child) {addPowerChild(child);}
unsigned long Tegra30Clock::initialPowerStateForDomainState(IOPMPowerFlags flags) {
    return (flags&kIOPMPowerOn)?1:0;
}
IOReturn Tegra30Clock::setPowerState(unsigned long state,IOService *) {
    if(!lock)return IOPMAckImplied;
    IOLockLock(lock);
    bool busy=online && !state && displayOwner &&
        !(readBank(TegraLCD::CAR,4)&TegraLCD::DisplayClock) &&
        (readBank(TegraLCD::CAR,0x10)&TegraLCD::DisplayClock);
    // Never stop a live scanout to satisfy a parent PM request. The child
    // normally completes Off first; report a violated dependency explicitly.
    IOReturn error=state>1?kIOReturnBadArgument:busy?kIOReturnBusy:kIOReturnSuccess;
    IOLockUnlock(lock);
    setProperty("ClockLastPowerError",(uint32_t)error,32);
    return IOPMAckImplied;
}
void Tegra30Clock::cleanup() {
    if(lock) {IOLockLock(lock);online=false;displayOwner=0;IOLockUnlock(lock);}
    if(pmReady) {PMstop();pmReady=false;}
    // Existing clients can still hold this service while stop completes.
    // Their calls check online under lock; MMIO/lock live until final free.
}
void Tegra30Clock::stop(IOService *provider) {cleanup();IOService::stop(provider);}
void Tegra30Clock::free() {
    cleanup();
    if(mapping) {mapping->release();mapping=0;registers=0;}
    if(lock) {IOLockFree(lock);lock=0;}
    IOService::free();
}
bool Tegra30Clock::claimDisplay(IOService *owner) {
    if(!owner || !lock)return false;
    IOLockLock(lock);
    bool ok=online && !displayFault && (!displayOwner || displayOwner==owner);
    if(ok)displayOwner=owner;
    IOLockUnlock(lock);return ok;
}
void Tegra30Clock::releaseDisplay(IOService *owner) {
    if(!lock)return;
    IOLockLock(lock);if(displayOwner==owner)displayOwner=0;IOLockUnlock(lock);
}
bool Tegra30Clock::prepareDisplayPWM(IOService *owner,TegraLCD::ClockState &state) {
    if(!owner || !lock)return false;
    IOLockLock(lock);
    bool ok=online && displayOwner==owner && TegraLCD::enablePWM(*this,state);
    IOLockUnlock(lock);return ok;
}
bool Tegra30Clock::setDisplayPower(IOService *owner,bool on,uint32_t rate,TegraLCD::ClockState &state) {
    if(!owner || !lock)return false;
    IOLockLock(lock);
    // CAR is physically always on, including before the asynchronous initial
    // PM request finishes. LCD must be able to adopt/prepare its boot scanout
    // before it registers as a PM child. PM state is not an MMIO-ready flag.
    bool ok=online && displayOwner==owner;
    if(ok) {
        ok=TegraLCD::disableClocks(*this,state);
        displayFault=!ok;
        if(ok && on)ok=TegraLCD::enableClocks(*this,state,rate);
        // A failed enable may have deasserted reset. Restore the safe leaf
        // state before returning failure; leave shared parents untouched.
        if(!ok && on)displayFault=!TegraLCD::disableClocks(*this,state);
    }
    IOLockUnlock(lock);return ok;
}
uint32_t Tegra30Clock::readBank(unsigned,unsigned offset) {
    OSSynchronizeIO();uint32_t value=registers[offset/4];OSSynchronizeIO();return value;
}
void Tegra30Clock::writeBank(unsigned,unsigned offset,uint32_t value) {
    registers[offset/4]=value;OSSynchronizeIO();
}
void Tegra30Clock::delayUS(unsigned value) {IODelay(value);}

/* PMC remains always on. CPU/DRAM/MC islands are owned by the ARM bootstrap,
 * scheduler and memory subsystem; a runtime device Off must not toggle them. */
class Tegra30PowerManagement : public IOService {
    OSDeclareDefaultStructors(Tegra30PowerManagement)
    IOMemoryMap *mapping;
    IOPMrootDomain *root;
    bool pmReady,sleepAllowed;
public:
    virtual bool init(OSDictionary *dictionary=0) {
        mapping=0;root=0;pmReady=sleepAllowed=false;return IOService::init(dictionary);
    }
    virtual bool start(IOService *provider) {
        if(!IOService::start(provider))return false;
        const uint32_t ranges[]={0x7000e400,0x400};
        if(!resource(provider,"PowerProfile","asus,grouper-runtime",ranges,sizeof(ranges)))return false;
        mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
        if(!mappingMatches(mapping,ranges[0],ranges[1]))return false;
        root=getPMRootDomain();if(!root)return false;
#if defined(TEGRA30_PMIC) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
        bool pmicReady=false;
        Tegra30PMIC *pmic=Tegra30PMIC::copyController();
        if(pmic) {pmicReady=pmic->configured();pmic->release();}
        OSData *enable=OSDynamicCast(OSData,provider->getProperty("enable-lp1"));
        OSData *wake=OSDynamicCast(OSData,provider->getProperty("lp1-wake-seconds"));
        const uint32_t *on=enable && enable->getLength()==4?(const uint32_t *)enable->getBytesNoCopy():0;
        const uint32_t *seconds=wake && wake->getLength()==4?(const uint32_t *)wake->getBytesNoCopy():0;
        const uint32_t rangesAgain[]={0x7000e400,0x400};
        sleepAllowed=pmicReady && on && *on==1 && seconds &&
            resource(provider,"SuspendProfile","asus,grouper-lp1",rangesAgain,sizeof(rangesAgain)) &&
            tegra30_configure_suspend(*seconds);
        setProperty("PMICPowerOffSupported",pmicReady);
#else
        setProperty("PMICPowerOffSupported",false);
#endif
        // setProperty alone does not update rootDomain's internal sleep switch.
        OSDictionary *policy=OSDictionary::withCapacity(1);if(!policy)return false;
        bool ok=policy->setObject("SleepDisabled",sleepAllowed?kOSBooleanFalse:kOSBooleanTrue);
        IOReturn result=ok?root->setProperties(policy):kIOReturnNoMemory;
        policy->release();if(result!=kIOReturnSuccess)return false;
        root->setProperty("IOSleepSupported",sleepAllowed);
        setProperty("SystemSuspendSupported",sleepAllowed);
        setProperty("SystemSuspendMode",sleepAllowed?"LP1; RTC alarm wake":"disabled by board profile");
        setProperty("LP0Supported",false);
        setProperty("RuntimePowerManagement",true);
        snapshot();
        IOPMPowerState states[2];bzero(states,sizeof(states));
        states[0].version=states[1].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        states[1].inputPowerRequirement=states[1].outputPowerCharacter=kIOPMPowerOn;
        PMinit();pmReady=true;
        if(registerPowerDriver(this,states,2)!=kIOReturnSuccess)return false;
        provider->joinPMtree(this);changePowerStateTo(1);registerService();
        IOLog("[tegra-power] runtime PM ready; LP1 %s\n",sleepAllowed?"configured":"disabled by board profile");
        return true;
    }
    void snapshot() {
        volatile uint32_t *pmc=(volatile uint32_t *)mapping->getAddress();
        OSSynchronizeIO();
        setProperty("PMCPowerGateStatus",pmc[0x38/4],32);
        setProperty("PMCResetStatus",pmc[0x1b4/4]&7,32);
        setProperty("PMCWakeStatus",pmc[0x14/4],32);
        setProperty("PMCWake2Status",pmc[0x168/4],32);
    }
    virtual IOReturn setPowerState(unsigned long state,IOService *) {
        if(state<=1 && mapping)snapshot();
        return IOPMAckImplied;
    }
    virtual void stop(IOService *provider) {
        disableSleep();
        if(pmReady) {PMstop();pmReady=false;}
        IOService::stop(provider);
    }
    virtual void free() {
        disableSleep();
        if(pmReady)PMstop();
        if(mapping)mapping->release();
        IOService::free();
    }
    void disableSleep() {
        if(!sleepAllowed)return;
        sleepAllowed=false;
#if defined(TEGRA30_PMIC) && defined(TEGRA30_I2C5) && defined(TEGRA30_GPIO)
        tegra30_configure_suspend(0);
#endif
        OSDictionary *p=OSDictionary::withCapacity(1);
        if(p) {p->setObject("SleepDisabled",kOSBooleanTrue);root->setProperties(p);p->release();}
        root->setProperty("IOSleepSupported",false);
    }
};
OSDefineMetaClassAndStructors(Tegra30PowerManagement,IOService)
