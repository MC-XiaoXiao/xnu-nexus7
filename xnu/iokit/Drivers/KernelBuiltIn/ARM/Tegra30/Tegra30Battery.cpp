/* SPDX-License-Identifier: BSD-2-Clause
 * BQ27541/SMB347 telemetry published through Apple's IOPMPowerSource.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include "Tegra30BatteryHardware.h"
#if defined(TEGRA30_I2C5)
#include "Tegra30I2C5.h"
#endif
#if defined(TEGRA30_GPIO)
#include "Tegra30GPIO.h"
static const unsigned batteryBusGPIOPins[]={206,207};
#endif

class Nexus7Battery : public IOPMPowerSource {
    OSDeclareDefaultStructors(Nexus7Battery)
    void number(const char *name,int value) {
        const OSSymbol *key=OSSymbol::withCString(name);OSNumber *n=OSNumber::withNumber((uint32_t)value,32);
        if (key && n) setPSProperty(key,n);
        if (key) key->release();if (n) n->release();
    }
    void boolean(const char *name,bool value) {
        const OSSymbol *key=OSSymbol::withCString(name);
        if (key) {setPSProperty(key,value?kOSBooleanTrue:kOSBooleanFalse);key->release();}
    }
    void error(const char *name) {
        const OSSymbol *key=OSSymbol::withCString(name);if (key) {setErrorCondition(const_cast<OSSymbol *>(key));key->release();}
    }
public:
    void stale() {
        boolean("BatteryDataValid",false);boolean("FullyCharged",false);error("BatteryReadFailed");
        setIsCharging(false);setTimeRemaining(-1);updateStatus();
    }
    void publish(const NexusBattery::Sample &s) {
        setBatteryInstalled(s.present);setExternalConnected(s.external);setExternalChargeCapable(s.capable);
        setIsCharging(s.charging);setAtWarnLevel(s.warn);setAtCriticalLevel(s.critical);
        setCurrentCapacity(s.remaining);setMaxCapacity(s.capacity);setVoltage(s.voltage);
        setAmperage(s.amperage);setCycleCount(s.cycles);setTimeRemaining(s.time);
        number("Temperature",s.centiC);number("StateOfCharge",s.soc);
        boolean("FullyCharged",s.full);boolean("BatteryDataValid",true);
        boolean("CapacityEstimated",false);error("");updateStatus();
    }
};
OSDefineMetaClassAndStructors(Nexus7Battery,IOPMPowerSource)

class Tegra30Battery : public IOService {
    OSDeclareDefaultStructors(Tegra30Battery)
    IOMemoryMap *maps[4];volatile uint32_t *banks[4];
    IOWorkLoop *loop;IOCommandGate *gate;IOTimerEventSource *timer;Nexus7Battery *battery;
    bool running,attached,started,pmReady,prepared;
#if defined(TEGRA30_GPIO)
    Tegra30GPIO *gpioController;bool gpioClaimed;
#endif
    void poll() {
        if (!running) return;
        NexusBattery::Sample s;
#if defined(TEGRA30_I2C5)
        if (!NexusI2C5::acquire()) {battery->stale();timer->setTimeoutMS(5000);return;}
#endif
        if ((!prepared && !(prepared=NexusBattery::prepare(*this))) || !NexusBattery::sample(*this,s)) battery->stale();
        else battery->publish(s);
#if defined(TEGRA30_I2C5)
        NexusI2C5::release();
#endif
        if (running) timer->setTimeoutMS(5000);
    }
    static void tick(OSObject *o,IOTimerEventSource *) {static_cast<Tegra30Battery *>(o)->poll();}
    static IOReturn power(OSObject *o,void *on,void *,void *,void *) {
        Tegra30Battery *self=static_cast<Tegra30Battery *>(o);
        self->running=on!=0;self->timer->cancelTimeout();self->prepared=false;
        self->battery->stale();if (self->running) self->timer->setTimeoutMS(1);
        return kIOReturnSuccess;
    }
    static IOReturn halt(OSObject *o,void *,void *,void *,void *) {
        Tegra30Battery *self=static_cast<Tegra30Battery *>(o);self->running=false;
        if (self->timer) self->timer->cancelTimeout();return kIOReturnSuccess;
    }
    void cleanup() {
        if (gate && gate->getWorkLoop()) gate->runAction(halt);running=false;
        if (pmReady) {PMstop();pmReady=false;}
        if (timer) {timer->cancelTimeout();if (timer->getWorkLoop()) loop->removeEventSource(timer);timer->release();timer=0;}
        if (gate) {if (gate->getWorkLoop()) loop->removeEventSource(gate);gate->release();gate=0;}
        if (battery) {
            if (started) {battery->terminate();battery->stop(this);started=false;}
            if (attached) {battery->detach(this);attached=false;}battery->release();battery=0;
        }
        if (loop) {loop->release();loop=0;}
#if defined(TEGRA30_GPIO)
        if (gpioController) {
            if (gpioClaimed) gpioController->releasePins(NexusI2C5::gpioOwner(),batteryBusGPIOPins,2);
            gpioController->release();gpioController=0;gpioClaimed=false;
        }
#endif
        for (unsigned i=0;i<4;++i) {if (maps[i]) maps[i]->release();maps[i]=0;banks[i]=0;}
    }
public:
    virtual bool init(OSDictionary *d=0) {
        if (!IOService::init(d)) return false;
        bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));loop=0;gate=0;timer=0;battery=0;
#if defined(TEGRA30_GPIO)
        gpioController=0;gpioClaimed=false;
#endif
        running=attached=started=pmReady=prepared=false;return true;
    }
    virtual IOWorkLoop *getWorkLoop() const {return loop;}
    virtual bool start(IOService *provider) {
        if (!IOService::start(provider)) return false;
        const char profile[]="asus,grouper-bq27541-smb347";
        const uint32_t ranges[]={0x7000d000,0x100,0x60006000,0x1000,0x6000d000,0x1000,0x70003000,0x400};
        OSData *p=OSDynamicCast(OSData,provider->getProperty("BatteryProfile"));
        OSData *reg=OSDynamicCast(OSData,provider->getProperty("reg"));
        if (!p || p->getLength()!=sizeof(profile) || memcmp(p->getBytesNoCopy(),profile,sizeof(profile)) ||
            !reg || reg->getLength()!=sizeof(ranges) || memcmp(reg->getBytesNoCopy(),ranges,sizeof(ranges))) return false;
#if defined(TEGRA30_GPIO)
        gpioController=Tegra30GPIO::copyController();
        if (!gpioController) {cleanup();return false;}
        gpioClaimed=gpioController->claim(NexusI2C5::gpioOwner(),batteryBusGPIOPins,2);
        if (!gpioClaimed) {cleanup();return false;}
#endif
        for (unsigned i=0;i<4;++i) {
#if defined(TEGRA30_GPIO)
            if (i==NexusBattery::GPIO) continue;
#endif
            maps[i]=provider->mapDeviceMemoryWithIndex(i,kIOMapInhibitCache);
            if (!maps[i] || !maps[i]->getAddress() || maps[i]->getLength()<ranges[2*i+1]) {cleanup();return false;}
            banks[i]=(volatile uint32_t *)maps[i]->getAddress();
        }
        loop=IOWorkLoop::workLoop();gate=IOCommandGate::commandGate(this);timer=IOTimerEventSource::timerEventSource(this,tick);
        if (!loop || !gate || !timer || loop->addEventSource(gate)!=kIOReturnSuccess ||
            loop->addEventSource(timer)!=kIOReturnSuccess) {cleanup();return false;}
        battery=new Nexus7Battery;
        if (!battery || !battery->init()) {cleanup();return false;}
        attached=battery->attach(this);if (!attached) {cleanup();return false;}
        started=battery->start(this);if (!started) {cleanup();return false;}
        battery->setProperty("Built-In",true);battery->setProperty("Transport","I2C");
        battery->setProperty("Model","Nexus 7 BQ27541");battery->stale();battery->registerService();
        static IOPMPowerState states[2]={{1,0,0,0,0,0,0,0,0,0,0,0},{1,kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
        PMinit();pmReady=true;
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {cleanup();return false;}
        provider->joinPMtree(this);
        running=true;timer->setTimeoutMS(1);registerService();return true;
    }
    virtual IOReturn setPowerState(unsigned long state,IOService *) {
        if (gate && timer && battery) gate->runAction(power,state?(void *)1:0);
        return IOPMAckImplied;
    }
    virtual void stop(IOService *provider) {cleanup();IOService::stop(provider);}
    virtual void free() {cleanup();IOService::free();}
    uint32_t read(unsigned bank,unsigned offset) {
#if defined(TEGRA30_GPIO)
        if (bank==NexusBattery::GPIO) return gpioController->readRegister(offset);
#endif
        uint32_t value=banks[bank][offset/4];NexusI2C5::mmioBarrier();return value;
    }
    void write(unsigned bank,unsigned offset,uint32_t value) {
#if defined(TEGRA30_GPIO)
        if (bank==NexusBattery::GPIO) {
            if (!gpioController->writeMasked(NexusI2C5::gpioOwner(),offset,value)) IOLog("[battery] rejected GPIO write %x\n",offset);
            return;
        }
#endif
        NexusI2C5::mmioBarrier();banks[bank][offset/4]=value;NexusI2C5::mmioBarrier();
    }
    void delayUS(unsigned value) {IODelay(value);}
    bool readRegister(unsigned slave,uint8_t reg,uint8_t *bytes,unsigned count) {return NexusBattery::readRegister(*this,slave,reg,bytes,count);}
};
OSDefineMetaClassAndStructors(Tegra30Battery,IOService)
