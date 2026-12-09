/* SPDX-License-Identifier: BSD-2-Clause
 * Apple IOService PM policy, shared power-I2C and the final polled shutdown.
 */
#include "Tegra30PMIC.h"
#include "Tegra30GPIO.h"
#include "Tegra30I2C5.h"
#include "Tegra30I2CPacket.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSData.h>
#include <pexpert/arm/tegra30_power.h>
static const unsigned busPins[]={206,207};
static bool pmicString(IOService *p,const char *key,const char *value) {
    OSData *d=OSDynamicCast(OSData,p->getProperty(key));unsigned n=strlen(value)+1;
    return d && d->getLength()==n && !memcmp(d->getBytesNoCopy(),value,n);
}
OSDefineMetaClassAndStructors(Tegra30PMIC,IOService)
Tegra30PMIC *Tegra30PMIC::copyController() {
    OSDictionary *match=serviceMatching("Tegra30PMIC");if(!match)return 0;
    IOService *s=waitForMatchingService(match,5000000000ULL);match->release();
    Tegra30PMIC *p=OSDynamicCast(Tegra30PMIC,s);if(s && !p)s->release();return p;
}
bool Tegra30PMIC::init(OSDictionary *d) {
    bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));lock=0;gpio=0;
    model=NexusPMIC::Unconfigured;state=TegraDVFS::State();requested=TegraDVFS::Count-1;verifiedCoreUV=0;
    online=pmReady=claimed=armed=late=lateDelayFault=false;lastError=NexusPMIC::NotReady;
    return IOService::init(d);
}
bool Tegra30PMIC::start(IOService *p) {
    if(!IOService::start(p) || !pmicString(p,"PMICProfile","asus,grouper-pmic"))return false;
    const uint32_t ranges[]={0x7000d000,0x100,0x60006000,0x1000,0x6000d000,0x1000,
        0x70003000,0x400,0x60007000,0x1000,0x60005000,0x1000};
    OSData *reg=OSDynamicCast(OSData,p->getProperty("reg"));
    if(!reg || reg->getLength()!=sizeof(ranges) || memcmp(reg->getBytesNoCopy(),ranges,sizeof(ranges)))return false;
    if(pmicString(p,"PMICModel","max77663"))model=NexusPMIC::Max77663;
    else if(pmicString(p,"PMICModel","tps65911"))model=NexusPMIC::TPS65911;
    else if(pmicString(p,"PMICModel","grouper-straps")) {
        gpio=Tegra30GPIO::copyController();if(!gpio)return false;
        const unsigned port=NexusGPIO::port(82);
        const uint32_t function=gpio->readRegister(port),output=gpio->readRegister(port+0x10),
            input=gpio->readRegister(port+0x30);
        model=NexusPMIC::grouperModel(function,output,input);
        if(model==NexusPMIC::Unconfigured)return false;
        setProperty("PMICBoardStraps",input&12,32);
    }
    else if(!pmicString(p,"PMICModel","unconfigured"))return false;
    lock=IOLockAlloc();if(!lock)return false;
    if(model!=NexusPMIC::Unconfigured) {
        if(!gpio)gpio=Tegra30GPIO::copyController();
        if(!gpio || !(claimed=gpio->claim(NexusI2C5::gpioOwner(),busPins,2)))return false;
        for(unsigned i=0;i<6;++i) {
            maps[i]=p->mapDeviceMemoryWithIndex(i,kIOMapInhibitCache);
            if(!maps[i] || maps[i]->getPhysicalAddress()!=ranges[2*i] ||
               maps[i]->getLength()!=ranges[2*i+1] || !maps[i]->getAddress())return false;
            banks[i]=(volatile uint32_t *)maps[i]->getAddress();
        }
        if(!NexusI2C5::acquire())return false;
        bool prepared=NexusI2C5::prepare(*this);unsigned core=0;
        lastError=prepared?NexusPMIC::cpuVoltage(*this,model,state.uv):NexusPMIC::NotReady;
        if(!lastError)lastError=NexusPMIC::coreVoltage(*this,model,core);
        NexusI2C5::release();if(lastError)return false;
        verifiedCoreUV=core;
    }
    IOPMPowerState states[TegraDVFS::Count+1];bzero(states,sizeof(states));
    for(unsigned i=0;i<=TegraDVFS::Count;++i) {
        states[i].version=1;
        if(i) {states[i].capabilityFlags=kIOPMDeviceUsable;
            states[i].inputPowerRequirement=states[i].outputPowerCharacter=kIOPMPowerOn;}
    }
    PMinit();pmReady=true;
    if(registerPowerDriver(this,states,TegraDVFS::Count+1)!=kIOReturnSuccess)return false;
    online=true;publish();p->joinPMtree(this);changePowerStateTo(requested+1);registerService();return true;
}
void Tegra30PMIC::publish() {
    setProperty("PMICModel",model==NexusPMIC::Max77663?"max77663":model==NexusPMIC::TPS65911?"tps65911":"unconfigured");
    setProperty("DVFSSupported",configured());setProperty("PMICPowerOffSupported",configured());
    setProperty("PMICCoreVoltageUV",verifiedCoreUV,32);
    setProperty("DVFSFrequencyHz",state.hz,32);setProperty("DVFSVoltageUV",state.uv,32);
    setProperty("DVFSFault",state.fault);setProperty("DVFSSuspended",state.suspended);
    setProperty("DVFSLastError",lastError,32);setProperty("PMICPowerOffArmed",armed);
    setProperty("DVFSOperatingPoints",(void *)TegraDVFS::points,sizeof(TegraDVFS::points));
}
IOReturn Tegra30PMIC::setPowerState(unsigned long ordinal,IOService *) {
    if(!lock)return IOPMAckImplied;
    IOLockLock(lock);
    if(!online || armed || ordinal>TegraDVFS::Count)lastError=NexusPMIC::NotReady;
    else if(!ordinal)state.suspended=true;
    else {
        state.suspended=false;
        if(model!=NexusPMIC::Unconfigured && NexusI2C5::acquire()) {
            lastError=NexusI2C5::prepare(*this)?TegraDVFS::transition(*this,model,state,ordinal-1):NexusPMIC::NotReady;
            NexusI2C5::release();
        } else lastError=NexusPMIC::NotReady;
    }
    publish();IOLockUnlock(lock);return IOPMAckImplied;
}
IOReturn Tegra30PMIC::setAggressiveness(unsigned long type,unsigned long level) {
    if(type!=kPMSetProcessorSpeed)return IOService::setAggressiveness(type,level);
    if(level>=TegraDVFS::Count)return kIOReturnBadArgument;
    if(!configured())return kIOReturnNotReady;
    // Apple's zero setting is full speed; larger values request reduction.
    requested=TegraDVFS::Count-1-level;return changePowerStateTo(requested+1);
}
void Tegra30PMIC::systemWillShutdown(IOOptionBits type) {
    if(type==kIOMessageSystemWillPowerOff && lock) {
        IOLockLock(lock);
        if(configured() && !armed && NexusI2C5::quiesce()) {
            // Retain all MMIO, pin leases and target for the final IRQ-off call.
            // Do not send the power-off command during this notification.
            retain();late=true;state.suspended=true;
            armed=tegra30_arm_poweroff(this,finalPowerOff)!=0;
            if(!armed) {late=false;release();}
        }
        publish();IOLockUnlock(lock);
    }
    IOService::systemWillShutdown(type);
}
int Tegra30PMIC::finalPowerOff(void *target) {
    Tegra30PMIC *p=static_cast<Tegra30PMIC *>(target);
    if(!p->armed || !p->late)return 0;
    // Bounded polling only, including GPIO mode selected by earlier users.
    p->lateDelayFault=false;
    if(!NexusI2C5::prepare(*p) || p->lateDelayFault)return 0;
    return NexusPMIC::powerOff(*p,p->model)==NexusPMIC::Success;
}
uint32_t Tegra30PMIC::read(unsigned bank,unsigned offset) {
    if(bank==NexusI2C5::GPIO && !late)return gpio->readRegister(offset);
    NexusI2C5::mmioBarrier();uint32_t v=banks[bank][offset/4];NexusI2C5::mmioBarrier();return v;
}
void Tegra30PMIC::write(unsigned bank,unsigned offset,uint32_t value) {
    if(bank==NexusI2C5::GPIO && !late) {gpio->writeMasked(NexusI2C5::gpioOwner(),offset,value);return;}
    banks[bank][offset/4]=value;NexusI2C5::mmioBarrier();
}
void Tegra30PMIC::delayUS(unsigned value) {
    if(!late) {IODelay(value);return;}
    if(lateDelayFault)return;
    // The final halt cannot use mach_absolute_time/IODelay: a stopped CPU
    // might own the timebase extension's raw lock. Poll TIMERUS directly.
    uint32_t start=read(5,0x10);unsigned budget=1000000;
    while((uint32_t)(read(5,0x10)-start)<value && --budget) {}
    if(!budget)lateDelayFault=true;
}
bool Tegra30PMIC::read8(unsigned slave,uint8_t reg,uint8_t &v) {
    if(lateDelayFault)return false;
    bool ok=NexusI2C5::readRegister(*this,slave,reg,&v,1);return ok && !lateDelayFault;
}
bool Tegra30PMIC::write8(unsigned slave,uint8_t reg,uint8_t v) {
    if(lateDelayFault)return false;
    bool ok=NexusI2C5::writeByteRegister(*this,slave,reg,v);return ok && !lateDelayFault;
}
void Tegra30PMIC::cleanup() {
    if(pmReady) {PMstop();pmReady=false;}
    if(lock) {IOLockLock(lock);online=false;IOLockUnlock(lock);}
}
void Tegra30PMIC::stop(IOService *p) {cleanup();IOService::stop(p);}
void Tegra30PMIC::free() {
    cleanup();
    if(gpio) {if(claimed)gpio->releasePins(NexusI2C5::gpioOwner(),busPins,2);gpio->release();}
    for(unsigned i=0;i<6;++i)if(maps[i])maps[i]->release();
    if(lock)IOLockFree(lock);IOService::free();
}
