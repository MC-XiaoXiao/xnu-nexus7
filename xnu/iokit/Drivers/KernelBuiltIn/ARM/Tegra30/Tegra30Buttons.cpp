/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper GPIO keys -> Apple IOHID keyboard events (iOS6 AppleM68Buttons ABI).
 * Polling supports keys while the CPU runs; PMC deep-sleep wake is not armed.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSNumber.h>
#include <kern/clock.h>
#include "../AppleHIDTouch/IOHIDEventService.h"
#include "Tegra30GPIO.h"
#include "Nexus7Buttons.h"

class Tegra30Buttons : public IOHIDEventService {
    OSDeclareDefaultStructors(Tegra30Buttons)
    Tegra30GPIO *gpio;
    IORegistryEntry *board;
    IOMemoryMap *padMap;
    volatile uint32_t *pads;
    uint32_t savedPads[NexusButtons::Count];
    IOTimerEventSource *timer;
    IOCommandGate *gate;
    NexusButtons::State state;
    bool claimed,prepared,running,pmReady,started;
    void cleanup();
    void poll();
    static void tick(OSObject *o,IOTimerEventSource *) {static_cast<Tegra30Buttons *>(o)->poll();}
    static IOReturn power(OSObject *,void *,void *,void *,void *);
    static IOReturn query(OSObject *,void *,void *,void *,void *);
public:
    virtual bool init(OSDictionary *dictionary=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    virtual IOReturn setPowerState(unsigned long,IOService *);
    virtual IOHIDEvent *copyEvent(IOHIDEventType,IOHIDEvent *,IOOptionBits);
    bool report(unsigned index,bool down);
};
OSDefineMetaClassAndStructors(Tegra30Buttons,IOHIDEventService)
bool Tegra30Buttons::init(OSDictionary *dictionary) {
    gpio=0;board=0;padMap=0;pads=0;timer=0;gate=0;
    claimed=prepared=running=pmReady=started=false;
    return IOHIDEventService::init(dictionary);
}
bool Tegra30Buttons::start(IOService *provider) {
    IOLog("[buttons] matching board GPIO keys\n");
    if (!IOHIDEventService::start(provider)) {IOLog("[buttons] HID service start failed\n");return false;}
    IOLog("[buttons] HID service ready\n");
    const char profile[]="asus,grouper-buttons";
    const uint32_t ranges[]={0x70003000,0x400};
    board=IORegistryEntry::fromPath("/arm-io/buttons",gIODTPlane);
    if (!board) {IOLog("[buttons] board node missing\n");return false;}
    OSData *p=OSDynamicCast(OSData,board->getProperty("ButtonProfile"));
    OSData *r=OSDynamicCast(OSData,board->getProperty("reg"));
    if (!p || p->getLength()!=sizeof(profile) || memcmp(p->getBytesNoCopy(),profile,sizeof(profile)) ||
        !r || r->getLength()!=sizeof(ranges) || memcmp(r->getBytesNoCopy(),ranges,sizeof(ranges))) {
        IOLog("[buttons] board identity or pinmux range rejected\n");cleanup();return false;
    }
    // Match the GPIO provider directly; start must never synchronously wait
    // for another service's matching completion under IOKit's matching gate.
    gpio=OSDynamicCast(Tegra30GPIO,provider);if (gpio) gpio->retain();
    if (!gpio) {IOLog("[buttons] GPIO provider unavailable\n");cleanup();return false;}
    claimed=gpio->claim(this,NexusButtons::Pins,NexusButtons::Count);
    IOLog("[buttons] GPIO claim completed\n");
    if (!claimed) {IOLog("[buttons] GPIO pin lease rejected\n");cleanup();return false;}
    IOMemoryDescriptor *memory=IOMemoryDescriptor::withPhysicalAddress(ranges[0],ranges[1],kIODirectionInOut);
    padMap=memory?memory->map(kIOMapInhibitCache):0;if (memory) memory->release();
    if (!padMap || !padMap->getAddress() || padMap->getLength()<0x400) {IOLog("[buttons] pinmux map failed\n");cleanup();return false;}
    pads=(volatile uint32_t *)padMap->getAddress();
    // Check all pad locks before changing any pad. A locked input is usable.
    for(unsigned i=0;i<NexusButtons::Count;++i) {
        uint32_t v=pads[NexusButtons::Pads[i]/4];savedPads[i]=v;
        IOLog("[buttons] gpio=%u pad=%x value=%08x\n",NexusButtons::Pins[i],NexusButtons::Pads[i],v);
        if ((v&0x80) && NexusButtons::inputPad(v)!=v) {IOLog("[buttons] locked pad is not a key input\n");cleanup();return false;}
    }
    if (!NexusButtons::prepare(*gpio,this)) {IOLog("[buttons] GPIO input setup rejected\n");cleanup();return false;}
    prepared=true;
    for(unsigned i=0;i<NexusButtons::Count;++i) pads[NexusButtons::Pads[i]/4]=NexusButtons::inputPad(savedPads[i]);
    __sync_synchronize();
    setProperty("PrimaryUsagePage",12,32);setProperty("PrimaryUsage",1,32);
    setProperty("Built-In",true);setProperty("Transport","GPIO");
    setProperty("Product","Nexus 7 Lock and Volume Buttons");setProperty("Manufacturer","ASUS");
    setProperty("ReportInterval",5000,32);setProperty("QueueSize",4096,32);
    OSDictionary *pair=OSDictionary::withCapacity(2);OSArray *pairs=OSArray::withCapacity(1);
    OSNumber *page=OSNumber::withNumber(12,32),*usage=OSNumber::withNumber(1,32);
    bool properties=pair && pairs && page && usage;
    if (properties) properties=pair->setObject("DeviceUsagePage",page) && pair->setObject("DeviceUsage",usage) &&
        pairs->setObject(pair) && setProperty("DeviceUsagePairs",pairs);
    if (page) page->release();if (usage) usage->release();if (pair) pair->release();if (pairs) pairs->release();
    if (!properties) {IOLog("[buttons] HID properties allocation failed\n");cleanup();return false;}
    gate=IOCommandGate::commandGate(this);timer=IOTimerEventSource::timerEventSource(this,tick);
    if (!gate || !timer || getWorkLoop()->addEventSource(gate)!=kIOReturnSuccess ||
        getWorkLoop()->addEventSource(timer)!=kIOReturnSuccess) {IOLog("[buttons] workloop source setup failed\n");cleanup();return false;}
    static IOPMPowerState states[2]={{1,0,0,0,0,0,0,0,0,0,0,0},
        {1,kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}};
    PMinit();pmReady=true;
    if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) {IOLog("[buttons] power driver registration failed\n");cleanup();return false;}
    started=running=true;provider->joinPMtree(this);
    timer->setTimeoutMS(NexusButtons::PollMS);registerService();
    IOLog("[buttons] PV0/PQ2/PQ3 online, Apple IOHID iOS6 consumer events\n");return true;
}
bool Tegra30Buttons::report(unsigned index,bool down) {
    if (index>=NexusButtons::Count) return false;
    AbsoluteTime time;clock_get_uptime(&time);
    IOHIDEvent *event=IOHIDEvent::keyboardEvent(time,NexusButtons::ConsumerPage,NexusButtons::Usages[index],down);
    if (!event) return false;
    dispatchEvent(event);event->release();return true;
}
void Tegra30Buttons::poll() {
    if (!running) return;
    unsigned levels=0;AbsoluteTime time;uint64_t ns;clock_get_uptime(&time);absolutetime_to_nanoseconds(time,&ns);
    if (gpio->readInputs(this,NexusButtons::Pins,NexusButtons::Count,levels)) state.sample(*this,(~levels)&7,ns);
    else state.release(*this); // An unavailable provider must not fabricate presses.
    if (running) timer->setTimeoutMS(NexusButtons::PollMS);
}
IOReturn Tegra30Buttons::power(OSObject *o,void *on,void *,void *,void *) {
    Tegra30Buttons *self=static_cast<Tegra30Buttons *>(o);
    self->running=false;self->timer->cancelTimeout();self->state.release(*self);
    if (on && self->started) {self->running=true;self->timer->setTimeoutMS(NexusButtons::PollMS);}
    return kIOReturnSuccess;
}
IOReturn Tegra30Buttons::setPowerState(unsigned long on,IOService *) {
    if (gate && gate->getWorkLoop()) gate->runAction(power,on?(void *)1:0);
    return IOPMAckImplied;
}
IOReturn Tegra30Buttons::query(OSObject *o,void *match,void *output,void *,void *) {
    Tegra30Buttons *self=static_cast<Tegra30Buttons *>(o);
    if (!self->started) return kIOReturnNotReady;
    IOHIDEvent *filter=static_cast<IOHIDEvent *>(match);
    unsigned usage=filter?filter->getIntegerValue(kIOHIDEventFieldKeyboardUsage):0x30;
    if (filter && (filter->getType()!=kIOHIDEventTypeKeyboard ||
        filter->getIntegerValue(kIOHIDEventFieldKeyboardUsagePage)!=12)) return kIOReturnBadArgument;
    for(unsigned i=0;i<NexusButtons::Count;++i) if (usage==NexusButtons::Usages[i]) {
        AbsoluteTime time;clock_get_uptime(&time);
        IOHIDEvent *event=IOHIDEvent::keyboardEvent(time,12,usage,self->state.down(i));
        if (event) event->setDeviceID(self->getRegistryEntryID());
        *static_cast<IOHIDEvent **>(output)=event;break;
    }
    return kIOReturnSuccess;
}
IOHIDEvent *Tegra30Buttons::copyEvent(IOHIDEventType type,IOHIDEvent *matching,IOOptionBits) {
    IOHIDEvent *event=0;
    if (type==kIOHIDEventTypeKeyboard && gate && gate->getWorkLoop()) gate->runAction(query,matching,&event);
    return event;
}
void Tegra30Buttons::cleanup() {
    if (gate && gate->getWorkLoop()) gate->runAction(power,0);
    started=running=false;
    if (pmReady) {PMstop();pmReady=false;}
    if (timer) {timer->cancelTimeout();if (timer->getWorkLoop()) getWorkLoop()->removeEventSource(timer);timer->release();timer=0;}
    if (gate) {if (gate->getWorkLoop()) getWorkLoop()->removeEventSource(gate);gate->release();gate=0;}
    if (prepared) {
        for(unsigned i=0;i<NexusButtons::Count;++i) pads[NexusButtons::Pads[i]/4]=savedPads[i];
        __sync_synchronize();prepared=false;
    }
    if (claimed) {gpio->releasePins(this,NexusButtons::Pins,NexusButtons::Count);claimed=false;}
    if (padMap) {padMap->release();padMap=0;pads=0;}
    if (gpio) {gpio->release();gpio=0;}
    if (board) {board->release();board=0;}
}
void Tegra30Buttons::stop(IOService *provider) {cleanup();IOHIDEventService::stop(provider);}
void Tegra30Buttons::free() {cleanup();IOHIDEventService::free();}
