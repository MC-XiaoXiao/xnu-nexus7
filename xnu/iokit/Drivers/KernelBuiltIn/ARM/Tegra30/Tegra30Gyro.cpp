/* SPDX-License-Identifier: BSD-2-Clause
 * MPU6050 -> Apple IOHIDFamily Gyro events, iOS 6 CoreMotion contract.
 * Polled data-ready status; this driver neither uploads DMP firmware nor
 * advertises synthetic attitude, compass, calibration or wake capabilities.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/clock.h>
#include "../AppleHIDTouch/IOHIDEventService.h"
#include "Tegra30GPIO.h"
#include "Tegra30GyroHardware.h"

class Tegra30Gyro : public IOHIDEventService {
    OSDeclareDefaultStructors(Tegra30Gyro)
    Tegra30GPIO *gpio;
    IORegistryEntry *board;
    IOMemoryMap *maps[3];volatile uint32_t *banks[3];
    IOTimerEventSource *timer;IOCommandGate *gate;
    NexusGyro::SavedBus saved;
    IOHIDEvent *latest;
    unsigned period,range,failures;
    uint64_t latestNS,temperatureNS,nextNS;
    bool claimed,started,powered,ready,pmReady,sensorTouched;
    void cleanup();void poll();void invalidate();void schedule();
    bool properties();
    static void tick(OSObject *o,IOTimerEventSource *) {static_cast<Tegra30Gyro *>(o)->poll();}
    static IOReturn power(OSObject *,void *,void *,void *,void *);
    static IOReturn shutdown(OSObject *,void *,void *,void *,void *);
    static IOReturn settings(OSObject *,void *,void *,void *,void *);
    static IOReturn query(OSObject *,void *,void *,void *,void *);
public:
    virtual bool init(OSDictionary *dictionary=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    virtual IOReturn setProperties(OSObject *);
    virtual IOReturn setPowerState(unsigned long,IOService *);
    virtual IOHIDEvent *copyEvent(IOHIDEventType,IOHIDEvent *,IOOptionBits);
    uint32_t read(unsigned bank,unsigned offset) {uint32_t v=banks[bank][offset/4];NexusGyro::mmioBarrier();return v;}
    void write(unsigned bank,unsigned offset,uint32_t v) {banks[bank][offset/4]=v;NexusGyro::mmioBarrier();}
    void delayUS(unsigned us) {if (us>=1000) IOSleep((us+999)/1000);else IODelay(us);}
    bool selectSFIO() {
        if (!gpio) return false;
        for (unsigned i=0;i<2;++i) {
            unsigned pin=NexusGyro::Pins[i],bit=NexusGPIO::bit(pin);
            if (!gpio->writeMasked(this,NexusGPIO::port(pin)+0x80,bit<<8)) return false;
        }
        // Reserve the physical interrupt wire as a high-impedance input even
        // though data-ready is polled; never inherit a bootloader output mode.
        unsigned irq=NexusGyro::Pins[2],bit=NexusGPIO::bit(irq),port=NexusGPIO::port(irq);
        return gpio->writeMasked(this,port+0x90,bit<<8) &&
            gpio->writeMasked(this,port+0x80,(bit<<8)|bit);
    }
};
OSDefineMetaClassAndStructors(Tegra30Gyro,IOHIDEventService)
bool Tegra30Gyro::init(OSDictionary *dictionary) {
    gpio=0;board=0;timer=0;gate=0;latest=0;bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));
    period=0;range=2000;failures=0;latestNS=temperatureNS=nextNS=0;
    claimed=started=powered=ready=pmReady=sensorTouched=false;
    return IOHIDEventService::init(dictionary);
}
bool Tegra30Gyro::properties() {
    setProperty("PrimaryUsagePage",NexusGyro::UsagePage,32);setProperty("PrimaryUsage",NexusGyro::Usage,32);
    setProperty("Built-In",true);setProperty("Transport","I2C");
    setProperty("Product","Nexus 7 MPU6050 Gyroscope");setProperty("Manufacturer","InvenSense");
    setProperty("ReportInterval",period,32);setProperty("QueueSize",4096,32);
    setProperty("GyroMeasurementRange",range,32);setProperty("GyroExtLevelTriggerSync",uint64_t(0),32);
    setProperty("GyroHardwareReady",ready);setProperty("GyroFactoryCalibrated",false);
    OSDictionary *pair=OSDictionary::withCapacity(2);OSArray *pairs=OSArray::withCapacity(1);
    OSNumber *page=OSNumber::withNumber(NexusGyro::UsagePage,32),*usage=OSNumber::withNumber(NexusGyro::Usage,32);
    bool ok=pair && pairs && page && usage;
    if (ok) ok=pair->setObject("DeviceUsagePage",page) && pair->setObject("DeviceUsage",usage) &&
        pairs->setObject(pair) && setProperty("DeviceUsagePairs",pairs);
    if (page) page->release();if (usage) usage->release();if (pair) pair->release();if (pairs) pairs->release();
    return ok;
}
bool Tegra30Gyro::start(IOService *provider) {
    if (!IOHIDEventService::start(provider)) return false;
    const char profile[]="asus,grouper-mpu6050";
    const uint32_t ranges[]={0x7000c500,0x100,0x60006000,0x1000,0x70003000,0x400};
    board=IORegistryEntry::fromPath("/arm-io/gyro",gIODTPlane);
    OSData *p=board?OSDynamicCast(OSData,board->getProperty("GyroProfile")):0;
    OSData *r=board?OSDynamicCast(OSData,board->getProperty("reg")):0;
    if (!p || p->getLength()!=sizeof(profile) || memcmp(p->getBytesNoCopy(),profile,sizeof(profile)) ||
        !r || r->getLength()!=sizeof(ranges) || memcmp(r->getBytesNoCopy(),ranges,sizeof(ranges))) {cleanup();return false;}
    gpio=OSDynamicCast(Tegra30GPIO,provider);if (gpio) gpio->retain();
    if (!gpio || !(claimed=gpio->claim(this,NexusGyro::Pins,NexusGyro::PinCount))) {cleanup();return false;}
    for (unsigned i=0;i<3;++i) {
        IOMemoryDescriptor *mem=IOMemoryDescriptor::withPhysicalAddress(ranges[i*2],ranges[i*2+1],kIODirectionInOut);
        maps[i]=mem?mem->map(kIOMapInhibitCache):0;if (mem) mem->release();
        if (!maps[i] || !maps[i]->getAddress() || maps[i]->getLength()<ranges[i*2+1]) {cleanup();return false;}
        banks[i]=(volatile uint32_t *)maps[i]->getAddress();
    }
    if (!NexusGyro::prepareBus(*this,saved)) {cleanup();return false;}
    uint8_t who=0;
    if (!NexusGyro::readRegister(*this,0x75,&who,1) || who!=0x68) {cleanup();return false;}
    sensorTouched=true;
    if (!NexusGyro::initialize(*this,period,range)) {cleanup();return false;}
    ready=true;
    if (!properties()) {cleanup();return false;}
    gate=IOCommandGate::commandGate(this);timer=IOTimerEventSource::timerEventSource(this,tick);
    if (!gate || !timer || getWorkLoop()->addEventSource(gate)!=kIOReturnSuccess ||
        getWorkLoop()->addEventSource(timer)!=kIOReturnSuccess) {cleanup();return false;}
    static IOPMPowerState states[2]={{1,0,0,0,0,0,0,0,0,0,0,0},
        {1,kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
    PMinit();pmReady=true;
    if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {cleanup();return false;}
    started=powered=true;provider->joinPMtree(this);registerService();
    IOLog("[gyro] MPU6050 on I2C3, Apple HID ff00/9, awaiting ReportInterval\n");return true;
}
void Tegra30Gyro::invalidate() {
    if (latest) {latest->release();latest=0;}latestNS=temperatureNS=nextNS=0;
    removeProperty("AppleVoltageDictionary");
}
void Tegra30Gyro::schedule() {
    if (!started || !powered || !period) return;
    if (!ready) {nextNS=0;timer->setTimeoutMS(250);return;}
    AbsoluteTime time;uint64_t ns;clock_get_uptime(&time);absolutetime_to_nanoseconds(time,&ns);
    uint64_t step=uint64_t(period)*1000;
    if (!nextNS) nextNS=ns+step;
    else if (nextNS<=ns) nextNS+=((ns-nextNS)/step+1)*step;
    nanoseconds_to_absolutetime(nextNS,&time);timer->wakeAtTime(time);
}
void Tegra30Gyro::poll() {
    if (!started || !powered || !period) return;
    unsigned levels=0;
    if (!gpio->readInputs(this,NexusGyro::Pins,NexusGyro::PinCount,levels)) {invalidate();ready=false;setProperty("GyroHardwareReady",false);return;}
    if (!ready) {
        ready=NexusGyro::prepareBus(*this,saved) && NexusGyro::initialize(*this,period,range);
        setProperty("GyroHardwareReady",ready);failures=0;
        schedule();return;
    }
    NexusGyro::Sample sample;NexusGyro::ReadResult result=NexusGyro::sample(*this,range,sample);
    if (result==NexusGyro::ReadError) {
        invalidate();if (++failures>=3) {ready=false;setProperty("GyroHardwareReady",false);}
    } else if (result==NexusGyro::NoData) failures=0;
    else if (result==NexusGyro::NewData) {
        failures=0;AbsoluteTime time;uint64_t ns;clock_get_uptime(&time);absolutetime_to_nanoseconds(time,&ns);
        if (!latest || ns>latestNS) {
            IOHIDEvent *event=IOHIDEvent::gyroEvent(time,sample.x,sample.y,sample.z,kIOHIDGyroTypeNormal,0);
            if (event) {
                if (latest) latest->release();latest=event;latestNS=ns;dispatchEvent(event);
            }
        }
        if (!temperatureNS || ns-temperatureNS>=1000000000ULL) {
            OSDictionary *values=OSDictionary::withCapacity(1);
            OSNumber *value=OSNumber::withNumber(uint32_t(sample.temperature),32);
            if (values && value && values->setObject("GYRO_TEMP",value) && setProperty("AppleVoltageDictionary",values)) temperatureNS=ns;
            if (values) values->release();if (value) value->release();
        }
    }
    schedule();
}
// CoreMotion 10B329 sends GyroProperties (range and zero offsets), then the
// ReportInterval in microseconds. Zero means disabled. Validate before writes.
IOReturn Tegra30Gyro::settings(OSObject *o,void *object,void *,void *,void *) {
    Tegra30Gyro *s=static_cast<Tegra30Gyro *>(o);if (!s->started) return kIOReturnNotReady;
    OSDictionary *d=OSDynamicCast(OSDictionary,static_cast<OSObject *>(object));if (!d) return kIOReturnBadArgument;
    unsigned us=s->period,range=s->range;bool recognized=false;
    OSObject *v=d->getObject("ReportInterval");
    if (v) {OSNumber *n=OSDynamicCast(OSNumber,v);if (!n || n->unsigned64BitValue()>0x7fffffffULL) return kIOReturnBadArgument;us=NexusGyro::interval(n->unsigned32BitValue());recognized=true;}
    v=d->getObject("GyroProperties");
    if (v) {
        OSDictionary *p=OSDynamicCast(OSDictionary,v);if (!p) return kIOReturnBadArgument;
        const char *keys[]={"GyroMeasurementRange","GyroXAxisOffset","GyroYAxisOffset","GyroZAxisOffset","GyroFactoryMode"};
        for (unsigned i=0;i<5;++i) if ((v=p->getObject(keys[i]))) {
            OSNumber *n=OSDynamicCast(OSNumber,v);if (!n || n->unsigned64BitValue()>0x7fffffffULL) return kIOReturnBadArgument;
            unsigned val=n->unsigned32BitValue();
            if (!i) {if (NexusGyro::rangeBits(val)<0) return kIOReturnUnsupported;range=val;}
            else if (val) return kIOReturnUnsupported;
        }
        recognized=true;
    }
    v=d->getObject("GyroExtLevelTriggerSync");
    if (v) {OSNumber *n=OSDynamicCast(OSNumber,v);if (!n || n->unsigned64BitValue()!=0) return kIOReturnUnsupported;recognized=true;}
    if (!recognized) return kIOReturnUnsupported;
    if (us==s->period && range==s->range) return kIOReturnSuccess;
    s->timer->cancelTimeout();s->invalidate();
    bool ok=true;
    if (s->powered) ok=s->ready?NexusGyro::configure(*s,us,range):
        (NexusGyro::prepareBus(*s,s->saved) && NexusGyro::initialize(*s,us,range));
    if (!ok) {
        // Even if the chip cannot ACK its sleep command, a stop request must
        // stop software delivery and must never recover into the old stream.
        if (!us) {s->period=0;s->setProperty("ReportInterval",uint64_t(0),32);}
        s->ready=false;s->setProperty("GyroHardwareReady",false);s->schedule();return kIOReturnIOError;
    }
    if (s->powered) {s->ready=true;s->setProperty("GyroHardwareReady",true);}
    s->period=us;s->range=range;s->failures=0;
    s->setProperty("ReportInterval",us,32);s->setProperty("GyroMeasurementRange",range,32);
    s->schedule();return kIOReturnSuccess;
}
IOReturn Tegra30Gyro::setProperties(OSObject *p) {
    if (!gate || !gate->getWorkLoop()) return kIOReturnNotReady;
    return gate->runAction(settings,p);
}
IOReturn Tegra30Gyro::power(OSObject *o,void *on,void *,void *,void *) {
    Tegra30Gyro *s=static_cast<Tegra30Gyro *>(o);s->powered=false;
    if (s->timer) s->timer->cancelTimeout();s->invalidate();
    if (s->sensorTouched) NexusGyro::sleep(*s);
    s->ready=false;s->setProperty("GyroHardwareReady",false);
    if (on && s->started) {s->powered=true;s->schedule();}
    return kIOReturnSuccess;
}
IOReturn Tegra30Gyro::setPowerState(unsigned long on,IOService *) {
    if (gate && gate->getWorkLoop()) gate->runAction(power,on?(void *)1:0);
    return IOPMAckImplied;
}
IOReturn Tegra30Gyro::shutdown(OSObject *o,void *,void *,void *,void *) {
    static_cast<Tegra30Gyro *>(o)->started=false;
    return power(o,0,0,0,0);
}
IOReturn Tegra30Gyro::query(OSObject *o,void *output,void *,void *,void *) {
    Tegra30Gyro *s=static_cast<Tegra30Gyro *>(o);AbsoluteTime t;uint64_t ns;clock_get_uptime(&t);absolutetime_to_nanoseconds(t,&ns);
    uint64_t age=uint64_t(s->period)*3000;if (age<100000000) age=100000000;
    if (s->started && s->powered && s->ready && s->period && s->latest && ns>=s->latestNS && ns-s->latestNS<=age) {
        s->latest->retain();*static_cast<IOHIDEvent **>(output)=s->latest;
    }
    return kIOReturnSuccess;
}
IOHIDEvent *Tegra30Gyro::copyEvent(IOHIDEventType type,IOHIDEvent *matching,IOOptionBits) {
    IOHIDEvent *event=0;
    if (type==kIOHIDEventTypeGyro && !matching && gate && gate->getWorkLoop()) gate->runAction(query,&event);
    return event;
}
void Tegra30Gyro::cleanup() {
    if (gate && gate->getWorkLoop()) gate->runAction(shutdown);
    else if (sensorTouched) NexusGyro::sleep(*this);
    sensorTouched=started=powered=ready=false;invalidate();
    if (pmReady) {PMstop();pmReady=false;}
    if (timer) {timer->cancelTimeout();if (timer->getWorkLoop()) getWorkLoop()->removeEventSource(timer);timer->release();timer=0;}
    if (gate) {if (gate->getWorkLoop()) getWorkLoop()->removeEventSource(gate);gate->release();gate=0;}
    NexusGyro::restoreBus(*this,saved);
    if (claimed) {gpio->releasePins(this,NexusGyro::Pins,NexusGyro::PinCount);claimed=false;}
    for (unsigned i=0;i<3;++i) {if (maps[i]) maps[i]->release();maps[i]=0;banks[i]=0;}
    if (gpio) {gpio->release();gpio=0;}if (board) {board->release();board=0;}
}
void Tegra30Gyro::stop(IOService *provider) {cleanup();IOHIDEventService::stop(provider);}
void Tegra30Gyro::free() {cleanup();IOHIDEventService::free();}
