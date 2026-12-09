/* SPDX-License-Identifier: BSD-2-Clause
 * Grouper ELAN touchscreen -> Apple IOHIDEventService, iOS 6 event ABI.
 * GPIO data-ready is polled on the IOKit workloop; no fabricated contacts.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSNumber.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include "../AppleHIDTouch/IOHIDEventService.h"
#include "Nexus7TouchEvents.h"
#include "Nexus7TouchService.h"
#include "Tegra30TouchHardware.h"

class Tegra30Touch : public IOHIDEventService {
    OSDeclareDefaultStructors(Tegra30Touch)
    IOMemoryMap *maps[4];
    volatile uint32_t *banks[4];
    IOTimerEventSource *timer;
    IOCommandGate *gate;
    NexusTouch::Frame previous;
    bool running,prepared,recoveryPending,published,gpioTransport,diagnosedFIFO;
    unsigned failures;
    uint64_t packets;
    unsigned rejected;
    uint64_t transferFailures,transportLosses,recoveries,forcedReleases,panelReleases;
    uint64_t maxReadTicks,lastRecoveryTicks;
    uint64_t waitNotices,lastWaitTicks;
#if TEGRA30_PROFILE
    uint64_t timingFirstPoll,timingLastPoll,timingLastPollEnd,timingReadTicks,timingReadCalls;
    uint64_t timingPollCalls,timingActiveEmpty,timingMaxActiveGap,timingGapThreshold;
    uint64_t timingActiveCalls,timingActiveTicks,timingMaxActiveDuration;
    struct PollGap {uint64_t began,ended,priorEnded;} timingGaps[32];
    unsigned timingGapCount;
#endif
    struct ProtocolFault {uint64_t ticks;NexusTouch::BufferFault detail;} protocolFaults[16];
    uint32_t protocolFaultCount;
    void publishDiagnostics();
    void poll();
    void cleanup();
    static void tick(OSObject *object,IOTimerEventSource *) { static_cast<Tegra30Touch *>(object)->poll(); }
    static IOReturn shutdown(OSObject *object,void *,void *,void *,void *);
public:
    bool report(const NexusTouch::Frame &frame);
    bool receiveTouch(uint8_t *bytes,unsigned size) {
        bool ok=gpioTransport?NexusTouch::receiveGPIO(*this,bytes,size):NexusTouch::transfer(*this,bytes,size,true);
        if(!ok)++transferFailures;
        return ok;
    }
    virtual bool init(OSDictionary *dictionary=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    uint32_t read(unsigned bank,unsigned offset) { __sync_synchronize();return banks[bank][offset/4]; }
    void write(unsigned bank,unsigned offset,uint32_t value) { banks[bank][offset/4]=value;__sync_synchronize(); }
    void delayUS(unsigned value) { if (value>=1000) IOSleep((value+999)/1000);else IODelay(value); }
};
OSDefineMetaClassAndStructors(Tegra30Touch,IOHIDEventService)
bool Tegra30Touch::init(OSDictionary *dictionary) {
    if (!IOHIDEventService::init(dictionary)) return false;
    bzero(maps,sizeof(maps));bzero(banks,sizeof(banks));bzero(&previous,sizeof(previous));
    timer=0;gate=0;running=prepared=recoveryPending=published=gpioTransport=diagnosedFIFO=false;failures=0;packets=rejected=0;
    bzero(protocolFaults,sizeof(protocolFaults));protocolFaultCount=0;
    waitNotices=lastWaitTicks=0;
    transferFailures=transportLosses=recoveries=forcedReleases=panelReleases=maxReadTicks=lastRecoveryTicks=0;
#if TEGRA30_PROFILE
    timingFirstPoll=timingLastPoll=timingLastPollEnd=timingReadTicks=timingReadCalls=0;
    timingPollCalls=timingActiveEmpty=timingMaxActiveGap=timingGapCount=0;
    timingActiveCalls=timingActiveTicks=timingMaxActiveDuration=0;
    bzero(timingGaps,sizeof(timingGaps));
    (clock_interval_to_absolutetime_interval)(25,kMillisecondScale,&timingGapThreshold);
#endif
    return true;
}
bool Tegra30Touch::start(IOService *provider) {
    if (!IOHIDEventService::start(provider)) {IOLog("Tegra30Touch: HID service start failed\n");return false;}
    // Validate the board identity and resource ranges before any MMIO writes.
    OSData *profile=OSDynamicCast(OSData,provider->getProperty("TouchPanelProfile"));
    const char name[]="asus,grouper-elan-ktf3k";
    if (!profile || profile->getLength()!=sizeof(name) || memcmp(profile->getBytesNoCopy(),name,sizeof(name))) {IOLog("Tegra30Touch: panel profile mismatch\n");return false;}
    const uint32_t ranges[8]={0x7000c400,0x100,0x60006000,0x1000,0x6000d000,0x1000,0x70003000,0x400};
    OSData *reg=OSDynamicCast(OSData,provider->getProperty("reg"));
    if (!reg || reg->getLength()!=sizeof(ranges) || memcmp(reg->getBytesNoCopy(),ranges,sizeof(ranges))) {IOLog("Tegra30Touch: resource ranges mismatch\n");return false;}
    for (unsigned i=0;i<4;++i) {
        maps[i]=provider->mapDeviceMemoryWithIndex(i);
        if (!maps[i] || !maps[i]->getVirtualAddress() || maps[i]->getLength()<ranges[i*2+1]) { cleanup();return false; }
        banks[i]=(volatile uint32_t *)maps[i]->getVirtualAddress();
    }
    if (!NexusTouch::prepare(*this)) {IOLog("Tegra30Touch: clock preparation failed pll=%x osc=%x\n",read(NexusTouch::CAR,0xa0),read(NexusTouch::CAR,0x50));cleanup();return false;}
    prepared=true;
    // The LCD and ELAN share PW1. LCD cold initialization can cycle that
    // supply concurrently with driver matching. Start the workloop now and
    // publish HID only after a real hello succeeds with the rail enabled.
    recoveryPending=true;
    if (!NexusTouch::publishDigitizerUsage(*this)) { cleanup();return false; }
    setProperty("Built-In",true);setProperty("DisplayIntegrated",true);
    setProperty("Transport","I2C");setProperty("Product","Nexus 7 ELAN KTF3K Touchscreen");
    setProperty("TouchI2CTransport","packet FIFO");
    setProperty("Manufacturer","ELAN");setProperty("VendorID",0x04f3,32);setProperty("ProductID",0x3624,32);
    setProperty("ReportInterval",8000,32);setProperty("QueueSize",4096,32);
    gate=IOCommandGate::commandGate(this);timer=IOTimerEventSource::timerEventSource(this,tick);
    if (!gate || !timer || getWorkLoop()->addEventSource(gate)!=kIOReturnSuccess ||
        getWorkLoop()->addEventSource(timer)!=kIOReturnSuccess) { cleanup();return false; }
    running=true;timer->setTimeoutMS(8);
    IOLog("Tegra30Touch: waiting for shared panel rail and ELAN hello\n");return true;
}
bool Tegra30Touch::report(const NexusTouch::Frame &frame) {
    if (!(previous.active|frame.active)) { previous=frame;return true; }
    AbsoluteTime time;clock_get_uptime(&time);
    IOHIDEvent *event=NexusTouch::event(previous,frame,time,getRegistryEntryID());
    if (!event) return false;
    if(previous.active && !frame.active)++panelReleases;
    dispatchEvent(event);event->release();previous=frame;++packets;return true;
}
void Tegra30Touch::publishDiagnostics() {
    setProperty("TouchPackets",packets,64);setProperty("TouchRejectedPackets",rejected,32);
    setProperty("TouchTransferFailures",transferFailures,64);setProperty("TouchTransportLosses",transportLosses,64);
    setProperty("TouchRecoveries",recoveries,64);setProperty("TouchForcedReleases",forcedReleases,64);
    setProperty("TouchReleaseEvents",panelReleases,64);setProperty("TouchMaxReadTicks",maxReadTicks,64);
    setProperty("TouchLastRecoveryTicks",lastRecoveryTicks,64);
    setProperty("TouchWaitNotices",waitNotices,64);setProperty("TouchLastWaitTicks",lastWaitTicks,64);
#if TEGRA30_PROFILE
    setProperty("TouchTimingFirstPoll",timingFirstPoll,64);setProperty("TouchTimingLastPoll",timingLastPoll,64);
    setProperty("TouchTimingPollCalls",timingPollCalls,64);setProperty("TouchTimingReadCalls",timingReadCalls,64);
    setProperty("TouchTimingReadTicks",timingReadTicks,64);setProperty("TouchTimingActiveEmptyPolls",timingActiveEmpty,64);
    setProperty("TouchTimingMaxActiveGap",timingMaxActiveGap,64);setProperty("TouchTimingGapCount",timingGapCount,32);
    setProperty("TouchTimingActiveCalls",timingActiveCalls,64);setProperty("TouchTimingActiveTicks",timingActiveTicks,64);
    setProperty("TouchTimingMaxActiveDuration",timingMaxActiveDuration,64);
    // Export only bounded callback gaps after work, never print from the poll.
    // These are scheduling observations, not chip scan timestamps.
    char text[1800];unsigned used=0,first=timingGapCount>32?timingGapCount-32:0;
    for(unsigned n=first;n<timingGapCount;++n) {
        const PollGap &gap=timingGaps[n&31U];
        const int written=snprintf(text+used,sizeof(text)-used,"%llx:%llx:%llx ",gap.began,gap.ended,gap.priorEnded);
        if(written<0 || (unsigned)written>=sizeof(text)-used)break;
        used+=(unsigned)written;
    }
    text[used]=0;setProperty("TouchTimingActiveGapsHex",text);
#endif
}
void Tegra30Touch::poll() {
    if (!running) return;
#if TEGRA30_PROFILE
    const uint64_t timingNow=mach_absolute_time();
    const bool timingHadContact=previous.active!=0;
    ++timingPollCalls;if(!timingFirstPoll)timingFirstPoll=timingNow;
    if(timingLastPoll && previous.active) {
        const uint64_t gap=timingNow-timingLastPoll;
        if(gap>timingMaxActiveGap)timingMaxActiveGap=gap;
        if(gap>timingGapThreshold) {
            PollGap &record=timingGaps[timingGapCount++&31U];record.began=timingLastPoll;record.ended=timingNow;
            record.priorEnded=timingLastPollEnd>=timingLastPoll?timingLastPollEnd:0;
        }
    }
    timingLastPoll=timingNow;
#endif
    if (!NexusTouch::supplyPowered(*this)) {
        if(previous.active)++forcedReleases;
        NexusTouch::Frame released={};report(released);recoveryPending=true;
        setProperty("TouchHardwareReady",false);timer->setTimeoutMS(250);return;
    }
    if (recoveryPending) {
        NexusTouch::resetBus(*this);
        NexusTouch::TransferObservation attempt={};
        if (!NexusTouch::handshake(*this,gpioTransport,&attempt)) {
            if(!gpioTransport && !diagnosedFIFO) {
                diagnosedFIFO=true;
                setProperty("TouchFIFOHelloStage",attempt.stage,32);
                setProperty("TouchFIFOHelloStatus",attempt.status,32);
                setProperty("TouchFIFOHelloBytes",attempt.received,32);
                setProperty("TouchFIFOHelloWord",attempt.firstWord,32);
                setProperty("TouchPLLPOutput34",read(NexusTouch::CAR,0xa8),32);
                IOLog("Tegra30Touch: FIFO hello failed stage=%u status=%x fifo=%x packet=%x bytes=%u word=%x pllout34=%x pads=%x,%x\n",
                    attempt.stage,attempt.status,attempt.fifo,attempt.packet,attempt.received,attempt.firstWord,
                    read(NexusTouch::CAR,0xa8),read(NexusTouch::Pinmux,148*4),read(NexusTouch::Pinmux,149*4));
            }
            if(gpioTransport || !NexusTouch::handshake(*this,true)) {timer->setTimeoutMS(250);return;}
            gpioTransport=true;
            setProperty("TouchI2CTransport","open-drain GPIO");
            setProperty("TouchGPIOHalfPeriodUS",NexusTouch::gpioHalfPeriodUS(),32);
        }
        recoveryPending=false;failures=0;++recoveries;lastRecoveryTicks=mach_absolute_time();publishDiagnostics();
        setProperty("TouchHardwareReady",true);
        if(!published) {
            published=true;registerService();
            IOLog("Tegra30Touch: ELAN ready, Apple IOHID digitizer, iOS6 ABI\n");
        }
    }
    if (NexusTouch::ready(*this)) {
        const uint64_t started=mach_absolute_time(),before=packets;
        const unsigned beforeRejected=rejected;
        NexusTouch::BufferFault fault;
        NexusTouch::BufferResult result=NexusTouch::consume(*this,*this,rejected,&fault);
        const uint64_t elapsed=mach_absolute_time()-started;
#if TEGRA30_PROFILE
        ++timingReadCalls;timingReadTicks+=elapsed;
#endif
        if(elapsed>maxReadTicks)maxReadTicks=elapsed;
        if(result==NexusTouch::BufferWait){++waitNotices;lastWaitTicks=started;}
        else if(result!=NexusTouch::BufferGood) {
            ProtocolFault &record=protocolFaults[protocolFaultCount++&15U];record.ticks=started;record.detail=fault;
            setProperty("TouchProtocolFaults",protocolFaults,sizeof(protocolFaults));
            setProperty("TouchProtocolFaultCount",protocolFaultCount,32);
            // CFShow abbreviates long OSData. Keep the latest raw packet in
            // a bounded string as well, so native logs retain every byte.
            static const char digits[]="0123456789abcdef";char hex[111];
            for(unsigned i=0;i<55;++i){hex[i*2]=digits[fault.bytes[i]>>4];hex[i*2+1]=digits[fault.bytes[i]&15];}
            hex[110]=0;setProperty("TouchProtocolLastPacketHex",hex);
            setProperty("TouchProtocolLastHeader",fault.header,32);
            setProperty("TouchProtocolLastStage",fault.stage,32);
            setProperty("TouchProtocolLastTicks",started,64);
        }
        if (result==NexusTouch::BufferLost) {
            ++transportLosses;if(previous.active)++forcedReleases;
            recoveryPending=true;NexusTouch::Frame released={};report(released);
        } else if (result==NexusTouch::BufferInvalid) ++failures;
        else failures=0;
        if(result!=NexusTouch::BufferGood || rejected!=beforeRejected ||
           ((before^packets)&~63ULL))publishDiagnostics();
    } else {
#if TEGRA30_PROFILE
        if(previous.active)++timingActiveEmpty;
#endif
        if(failures)++failures;
    }
    if (failures>=3) {
        if(previous.active)++forcedReleases;
        NexusTouch::Frame released={};if (report(released)) failures=0;
        publishDiagnostics();
    }
    if (running) timer->setTimeoutMS(8);
#if TEGRA30_PROFILE
    timingLastPollEnd=mach_absolute_time();
    if(timingHadContact) {
        const uint64_t duration=timingLastPollEnd-timingNow;
        ++timingActiveCalls;timingActiveTicks+=duration;
        if(duration>timingMaxActiveDuration)timingMaxActiveDuration=duration;
    }
#endif
}
IOReturn Tegra30Touch::shutdown(OSObject *object,void *,void *,void *,void *) {
    Tegra30Touch *self=static_cast<Tegra30Touch *>(object);
    self->running=false;if (self->timer) self->timer->cancelTimeout();
    NexusTouch::Frame empty={};self->report(empty);
    if (self->prepared) { NexusTouch::gpio(*self,NexusTouch::ResetPin,0x20,false);self->prepared=false; }
    return kIOReturnSuccess;
}
void Tegra30Touch::cleanup() {
    running=false;
    if (timer) {timer->cancelTimeout();if (timer->getWorkLoop()) getWorkLoop()->removeEventSource(timer);timer->release();timer=0;}
    if (gate) {if (gate->getWorkLoop()) getWorkLoop()->removeEventSource(gate);gate->release();gate=0;}
    if (prepared) { NexusTouch::gpio(*this,NexusTouch::ResetPin,0x20,false);prepared=false; }
    for (unsigned i=0;i<4;++i) {if (maps[i]) maps[i]->release();maps[i]=0;banks[i]=0;}
}
void Tegra30Touch::stop(IOService *provider) {
    if (gate) gate->runAction(shutdown);cleanup();IOHIDEventService::stop(provider);
}
void Tegra30Touch::free() { cleanup();IOHIDEventService::free(); }
