/* SPDX-License-Identifier: BSD-2-Clause */
#include "IOMobileFramebuffer.h"
#include "MobileFramebufferABI.h"
#include "NativeGraphicsIdentity.h"
#if TEGRA30_LCD_COPY_RELEASE && !TEGRA30_LCD_WAIT_CACHE
#error TEGRA30_LCD_COPY_RELEASE requires TEGRA30_LCD_WAIT_CACHE
#endif
#if TEGRA30_LCD_WAIT_CACHE
#include "MobileFramebufferWaitCache.h"
#endif
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSBase.h>
#include <kern/clock.h>
#if TEGRA30_PROFILE
#include <sys/sysctl.h>
#include <mach/mach_time.h>
namespace {
struct MFBCallTotals {SInt64 calls,actions,total,action;};
static MFBCallTotals mfbCalls[3] __attribute__((aligned(8)));
static volatile UInt32 mfbCallCountersRegistered;
static int mfbCallCounter SYSCTL_HANDLER_ARGS {
    SInt64 value=(OSAddAtomic64)(0,(volatile SInt64 *)arg1);
    return SYSCTL_OUT(req,&value,sizeof(value));
}
#define MFB_CALL_COUNTERS(name, index) \
    SYSCTL_PROC(_debug,OID_AUTO,tegra_mfb_##name##_calls,CTLTYPE_QUAD|CTLFLAG_RD|CTLFLAG_LOCKED,&mfbCalls[index].calls,0,mfbCallCounter,"Q","Display method calls"); \
    SYSCTL_PROC(_debug,OID_AUTO,tegra_mfb_##name##_actions,CTLTYPE_QUAD|CTLFLAG_RD|CTLFLAG_LOCKED,&mfbCalls[index].actions,0,mfbCallCounter,"Q","Gated display method actions"); \
    SYSCTL_PROC(_debug,OID_AUTO,tegra_mfb_##name##_total_ticks,CTLTYPE_QUAD|CTLFLAG_RD|CTLFLAG_LOCKED,&mfbCalls[index].total,0,mfbCallCounter,"Q","Display method elapsed Mach ticks, including gate admission"); \
    SYSCTL_PROC(_debug,OID_AUTO,tegra_mfb_##name##_action_ticks,CTLTYPE_QUAD|CTLFLAG_RD|CTLFLAG_LOCKED,&mfbCalls[index].action,0,mfbCallCounter,"Q","Display method elapsed Mach ticks after gate admission")
MFB_CALL_COUNTERS(begin,0);
MFB_CALL_COUNTERS(end,1);
MFB_CALL_COUNTERS(wait,2);
#undef MFB_CALL_COUNTERS
static void registerMFBCallCounters() {
    if(!OSCompareAndSwap(0,1,&mfbCallCountersRegistered))return;
#define MFB_REGISTER_COUNTERS(name) \
    sysctl_register_oid(&sysctl__debug_tegra_mfb_##name##_calls); \
    sysctl_register_oid(&sysctl__debug_tegra_mfb_##name##_actions); \
    sysctl_register_oid(&sysctl__debug_tegra_mfb_##name##_total_ticks); \
    sysctl_register_oid(&sysctl__debug_tegra_mfb_##name##_action_ticks)
    MFB_REGISTER_COUNTERS(begin);
    MFB_REGISTER_COUNTERS(end);
    MFB_REGISTER_COUNTERS(wait);
#undef MFB_REGISTER_COUNTERS
}
class MFBCallTime {
    MFBCallTotals *totals;uint64_t started;bool action;
public:
    MFBCallTime(uint32_t selector,bool gated):totals(selector>=4 && selector<=6?&mfbCalls[selector-4]:0),
        started(totals?mach_absolute_time():0),action(gated) {}
    ~MFBCallTime() {
        if(!totals)return;
        (OSAddAtomic64)(mach_absolute_time()-started,action?&totals->action:&totals->total);
        (OSAddAtomic64)(1,action?&totals->actions:&totals->calls);
    }
};
}
#endif
extern "C" {
#include <pexpert/pexpert.h>
extern unsigned int serialmode;
extern int switch_to_serial_console(void);
extern void task_reference(task_t);
extern void task_deallocate(task_t);
extern boolean_t iokit_notification_port_has_messages(mach_port_t);
}
class IOMobileFramebufferUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IOMobileFramebufferUserClient)
    friend class IOMobileFramebuffer;
    IOMobileFramebuffer *fb;
    task_t task;
    bool attached,closed;
    mach_port_t port;
    io_user_reference_t callback,refcon;
    uint32_t transaction,active;
    void *pendingFrame;
    uint32_t readyLayers,requiredLayers,earlySignals,pendingAttempts;
    uint64_t pendingDeadline; // Earliest requested expiration of an unpresented frame.
    bool submitted,presented;
    void *capturePixels;
    IOBufferMemoryDescriptor *captureMemory;
    uint32_t captureBytes;
    IOReturn pendingResult;
    struct Fence {uint32_t id;IOReturn result;} fences[32];
#if TEGRA30_LCD_WAIT_CACHE
    MobileFB::ReleasedWaitCache releasedWaits;
#endif
    struct Notify {mach_port_t port;UInt32 type;};
    void drop();
    IOReturn method(uint32_t,IOExternalMethodArguments *);
    void notify(const LCD::VBlank &);
    void advance();
    IOReturn signal(uint32_t,uint32_t);
    bool discard();
    static IOReturn captureMap(OSObject *,void *,void *,void *,void *);
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual bool start(IOService *);
    virtual void free();
    virtual void stop(IOService *);
    virtual IOReturn clientClose();
    virtual IOService *getService() {return getProvider();}
    virtual IOReturn registerNotificationPort(mach_port_t,UInt32,io_user_reference_t);
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
    virtual IOReturn clientMemoryForType(UInt32,IOOptionBits *,IOMemoryDescriptor **);
};
OSDefineMetaClassAndAbstractStructors(IOMobileFramebuffer,IOService)
OSDefineMetaClassAndAbstractStructors(AppleCLCD,IOMobileFramebuffer)
OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient,IOUserClient)
namespace {
volatile UInt32 nextDisplayID=0;
uint32_t allocateDisplayID() {
    // GetID is an opaque per-provider token. The original provider returns
    // its own pointer; keep that identity/lifetime contract without exposing
    // a kernel address or recycling an ID while a native CF cache may hold it.
    for(;;) {
        const UInt32 previous=nextDisplayID;
        if(previous==NativeGraphicsIdentity::InstanceMask)return 0;
        if(OSCompareAndSwap(previous,previous+1,&nextDisplayID))
            return NativeGraphicsIdentity::token(NativeGraphicsIdentity::Display,previous+1);
    }
}
}
bool IOMobileFramebuffer::init(OSDictionary *p) {
    gate=0;lcd=0;online=gateAdded=consoleReleased=displayPaused=false;defaultSurface=displayID=0;refreshInterval=0;
    vblankSent=vblankCoalesced=vblankErrors=0;
    signalLock=0;swapTimer=0;producerEvent=0;swapTimerAdded=producerEventAdded=signalsOnline=false;nextTransaction=lastPresentedTransaction=swapWaiters=0;bzero(signals,sizeof(signals));
    bzero(&mode,sizeof(mode));bzero(clients,sizeof(clients));
    if(!IOService::init(p))return false;
    displayID=allocateDisplayID();signalLock=IOLockAlloc();return displayID && signalLock;
}
bool IOMobileFramebuffer::start(IOService *p) {
    if(!IOService::start(p))return false;
#if TEGRA30_PROFILE
    registerMFBCallCounters();
#endif
    lcd=OSDynamicCast(IOLCDController,p);
    if(!lcd || !lcd->open(this)) {lcd=0;return false;}
    if(lcd->getDisplayMode(&mode)!=kIOReturnSuccess || !start_surfaces())goto fail;
    if(lcd->setPresentationManaged(true)!=kIOReturnSuccess)goto fail;
    if(mode.pixelClockHz) {
        const uint64_t horizontal=(uint64_t)mode.width+mode.hSync+mode.hBackPorch+mode.hFrontPorch;
        const uint64_t vertical=(uint64_t)mode.height+mode.vSync+mode.vBackPorch+mode.vFrontPorch;
        const uint64_t ns=(horizontal*vertical*1000000000ULL+mode.pixelClockHz/2)/mode.pixelClockHz;
        AbsoluteTime period;nanoseconds_to_absolutetime(ns,&period);
        refreshInterval=AbsoluteTime_to_scalar(&period);
    }
    gate=IOCommandGate::commandGate(this,command);
    if(!gate || lcd->getWorkLoop()->addEventSource(gate)!=kIOReturnSuccess)goto fail;
    gateAdded=true;online=true;
    swapTimer=IOTimerEventSource::timerEventSource(this,swapTick);
    if(!swapTimer || lcd->getWorkLoop()->addEventSource(swapTimer)!=kIOReturnSuccess)goto fail;
    swapTimerAdded=true;
    producerEvent=IOInterruptEventSource::interruptEventSource(this,producerReady);
    if(!producerEvent || lcd->getWorkLoop()->addEventSource(producerEvent)!=kIOReturnSuccess)goto fail;
    producerEventAdded=true;
    if(lcd->setVBlankHandler(this,vblank)!=kIOReturnSuccess)goto fail;
    IOLockLock(signalLock);signalsOnline=true;IOLockUnlock(signalLock);
    if(!publish_gpu_notifications())goto fail;
    lcd->setProperty("LCDFramebufferAdapterAttached",true);
    setName("AppleCLCD");setProperty("Built-In",true);
    setProperty("IOFBWidth",mode.width,32);setProperty("IOFBHeight",mode.height,32);
    setProperty("IOMobileFramebufferBackend","LCD controller / CPU linear surfaces");
    registerService();
    IOLog("[mobilefb] online %ux%u default=%u hardware-vblank\n",mode.width,mode.height,defaultSurface);
    return true;
fail:
    releaseResources();return false;
}
IOWorkLoop *IOMobileFramebuffer::getWorkLoop() const {return lcd?lcd->getWorkLoop():0;}
void IOMobileFramebuffer::releaseResources() {
    // Stop routing producer signals before the mailbox/timer disappears.
    // The router waits for an in-flight enqueue, without taking the LCD gate.
    unpublish_gpu_notifications();
    if(signalLock) {IOLockLock(signalLock);signalsOnline=false;bzero(signals,sizeof(signals));IOLockUnlock(signalLock);}
    if(swapTimer)swapTimer->cancelTimeout();
    if(lcd)lcd->setVBlankHandler(0,0);
    if(gateAdded) {
        gate->runAction(command,(void *)Shutdown);
        lcd->getWorkLoop()->removeEventSource(gate);gateAdded=false;
    }
    if(consoleReleased && lcd && lcd->restoreBootConsole()==kIOReturnSuccess) {
        getPlatform()->setConsoleInfo(0,kPEAcquireScreen);consoleReleased=false;
    }
    if(lcd)lcd->setPresentationManaged(false);
    if(gate)gate->release();gate=0;
    if(swapTimerAdded && lcd){lcd->getWorkLoop()->removeEventSource(swapTimer);swapTimerAdded=false;}
    if(swapTimer){swapTimer->release();swapTimer=0;}
    if(producerEventAdded && lcd){lcd->getWorkLoop()->removeEventSource(producerEvent);producerEventAdded=false;}
    if(producerEvent){producerEvent->release();producerEvent=0;}
    stop_surfaces();
    if(lcd) {lcd->setProperty("LCDFramebufferAdapterAttached",false);lcd->close(this);lcd=0;}
}
void IOMobileFramebuffer::stop(IOService *p) {releaseResources();IOService::stop(p);}
void IOMobileFramebuffer::free() {releaseResources();if(signalLock)IOLockFree(signalLock);IOService::free();}
IOReturn IOMobileFramebuffer::newUserClient(task_t t,void *s,UInt32 type,OSDictionary *p,IOUserClient **out) {
    if(!out)return kIOReturnBadArgument;*out=0;
    if(type || !online)return type?kIOReturnUnsupported:kIOReturnNotReady;
    IOMobileFramebufferUserClient *c=new IOMobileFramebufferUserClient;
    if(!c)return kIOReturnNoMemory;
    if(!c->initWithTask(t,s,type,p)) {c->release();return kIOReturnNoMemory;}
    if(!c->attach(this)) {c->release();return kIOReturnError;}
    if(!c->start(this)) {c->detach(this);c->release();return kIOReturnError;}
    *out=c;return kIOReturnSuccess;
}
IOReturn IOMobileFramebuffer::command(OSObject *o,void *op,void *client,void *a,void *b) {
    IOMobileFramebuffer *f=(IOMobileFramebuffer *)o;
    IOMobileFramebufferUserClient *c=(IOMobileFramebufferUserClient *)client;
    if((Operation)(uintptr_t)op==Shutdown) {
        f->online=false;
        for(unsigned i=0;i<8;++i)if(f->clients[i])command(o,(void *)DropClient,f->clients[i],0,0);
        f->gate->commandWakeup(&f->lastPresentedTransaction);
        // Sleeping actions still use this gate to publish their final wakeup.
        // Keep it attached until every swap waiter has left.
        while(f->swapWaiters)f->gate->commandSleep(&f->swapWaiters,THREAD_UNINT);
        return kIOReturnSuccess;
    }
    unsigned count=0,slot=8;
    for(unsigned i=0;i<8;++i) {if(f->clients[i])++count;if(f->clients[i]==c)slot=i;}
    if((Operation)(uintptr_t)op==DropClient) {
        if(slot==8)return kIOReturnSuccess;
#if TEGRA30_LCD_WAIT_CACHE
        IOLockLock(f->signalLock);c->releasedWaits.close();IOLockUnlock(f->signalLock);
#endif
        f->updateSignalSlot(c,0);c->discard();
        f->clients[slot]=0;c->attached=false;c->closed=true;c->callback=0;c->active=0;
        f->gate->commandWakeup(&f->lastPresentedTransaction);
        if(c->port) {c->releaseNotificationPort(c->port);c->port=MACH_PORT_NULL;}
        IOReturn dropResult=kIOReturnSuccess;
        if(count==1) {
            if(!f->reset_frame_state()) {
                dropResult=kIOReturnError;
                IOLog("[mobilefb] retaining display state after incomplete cleanup\n");
            }else f->lastPresentedTransaction=0;
        }
        if(count==1 && f->consoleReleased) {
            IOReturn error=f->lcd->restoreBootConsole();
            f->setProperty("IOMFBLastRestoreError",(uint32_t)error,32);
            if(error) {IOLog("[mobilefb] console restore failed %x; drawing stays released\n",error);return error;}
            f->getPlatform()->setConsoleInfo(0,kPEAcquireScreen);f->consoleReleased=false;
            IOLog("[mobilefb] console acquired last-client\n");
        }
        return dropResult;
    }
    if(!f->online)return kIOReturnNotReady;
    if((Operation)(uintptr_t)op==AddClient) {
        if(slot!=8)return kIOReturnSuccess;
        for(unsigned i=0;i<8;++i)if(!f->clients[i]) {slot=i;break;}
        if(slot==8)return kIOReturnNoResources;
        f->clients[slot]=c;c->attached=true;
#if TEGRA30_LCD_WAIT_CACHE
        IOLockLock(f->signalLock);c->releasedWaits.open();IOLockUnlock(f->signalLock);
#endif
        return kIOReturnSuccess;
    }
    if(slot==8 || c->closed)return kIOReturnNotReady;
    if((Operation)(uintptr_t)op==Notification) {
        IOMobileFramebufferUserClient::Notify *n=(IOMobileFramebufferUserClient::Notify *)a;
        if(n->type)return kIOReturnUnsupported;
        if(c->port)c->releaseNotificationPort(c->port);
        c->port=n->port;n->port=MACH_PORT_NULL;return kIOReturnSuccess;
    }
    if((Operation)(uintptr_t)op==Method) {
        const uint32_t selector=(uint32_t)(uintptr_t)a;
#if TEGRA30_PROFILE
        MFBCallTime actionTime(selector,true);
#endif
        IOExternalMethodArguments *args=(IOExternalMethodArguments *)b;
        IOReturn result=c->method(selector,args);
        // Native SwapBegin expects the preceding accepted transaction to
        // finish before receiving its next ID. Release the LCD gate while
        // waiting, so the event can latch it; an unsubmitted Begin remains
        // Busy rather than waiting on work the same caller has not supplied.
        const bool beginWait=selector==4 && c->submitted;
        if(result!=kIOReturnBusy || (!beginWait &&
           (selector!=6 || (args->scalarInput[1]&MobileFB::WaitNonBlocking))))return result;
        c->retain();++f->swapWaiters;
        do {
            // The condition check and sleep registration share the LCD gate,
            // so a completion cannot be lost between them. commandSleep
            // releases the recursive LCD lock and restores it before returning.
            const IOReturn wake=f->gate->commandSleep(&f->lastPresentedTransaction,THREAD_INTERRUPTIBLE);
            if(!f->online || !c->attached || c->closed) {result=kIOReturnNotReady;break;}
            if(wake!=THREAD_AWAKENED) {result=kIOReturnAborted;break;}
            // Native timeout applies to queued-frame expiration, not to the
            // time spent waiting for an already displayed frame's replacement.
            result=c->method(selector,args);
        }while(result==kIOReturnBusy && (selector==6 || c->submitted));
        if(!--f->swapWaiters)f->gate->commandWakeup(&f->swapWaiters);
        c->release();return result;
    }
    return kIOReturnUnsupported;
}
void IOMobileFramebuffer::releaseConsole() {
    if(consoleReleased)return;
    // Called only after a real frame has latched into LCD-owned memory.
    // Releasing the text console at connection time cleared the boot display
    // during CA startup, long before a producer had supplied any pixels.
    if(serialmode&2)switch_to_serial_console();
    getPlatform()->setConsoleInfo(0,kPEReleaseScreen);consoleReleased=true;
    IOLog("[mobilefb] console released first-frame\n");
}
void IOMobileFramebuffer::vblank(OSObject *o,IOLCDController *,const LCD::VBlank &v) {
    IOMobileFramebuffer *f=(IOMobileFramebuffer *)o;
    if(!f->online)return;
    bool pending=false;
    for(unsigned i=0;i<8;++i)if(f->clients[i]) {
        f->clients[i]->notify(v);
        pending|=f->clients[i]->submitted;
    }
    // A PM-driven resume can bypass native RequestPowerChange. Enqueue work
    // without replacing a timer callout already waiting for this LCD gate.
    // Repeated VBLs must not invalidate producer completion delivery.
    if(pending && f->producerEvent)f->producerEvent->interruptOccurred(0,0,0);
}
void IOMobileFramebuffer::updateSignalSlot(IOMobileFramebufferUserClient *client,uint32_t transaction) {
    IOLockLock(signalLock);
    for(unsigned i=0;i<8;++i)if(clients[i]==client) {
        signals[i].owner=transaction?(uintptr_t)client->task:0;
        signals[i].transaction=transaction;signals[i].mask=0;break;
    }
    IOLockUnlock(signalLock);
}
IOReturn IOMobileFramebuffer::enqueueProducerSignal(IOService *service,uintptr_t owner,
    uint32_t transaction,uint32_t layer,bool deliver) {
    IOMobileFramebuffer *fb=OSDynamicCast(IOMobileFramebuffer,service);
    if(!fb || !owner || !transaction || layer>2)return kIOReturnBadArgument;
    // May be called with the GPU provider lock held. Never take the display
    // workloop here; its timer obtains the producer barrier in the other order.
    IOLockLock(fb->signalLock);IOReturn result=kIOReturnNotReady;
    if(fb->signalsOnline && fb->producerEvent) {
        result=kIOReturnNotFound;
        for(unsigned i=0;i<8;++i)if(fb->signals[i].owner==owner && fb->signals[i].transaction==transaction) {
            result=kIOReturnSuccess;
            if(deliver) {
                fb->signals[i].mask|=1U<<layer;
                fb->producerEvent->interruptOccurred(0,0,0);
            }
            break;
        }
    }
    IOLockUnlock(fb->signalLock);return result;
}
void IOMobileFramebuffer::producerReady(OSObject *object,IOInterruptEventSource *source,int) {
    IOMobileFramebuffer *fb=OSDynamicCast(IOMobileFramebuffer,object);
    if(!fb || source!=fb->producerEvent || !fb->online)return;
    swapTick(object,fb->swapTimer);
}
void IOMobileFramebuffer::swapTick(OSObject *object,IOTimerEventSource *timer) {
    IOMobileFramebuffer *fb=OSDynamicCast(IOMobileFramebuffer,object);
    if(!fb || !fb->online || timer!=fb->swapTimer)return;
    bool again=false;
    for(unsigned i=0;i<8;++i)if(fb->clients[i]) {
        IOMobileFramebufferUserClient *client=fb->clients[i];
        IOLockLock(fb->signalLock);
        uint32_t mask=fb->signals[i].mask,transaction=fb->signals[i].transaction;fb->signals[i].mask=0;
        IOLockUnlock(fb->signalLock);
        if(mask) {
            static unsigned traced;
            if(traced++<8)IOLog("[mobilefb] producer delivered transaction=%u layers=%x\n",transaction,mask);
            client->signal(transaction,mask);
        }
        client->advance();
        if(client->submitted && (client->presented || (!fb->displayPaused &&
           (client->readyLayers&client->requiredLayers)==client->requiredLayers))) {
            if(++client->pendingAttempts<1000)again=true;
            else {
                // No late retry may display a frame after reporting timeout.
                client->presented=true;client->pendingResult=kIOReturnTimeout;client->pendingDeadline=0;client->advance();
            }
        }
        // An explicitly timed wait must expire even before producer signals
        // arrive, or while normal presentation is parked for screen sleep.
        if(client->submitted && client->pendingDeadline)again=true;
    }
    if(again)timer->setTimeoutMS(1);
}
bool IOMobileFramebufferUserClient::discard() {
    if(pendingFrame) {
        if(!fb || !fb->release_frame(pendingFrame))return false;
        pendingFrame=0;
    }
    submitted=false;pendingDeadline=0;return true;
}
void IOMobileFramebufferUserClient::advance() {
    if(!submitted || !pendingFrame)return;
    if(!presented && pendingDeadline) {
        AbsoluteTime now;clock_get_uptime(&now);
        if(AbsoluteTime_to_scalar(&now)>=pendingDeadline) {
            // Expiration only cancels queued work, never an already displayed
            // frame. Keep ownership until release_frame finishes successfully.
            presented=true;pendingResult=kIOReturnTimeout;pendingDeadline=0;
        }
    }
    if(!presented) {
        if((readyLayers&requiredLayers)!=requiredLayers) {
            static unsigned traced;
            if(traced++<8)IOLog("[mobilefb] waiting producer transaction=%u required=%x ready=%x\n",active,requiredLayers,readyLayers);
            return;
        }
        LCD::PowerState power;
        IOReturn result=fb->lcd->getDisplayPowerState(&power);
        if(result==kIOReturnSuccess && (power==LCD::Off || power==LCD::ControllerOn)) {
            // Retain accepted planes across screen sleep. Power-off is not a
            // failed GPU copy or presentation, and must not consume retries.
            fb->displayPaused=true;pendingAttempts=0;return;
        }
        fb->displayPaused=false;
        if(result==kIOReturnSuccess || result==kIOReturnUnsupported) {
#if TEGRA30_LCD_COPY_RELEASE
            bool released=false;
            result=fb->prepare_retained_transaction(pendingFrame,active,released);
            if(result==kIOReturnSuccess && released) {
                IOLockLock(fb->signalLock);releasedWaits.remember(active);IOLockUnlock(fb->signalLock);
            }
            if(result==kIOReturnSuccess)
#endif
            result=fb->present_retained_transaction(pendingFrame,active);
        }
        if(result==kIOReturnBusy) {
            static unsigned traced;
            if(traced++<8)IOLog("[mobilefb] presentation busy transaction=%u required=%x ready=%x\n",active,requiredLayers,readyLayers);
            return;
        }
        if(result==kIOReturnSuccess) {
            fb->lastPresentedTransaction=active;
            fb->gate->commandWakeup(&fb->lastPresentedTransaction);
        }
        pendingResult=result;presented=true;pendingDeadline=0;
    }
#if TEGRA30_LCD_WAIT_CACHE
    if(pendingResult!=kIOReturnSuccess) {
        IOLockLock(fb->signalLock);releasedWaits.forget(active);IOLockUnlock(fb->signalLock);
    }
#endif
    if(!discard())return;
    Fence *fence=&fences[active%32];fence->id=active;fence->result=pendingResult;
    active=0;fb->updateSignalSlot(this,0);
#if TEGRA30_LCD_WAIT_CACHE
    fb->rememberReleasedWaits();
#endif
    fb->gate->commandWakeup(&fb->lastPresentedTransaction);
}
#if TEGRA30_LCD_WAIT_CACHE
void IOMobileFramebuffer::rememberReleasedWaits() {
    // Called under the presentation gate, after real cleanup has completed.
    // Build release proofs before taking the mailbox lock: a backend may
    // inspect retained scanout ownership under its own locks.
    for(unsigned client=0;client<8;++client)if(clients[client]) {
        IOMobileFramebufferUserClient *c=clients[client];uint32_t ids[32];bool held[32];unsigned count=0;
        for(unsigned i=0;i<32;++i) {
            const IOMobileFramebufferUserClient::Fence &f=c->fences[i];
            if(f.id && f.result==kIOReturnSuccess) {
                ids[count]=f.id;held[count]=retains_transaction(f.id);++count;
            }
        }
        IOLockLock(signalLock);
        for(unsigned i=0;i<count;++i) {
            if(held[i])c->releasedWaits.rememberHeld(ids[i]);
            else c->releasedWaits.remember(ids[i]);
        }
        IOLockUnlock(signalLock);
    }
}
#endif
IOReturn IOMobileFramebufferUserClient::signal(uint32_t id,uint32_t mask) {
    if(!id || (mask&~7U) || !mask)return kIOReturnBadArgument;
    if(id!=active) {
        Fence *fence=&fences[id%32];
        return fence->id==id?kIOReturnSuccess:kIOReturnNotFound;
    }
    if(submitted)readyLayers|=mask;else earlySignals|=mask;
    return kIOReturnSuccess;
}
bool IOMobileFramebufferUserClient::initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) {
    fb=0;task=t;attached=closed=false;port=MACH_PORT_NULL;callback=refcon=0;
    transaction=active=0;bzero(fences,sizeof(fences));
    pendingFrame=0;readyLayers=requiredLayers=earlySignals=pendingAttempts=0;pendingDeadline=0;
    submitted=presented=false;pendingResult=kIOReturnSuccess;task=0;
    capturePixels=0;captureMemory=0;captureBytes=0;
    if(!t || type || t!=current_task() || !IOUserClient::initWithTask(t,s,type,p))return false;
    task=t;task_reference(task);return true;
}
bool IOMobileFramebufferUserClient::start(IOService *p) {
    if(!IOUserClient::start(p))return false;
    fb=OSDynamicCast(IOMobileFramebuffer,p);
    return fb && fb->gate && fb->gate->runAction(IOMobileFramebuffer::command,
        (void *)IOMobileFramebuffer::AddClient,this)==kIOReturnSuccess;
}
void IOMobileFramebufferUserClient::drop() {
    if(attached && fb && fb->gate)fb->gate->runAction(IOMobileFramebuffer::command,
        (void *)IOMobileFramebuffer::DropClient,this);
    closed=true;
}
IOReturn IOMobileFramebufferUserClient::clientClose() {drop();terminate();return kIOReturnSuccess;}
void IOMobileFramebufferUserClient::stop(IOService *p) {drop();IOUserClient::stop(p);}
void IOMobileFramebufferUserClient::free() {
    drop();if(!discard()){IOLog("[mobilefb] retaining client after incomplete frame cleanup\n");return;}
    if(captureMemory)captureMemory->release();captureMemory=0;capturePixels=0;captureBytes=0;
    if(port)releaseNotificationPort(port);if(task)task_deallocate(task);IOUserClient::free();
}
IOReturn IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t p,UInt32 t,io_user_reference_t) {
    Notify n={p,t};
    IOReturn result=fb && fb->gate?fb->gate->runAction(IOMobileFramebuffer::command,
        (void *)IOMobileFramebuffer::Notification,this,&n):kIOReturnNotReady;
    // IOKit transfers one send right even when registration is rejected.
    // Only the successful gate action consumes n.port into the endpoint.
    if(n.port)releaseNotificationPort(n.port);return result;
}
IOReturn IOMobileFramebufferUserClient::captureMap(OSObject *,void *object,void *options,void *memory,void *) {
    IOMobileFramebufferUserClient *client=static_cast<IOMobileFramebufferUserClient *>(object);
    if(client->closed || !client->attached || !client->captureMemory)return kIOReturnNotReady;
    // Only this connection's owned snapshot is exported. Existing mappings
    // retain their descriptor if a later capture replaces the snapshot.
    client->captureMemory->retain();
    *static_cast<IOMemoryDescriptor **>(memory)=client->captureMemory;
    *static_cast<IOOptionBits *>(options)=kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache;
    return kIOReturnSuccess;
}
IOReturn IOMobileFramebufferUserClient::clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) {
    if(!options || !memory)return kIOReturnBadArgument;*memory=0;
    if(type!=LCD::CaptureMemoryType)return kIOReturnUnsupported;
    if(clientHasPrivilege(task,kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)return kIOReturnNotPrivileged;
    return fb && fb->gate?fb->gate->runAction(captureMap,this,options,memory):kIOReturnNotReady;
}
void IOMobileFramebufferUserClient::notify(const LCD::VBlank &v) {
    if(closed || !port || !callback)return;
    // VSync describes the latest scan boundary, not work to replay later.
    // Kernel async sends bypass the ordinary port queue limit and eventually
    // block at its kernel limit. Never build a stale-frame backlog or block
    // this LCD gate behind a receiver that needs the same gate for SwapEnd.
    // The retained notification right keeps the endpoint alive; this gate
    // serializes all producers for this connection. Keep at most one queued
    // callback while the native runloop is busy processing the previous one.
    if(iokit_notification_port_has_messages(port)) {++fb->vblankCoalesced;return;}
    // Native IOMFBServer uses the third UInt64 as CVTimeStamp's refresh
    // period. Delayed/coalesced workloop delivery is not a different panel
    // refresh rate. Derive this duration from the actual programmed clock
    // and totals; keep VBlank's observed interval as diagnostic evidence.
    const uint64_t interval=fb->refreshInterval?fb->refreshInterval:v.interval;
    // QuartzCore's DisplayLink uses the first UInt64 as the VBlank counter
    // when applying frameInterval. The next two are Mach host-time ticks.
    io_user_reference_t values[6]={(uint32_t)v.sequence,(uint32_t)(v.sequence>>32),
        (uint32_t)v.observedTime,(uint32_t)(v.observedTime>>32),(uint32_t)interval,(uint32_t)(interval>>32)};
    OSAsyncReference64 reference;bzero(reference,sizeof(reference));
    setAsyncReference64(reference,port,callback,refcon);
    if(sendAsyncResult64(reference,kIOReturnSuccess,values,6)==kIOReturnSuccess)++fb->vblankSent;
    else {++fb->vblankErrors;callback=0;}
}
static bool shape(IOExternalMethodArguments *a,unsigned si,unsigned bi,unsigned so,unsigned bo) {
    return a && !a->asyncWakePort && !a->asyncReferenceCount &&
        !a->structureInputDescriptor && !a->structureOutputDescriptor &&
        a->scalarInputCount==si && (!si || a->scalarInput) &&
        a->structureInputSize==bi && (!bi || a->structureInput) &&
        a->scalarOutputCount==so && (!so || a->scalarOutput) &&
        a->structureOutputSize==bo && (!bo || a->structureOutput);
}
IOReturn IOMobileFramebufferUserClient::method(uint32_t sel,IOExternalMethodArguments *a) {
    if(sel==LCD::CaptureSelector && shape(a,0,0,0,sizeof(LCD::CaptureInfo))) {
        if(clientHasPrivilege(task,kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)return kIOReturnNotPrivileged;
        fb->setProperty("IOMFBVSyncSent",fb->vblankSent,64);
        fb->setProperty("IOMFBVSyncCoalesced",fb->vblankCoalesced,64);
        fb->setProperty("IOMFBVSyncErrors",fb->vblankErrors,64);
        unsigned submitted=0;
        for(unsigned i=0;i<8;++i)if(fb->clients[i] && fb->clients[i]->submitted)++submitted;
        fb->setProperty("IOMFBSubmittedFrames",submitted,32);
        fb->setProperty("IOMFBSwapWaiters",fb->swapWaiters,32);
        fb->setProperty("IOMFBLastPresentedTransaction",fb->lastPresentedTransaction,32);
        fb->setProperty("IOMFBNextTransaction",fb->nextTransaction,32);
        const uint64_t needed=(uint64_t)fb->mode.rowBytes*fb->mode.height;
        if(!needed || needed>16*1024*1024)return kIOReturnUnsupported;
        IOBufferMemoryDescriptor *pending=IOBufferMemoryDescriptor::withOptions(
            kIODirectionInOut|kIOMemoryKernelUserShared,(uint32_t)needed,4096);
        if(!pending || !pending->getBytesNoCopy()) {if(pending)pending->release();return kIOReturnNoMemory;}
        void *pixels=pending->getBytesNoCopy();
        LCD::CaptureInfo info;
        IOReturn error=fb->lcd->copyScanout(pixels,(uint32_t)needed,&info);
        if(error || info.bytes!=needed) {pending->release();return error?error:kIOReturnIOError;}
        if(captureMemory)captureMemory->release();
        captureMemory=pending;capturePixels=pixels;captureBytes=info.bytes;
        memcpy(a->structureOutput,&info,sizeof(info));return kIOReturnSuccess;
    }
    if(sel==LCD::CaptureReadSelector && a->scalarInputCount==2 && a->scalarInput &&
       a->scalarInput[1] && a->scalarInput[1]<=LCD::CaptureChunk &&
       shape(a,2,0,0,(unsigned)a->scalarInput[1])) {
        const uint64_t offset=a->scalarInput[0],length=a->scalarInput[1];
        if(!capturePixels || offset>captureBytes || length>captureBytes-offset)return kIOReturnBadArgument;
        memcpy(a->structureOutput,(uint8_t *)capturePixels+(uint32_t)offset,(uint32_t)length);return kIOReturnSuccess;
    }
    if(sel==1 && shape(a,2,0,0,0)) {
        // Native kern_SwapSurface sends the IOSurface ID followed by layer.
        // Serialize direct swaps with this connection's transactional path.
        uint64_t surface=a->scalarInput[0],layer=a->scalarInput[1];
        if(!surface || surface>0xffffffffULL || layer>2)return kIOReturnBadArgument;
        if(active || submitted)return kIOReturnBusy;
        IOReturn result=fb->present_layer_surface(task,(uint32_t)surface,(uint32_t)layer);
        if(result==kIOReturnSuccess) {
            fb->lastPresentedTransaction=0;
#if TEGRA30_LCD_WAIT_CACHE
            fb->rememberReleasedWaits();
#endif
            fb->gate->commandWakeup(&fb->lastPresentedTransaction);
        }
        return result;
    }
    if(sel==2 && shape(a,2,0,0,0)) {
        uint64_t surface=a->scalarInput[0],layer=a->scalarInput[1];
        if(!surface || surface>0xffffffffULL || layer>2)return kIOReturnBadArgument;
        return fb->wait_surface(task,(uint32_t)surface);
    }
    if(sel==3 && shape(a,0,0,1,0)) {a->scalarOutput[0]=fb->defaultSurface;return kIOReturnSuccess;}
    if(sel==7 && shape(a,0,0,1,0)) {
        // The framework caches this nonzero UInt32 at connection+0x12c.
        // All clients of one provider must observe the same instance token.
        if(!fb->displayID)return kIOReturnNotReady;
        a->scalarOutput[0]=fb->displayID;return kIOReturnSuccess;
    }
    if(sel==8 && shape(a,0,0,2,0)) {a->scalarOutput[0]=fb->mode.width;a->scalarOutput[1]=fb->mode.height;return kIOReturnSuccess;}
    if(sel==12 && shape(a,1,0,0,0)) {
        // Original CA::WindowServer::IOMFBDisplay requests Boolean0/1.
        // Drive the LCD's actual panel/controller/backlight sequence and
        // return its hardware result, not a cached requested-power value.
        if(a->scalarInput[0]>1)return kIOReturnBadArgument;
        const bool on=a->scalarInput[0]!=0;
        IOReturn result=fb->lcd->setDisplayPower(on);
        if(result==kIOReturnSuccess) {
            fb->displayPaused=!on;
            bool pending=false;
            for(unsigned i=0;i<8;++i)if(fb->clients[i] && fb->clients[i]->submitted) {
                fb->clients[i]->pendingAttempts=0;pending=true;
            }
            if(on && pending)fb->swapTimer->setTimeoutMS(1);
        }
        return result;
    }
    if(sel==28 && shape(a,0,0,1,0)) {
        const uint32_t pitch=fb->dot_pitch();
        if(!pitch || pitch>4096)return kIOReturnNotFound;
        a->scalarOutput[0]=pitch;return kIOReturnSuccess;
    }
    if(sel==29 && shape(a,0,0,0,sizeof(MobileFB::DisplayArea))) {
        const uint32_t pitch=fb->dot_pitch();MobileFB::DisplayArea area;
        if(!pitch || pitch>4096)return kIOReturnNotFound;
        // Native 10B329 getter writes height/pitch, then width/pitch. These
        // are Float32 words, not selector8's pair of scalar pixel counts.
        if(!MobileFB::ratioFloatBits(fb->mode.height,pitch,area.first) ||
           !MobileFB::ratioFloatBits(fb->mode.width,pitch,area.second))return kIOReturnBadArgument;
        memcpy(a->structureOutput,&area,sizeof(area));return kIOReturnSuccess;
    }
    if(sel==15 && shape(a,2,0,1,0)) {
        const uint64_t value=a->scalarInput[0],mask=a->scalarInput[1];
        if(value>0xffffffffULL || mask>0xffffffffULL)return kIOReturnBadArgument;
        // Native IOMFBDisplay clears bit0x10 when page flipping is enabled.
        // Query/clear is already satisfied by our actual presentation path.
        // Enabling disabled-page-flip mode or other debug controls requires
        // a distinct implementation and must preserve the caller's output.
        if((mask&~0x10ULL) || (value&mask))return kIOReturnUnsupported;
        a->scalarOutput[0]=0;return kIOReturnSuccess;
    }
    // IOMobileFramebufferIsMainDisplay maps selector18 == 1 to the main panel.
    if(sel==18 && shape(a,0,0,1,0)) {a->scalarOutput[0]=1;return kIOReturnSuccess;}
    // Original CLCD's internal route is device0; device3 is its external
    // route. The Nexus7 has one already-selected internal LVDS panel.
    // Selection is idempotent and independent of RequestPowerChange12.
    if(sel==22 && shape(a,1,0,0,0)) {
        if(a->scalarInput[0]>0xffffffffULL)return kIOReturnBadArgument;
        return a->scalarInput[0]?kIOReturnUnsupported:kIOReturnSuccess;
    }
    if(sel==4 && shape(a,0,0,1,0)) {
        if(active)return kIOReturnBusy;
        if(fb->nextTransaction==0xffffffffU)return kIOReturnNoResources;
        transaction=active=++fb->nextTransaction;earlySignals=0;
        fb->updateSignalSlot(this,active);a->scalarOutput[0]=active;return kIOReturnSuccess;
    }
    if(sel==5 && shape(a,0,MobileFB::SwapBytes,0,0)) {
        if(submitted) {
            static unsigned traced;
            if(traced++<8)IOLog("[mobilefb] swap_end busy transaction=%u presented=%u required=%x ready=%x\n",active,presented,requiredLayers,readyLayers);
            return kIOReturnBusy;
        }
        uint32_t words[MobileFB::SwapBytes/4];memcpy(words,a->structureInput,sizeof(words));
        MobileFB::Frame frame;
        if(!MobileFB::decode(words,active,fb->mode.width,fb->mode.height,frame)) {
            static unsigned rejected;
            if(rejected++<8)IOLog("[mobilefb] rejected swap=%u active=%u surfaces=%u,%u,%u src=%u,%u,%u,%u dst=%u,%u,%u,%u sizes=%u,%u mask=%x,%x bg=%x\n",
                words[0],active,words[1],words[2],words[3],words[4],words[5],words[6],words[7],
                words[34],words[35],words[36],words[37],words[18],words[19],words[46],words[47],words[48]);
            if(rejected==1)for(unsigned i=0;i<54;i+=6)IOLog("[mobilefb] words[%u]=%x,%x,%x,%x,%x,%x\n",i,words[i],words[i+1],words[i+2],words[i+3],words[i+4],words[i+5]);
            return kIOReturnBadArgument;
        }
        void *owned=0;IOReturn error=fb->retain_frame(task,frame,&owned);
        if(error!=kIOReturnSuccess && !owned)return error;
        if(!owned)return kIOReturnError;
        pendingFrame=owned;submitted=true;presented=error!=kIOReturnSuccess;pendingResult=error;pendingAttempts=0;pendingDeadline=0;
        requiredLayers=words[46]&7U;readyLayers=(words[47]&7U)|earlySignals;
        // Acceptance owns the input, but must not wait for the LCD latch on
        // the compositor's calling thread. The existing workloop event
        // performs presentation and publishes the real completion fence.
        if(presented)advance();
        if(submitted)fb->producerEvent->interruptOccurred(0,0,0);
        return error;
    }
    if(sel==6 && shape(a,3,0,0,0)) {
        uint64_t id=a->scalarInput[0],options=a->scalarInput[1];
        uint64_t ms=a->scalarInput[2];
        if(id>0xffffffffULL || options>0xffffffffULL || ms>0xffffffffULL)return kIOReturnBadArgument;
        const uint32_t mode=(uint32_t)options&~MobileFB::WaitNonBlocking;
        if(mode>MobileFB::WaitPoweredOff)return kIOReturnBadArgument;
        if(mode==MobileFB::WaitPoweredOn || mode==MobileFB::WaitPoweredOff) {
            // Native swap_wait checks completed provider power, ignoring the
            // transaction/timeout. Its bit31 wrapper returns Busy on mismatch;
            // the gated form returns BadArgument without sleeping. Power is
            // synchronous on this same LCD workloop, including PM transitions,
            // so querying actual state also excludes an unfinished transition.
            LCD::PowerState power;
            IOReturn result=fb->lcd->getDisplayPowerState(&power);
            if(result!=kIOReturnSuccess)return result;
            if(power!=LCD::Off && power!=LCD::ControllerOn && power!=LCD::PanelOn)
                return kIOReturnNotReady;
            const bool on=power==LCD::PanelOn;
            if(on==(mode==MobileFB::WaitPoweredOn))return kIOReturnSuccess;
            return (options&MobileFB::WaitNonBlocking)?kIOReturnBusy:kIOReturnBadArgument;
        }
        IOMobileFramebufferUserClient *queued=0;
        if(id && mode<=MobileFB::WaitPresented) {
            for(unsigned i=0;i<8;++i)if(fb->clients[i] && fb->clients[i]->active==id &&
                fb->clients[i]->submitted && !fb->clients[i]->presented) {queued=fb->clients[i];break;}
        }
        if(queued && ms) {
            AbsoluteTime deadline;clock_interval_to_deadline((uint32_t)ms,1000000,&deadline);
            const uint64_t requested=AbsoluteTime_to_scalar(&deadline);
            if(!queued->pendingDeadline || requested<queued->pendingDeadline) {
                // Schedule before committing a new deadline. Repeated polls
                // may shorten an expiration but must never extend it.
                IOReturn error=fb->swapTimer->setTimeoutMS(1);
                if(error!=kIOReturnSuccess)return error;
                queued->pendingDeadline=requested;
            }
        }
        // Query only. Even a nonblocking native SwapWait must not enter the
        // synchronous LCD latch wait. The event/timer owns queue progress;
        // a blocking caller sleeps on its completion under this same gate.
        if(mode==MobileFB::WaitIdle) {
            for(unsigned i=0;i<8;++i)if(fb->clients[i] && fb->clients[i]->submitted)return kIOReturnBusy;
            return kIOReturnSuccess;
        }
        if(!id)return transaction?kIOReturnNotFound:kIOReturnSuccess;
        // Native wait conditions belong to the display provider, not to the
        // connection that issued the query. A submitted frame stays pending
        // through cleanup; a begun but unsubmitted transaction is not queued.
        for(unsigned i=0;i<8;++i)if(fb->clients[i]) {
            IOMobileFramebufferUserClient *client=fb->clients[i];
            if(client->active==id && client->submitted)return kIOReturnBusy;
        }
        // Expiration records belong to the frame's endpoint. Other clients
        // observe its removal from the provider queue, not its private error.
        Fence *f=&fences[(uint32_t)id%32];
        if(f->id==id && f->result!=kIOReturnSuccess)return f->result;
        // IDs are provider-wide, monotonic and never reused. An issued ID no
        // longer queued/displayed is released even after its history entry
        // has been replaced. Retain rejection of IDs never issued here.
        if(id>fb->nextTransaction)return kIOReturnNotFound;
        return mode==MobileFB::WaitReleased && fb->retains_transaction((uint32_t)id)?kIOReturnBusy:kIOReturnSuccess;
    }
    if(sel==20 && shape(a,2,0,0,0)) {
        if(!a->scalarInput[0] || a->scalarInput[0]>0xffffffffULL || a->scalarInput[1]>2)return kIOReturnBadArgument;
        IOReturn result=signal((uint32_t)a->scalarInput[0],1U<<(uint32_t)a->scalarInput[1]);
        if(result==kIOReturnSuccess && submitted)fb->producerEvent->interruptOccurred(0,0,0);
        return result;
    }
    if(sel==9 && shape(a,2,0,0,0)) {
        if(a->scalarInput[0]>0xffffffffULL || a->scalarInput[1]>0xffffffffULL)return kIOReturnBadArgument;
        callback=a->scalarInput[0];refcon=a->scalarInput[1];return kIOReturnSuccess;
    }
    static unsigned unsupported;
    if(unsupported++<24)IOLog("[mobilefb] unsupported selector=%u in=%u/%u out=%u/%u\n",
        sel,a->scalarInputCount,(unsigned)a->structureInputSize,
        a->scalarOutputCount,(unsigned)a->structureOutputSize);
    return kIOReturnUnsupported;
}
IOReturn IOMobileFramebufferUserClient::externalMethod(uint32_t sel,IOExternalMethodArguments *a,
        IOExternalMethodDispatch *,OSObject *,void *) {
    if(!a || a->structureInputDescriptor || a->structureOutputDescriptor)return kIOReturnBadArgument;
    if(current_task()!=task)return kIOReturnNotPermitted;
    if(!fb)return kIOReturnNotReady;
#if TEGRA30_PROFILE
    MFBCallTime callTime(sel,false);
#endif
    // Admit through the mailbox lifecycle lock, retaining the actual workloop
    // before stop can detach the command gate. Both runAction paths use the
    // same LCD lock; a late admitted action sees online=false without touching
    // a removed event source. Keep the provider alive until that action exits.
    IOMobileFramebuffer *provider=fb;provider->retain();
    IOLockLock(provider->signalLock);
    IOWorkLoop *loop=provider->signalsOnline?provider->getWorkLoop():0;
    if(loop)loop->retain();
#if TEGRA30_LCD_WAIT_CACHE
    // Query completed pages without waiting behind another page's LCD latch.
    // Held entries name only completed, still-scanned transactions: they have
    // no queued expiration to update. Pending/unknown IDs retain the gated
    // path, including its timeout scheduling and private failure semantics.
    const bool releaseQuery=loop && sel==6 && shape(a,3,0,0,0) && a->scalarInput[0]<=0xffffffffULL &&
        a->scalarInput[1]==(MobileFB::WaitNonBlocking|MobileFB::WaitReleased) &&
        a->scalarInput[2]<=0xffffffffULL;
    const MobileFB::ReleasedWaitCache::State releaseState=releaseQuery?
        releasedWaits.state((uint32_t)a->scalarInput[0]):MobileFB::ReleasedWaitCache::Unknown;
#endif
    IOLockUnlock(provider->signalLock);
#if TEGRA30_LCD_WAIT_CACHE
    if(releaseState!=MobileFB::ReleasedWaitCache::Unknown) {
        loop->release();provider->release();
        return releaseState==MobileFB::ReleasedWaitCache::Released?kIOReturnSuccess:kIOReturnBusy;
    }
#endif
    IOReturn result=loop?loop->runAction(IOMobileFramebuffer::command,provider,
        (void *)IOMobileFramebuffer::Method,this,(void *)(uintptr_t)sel,a):kIOReturnNotReady;
    if(loop)loop->release();provider->release();return result;
}
