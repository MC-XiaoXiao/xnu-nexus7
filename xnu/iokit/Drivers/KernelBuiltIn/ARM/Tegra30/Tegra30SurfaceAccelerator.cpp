/* SPDX-License-Identifier: BSD-2-Clause
 * Native IOSurfaceAccelerator frontend over the platform's owned GR3D queue.
 * The Apple class name is the matching ABI used by 10B329 IOSurface.framework;
 * all pixel storage, authorization, DMA and completion belong to Tegra30.
 */
#include "Tegra30Graphics.h"
#include "Tegra30RenderABI.h"
#include "Tegra30SurfaceAcceleratorABI.h"
#include "Tegra30SurfaceBlit.h"
#include "Tegra30SurfaceDMA.h"
#include "Tegra30Surface.h"
#include "../LCD/NativeGraphicsIdentity.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/OSAtomic.h>
extern "C" {
extern void task_reference(task_t);
extern void task_deallocate(task_t);
}

class AppleM2ScalerCSCDriver : public IOService {
    OSDeclareDefaultStructors(AppleM2ScalerCSCDriver)
    IOAcceleratorES *accelerator;
    uint32_t identifier;
public:
    virtual bool init(OSDictionary *properties=0);
    virtual bool start(IOService *);
    virtual void free();
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
    IOAcceleratorES *graphicsAccelerator() const {return accelerator;}
    uint32_t acceleratorID() const {return identifier;}
};
class Tegra30SurfaceAcceleratorClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30SurfaceAcceleratorClient)
    friend IOReturn tegra30_signal_surface_condition(IOAcceleratorES *,task_t,uint32_t,uint32_t,uint32_t);
    task_t owner;
    IOAcceleratorES *accelerator;
    IOLock *lock;
    void *shared,*context;
    uint32_t identifier;
    bool closed,pending;
    // A WithSwap owns this endpoint through retirement and display delivery,
    // including after the user closes its connection. Notification retries
    // must never replay an already retired GPU copy.
    bool workRetired,swapPending,swapHold;
    uint32_t swapDisplay,swapTransaction,swapLayer;
    mach_port_t notificationPort;
    OSAsyncReference completionReference;
    uint32_t completionArgument,pollAttempts;
    bool callbackPending,timerAttached;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    // List and condition signal are protected by graphicsSessionLock, so a
    // producer may release this gate without acquiring the native client lock.
    Tegra30SurfaceAcceleratorClient *nextSurfaceClient;
    bool registered,conditionSignaled,conditionalPending,conditionalSubmitted;
    uint32_t conditionID,conditionalFlags;
    IOReturn conditionalResult;
    bool useBlit;
    TegraRender::ImageQuad blitQuad;
    struct HeldImage {
        Tegra30SurfaceDMA::Pinned pin;
        uint64_t resource;
        uint32_t surface;
        IOMemoryDescriptor *backing;
        bool voted;
        HeldImage():resource(0),surface(0),backing(0),voted(false){}
    } held[2];
    static void tick(OSObject *,IOTimerEventSource *);
    void notifyCompletion(IOReturn);
    bool close();
    bool closeSessions();
    IOReturn validateSwap(const TegraSurfaceAccelerator::Transfer &);
    void acceptSwap(const TegraSurfaceAccelerator::Transfer &);
    bool dropSwapHoldLocked();
    bool releaseHeldLocked();
    void cancelUnsubmittedLocked(IOReturn);
    IOReturn holdConditionalLocked(const TegraSurfaceAccelerator::Transfer &,const TegraSurfaceAccelerator::Blit *);
    IOReturn launchConditionalLocked();
    IOReturn conditionalTransfer(const TegraSurfaceAccelerator::Transfer &,uint32_t &,
        const TegraSurfaceAccelerator::Blit * =0,bool conditional=true);
    IOReturn waitCompletion(unsigned);
    IOReturn transfer(const TegraSurfaceAccelerator::Transfer &);
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual bool start(IOService *);
    virtual IOService *getService() {return getProvider();}
    virtual IOReturn clientClose();
    virtual void stop(IOService *);
    virtual void free();
    virtual IOReturn registerNotificationPort(mach_port_t,UInt32,io_user_reference_t);
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,
        IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
OSDefineMetaClassAndStructors(AppleM2ScalerCSCDriver,IOService)
OSDefineMetaClassAndStructors(Tegra30SurfaceAcceleratorClient,IOUserClient)
namespace {
enum { CompletionPollLimit=1000 };
volatile UInt32 nextSurfaceAcceleratorID=0;
volatile UInt32 nextSurfaceConditionID=0;
uint32_t nativeCopyFlags(const TegraSurfaceAccelerator::Transfer &request) {
    using namespace TegraSurfaceAccelerator;
    // Native options encode symmetric transform at flags>>1; do not forward
    // those bits as our private render flags (where bit2 means target alpha).
    Orientation o;if(!orientation(request.flags,o))return ~0U;
    bool sourceRight,sourceTop;sourceCorner(o,false,false,sourceRight,sourceTop);
    return ((request.flags&UseNearestFilter)?0U:(uint32_t)TegraRender::LinearFilter)|
        (sourceRight?(uint32_t)TegraRender::FlipX:0U)|
        (sourceTop?(uint32_t)TegraRender::FlipY:0U)|
        ((o.quarterTurns&1)?(uint32_t)TegraRender::Transpose:0U);
}
uint32_t allocateSurfaceAcceleratorID() {
    for(;;) {
        const UInt32 previous=nextSurfaceAcceleratorID;
        if(previous==NativeGraphicsIdentity::InstanceMask)return 0;
        if(OSCompareAndSwap(previous,previous+1,&nextSurfaceAcceleratorID))
            return NativeGraphicsIdentity::token(NativeGraphicsIdentity::SurfaceAccelerator,previous+1);
    }
}
uint32_t allocateSurfaceConditionID() {
    for(;;) {
        const UInt32 previous=nextSurfaceConditionID;
        if(previous==0xffffffffU)return 0;
        if(OSCompareAndSwap(previous,previous+1,&nextSurfaceConditionID))return previous+1;
    }
}
bool shape(IOExternalMethodArguments *a,unsigned inputBytes,unsigned outputScalars,unsigned outputBytes=0) {
    return a && !a->asyncWakePort && !a->asyncReferenceCount &&
        !a->structureInputDescriptor && !a->structureOutputDescriptor &&
        !a->scalarInputCount && a->structureInputSize==inputBytes &&
        (!inputBytes || a->structureInput) && a->structureOutputSize==outputBytes &&
        (!outputBytes || a->structureOutput) &&
        a->scalarOutputCount==outputScalars && (!outputScalars || a->scalarOutput);
}
}
IOReturn tegra30_signal_surface_condition(IOAcceleratorES *accelerator,task_t owner,
    uint32_t identifier,uint32_t condition,uint32_t layer) {
    if(!accelerator || !owner || !identifier || !condition)return kIOReturnBadArgument;
    if(layer)return kIOReturnUnsupported;
    // Caller owns provider lock. A list member retains both task and provider,
    // and unregisters before closing sessions or detaching its timer source.
    for(Tegra30SurfaceAcceleratorClient *c=accelerator->surfaceClients;c;c=c->nextSurfaceClient)
        if(c->owner==owner && c->identifier==identifier && c->conditionID==condition &&
           !c->conditionSignaled) {
            IOReturn result=c->timer?c->timer->setTimeoutMS(1):kIOReturnNotReady;
            if(result==kIOReturnSuccess)c->conditionSignaled=true;
            return result;
        }
    return kIOReturnError;
}
IOReturn tegra30_signal_graphics_notification(IOAcceleratorES *accelerator,task_t owner,
    uint32_t identity,uint32_t transaction,uint32_t layer) {
    const uint32_t kind=identity&~NativeGraphicsIdentity::InstanceMask;
    if(kind==NativeGraphicsIdentity::SurfaceAccelerator)
        return tegra30_signal_surface_condition(accelerator,owner,identity,transaction,layer);
    if(kind==NativeGraphicsIdentity::Display)
        return TegraDisplay::postDisplayNotification((uintptr_t)owner,identity,transaction,layer);
    return kIOReturnBadArgument;
}
bool AppleM2ScalerCSCDriver::init(OSDictionary *properties) {
    accelerator=0;identifier=0;
    if(!IOService::init(properties))return false;
    identifier=allocateSurfaceAcceleratorID();return identifier!=0;
}
bool AppleM2ScalerCSCDriver::start(IOService *provider) {
    IOAcceleratorES *p=OSDynamicCast(IOAcceleratorES,provider);
    if(!p || !p->acceleratorReady() || !IOService::start(provider))return false;
    accelerator=p;accelerator->retain();return true;
}
void AppleM2ScalerCSCDriver::free() {
    if(accelerator){accelerator->release();accelerator=0;}
    IOService::free();
}
IOReturn AppleM2ScalerCSCDriver::newUserClient(task_t task,void *security,UInt32 type,
    OSDictionary *properties,IOUserClient **out) {
    if(!out)return kIOReturnBadArgument;*out=0;
    if(type)return kIOReturnUnsupported;
    if(isInactive() || !accelerator || !accelerator->acceleratorReady())return kIOReturnNotReady;
    Tegra30SurfaceAcceleratorClient *client=new Tegra30SurfaceAcceleratorClient;
    if(!client)return kIOReturnNoMemory;
    if(!client->initWithTask(task,security,type,properties)){client->release();return kIOReturnNoMemory;}
    if(!client->attach(this)){client->release();return kIOReturnError;}
    if(!client->start(this)){client->detach(this);client->release();return kIOReturnNotReady;}
    *out=client;return kIOReturnSuccess;
}
bool Tegra30SurfaceAcceleratorClient::initWithTask(task_t task,void *security,UInt32 type,
    OSDictionary *properties) {
    owner=0;accelerator=0;lock=0;shared=context=0;identifier=0;closed=pending=false;
    workRetired=swapPending=swapHold=false;swapDisplay=swapTransaction=swapLayer=0;
    notificationPort=0;completionArgument=pollAttempts=0;callbackPending=timerAttached=false;
    loop=0;timer=0;bzero(completionReference,sizeof(completionReference));
    nextSurfaceClient=0;registered=conditionSignaled=conditionalPending=conditionalSubmitted=false;
    conditionID=conditionalFlags=0;conditionalResult=kIOReturnSuccess;
    useBlit=false;bzero(&blitQuad,sizeof(blitQuad));
    if(!task || type || task!=current_task() ||
       !IOUserClient::initWithTask(task,security,type,properties))return false;
    owner=task;task_reference(owner);lock=IOLockAlloc();if(!lock)return false;
    loop=IOWorkLoop::workLoop();
    timer=IOTimerEventSource::timerEventSource(this,&Tegra30SurfaceAcceleratorClient::tick);
    if(!loop || !timer || loop->addEventSource(timer)!=kIOReturnSuccess)return false;
    timerAttached=true;return true;
}
bool Tegra30SurfaceAcceleratorClient::start(IOService *provider) {
    AppleM2ScalerCSCDriver *service=OSDynamicCast(AppleM2ScalerCSCDriver,provider);
    if(!service || !service->graphicsAccelerator() || !IOUserClient::start(provider))return false;
    accelerator=service->graphicsAccelerator();accelerator->retain();identifier=service->acceleratorID();
    IOLock *sessions=accelerator->graphicsSessionLock();if(!sessions)return false;
    // Private sessions retain the same per-task IOSurface authorization as
    // GLD clients. The native API cannot acquire a surface from its ID alone.
    IOLockLock(sessions);
    IOReturn result=accelerator->openGraphicsSession(owner,TegraGraphics::SharedType,&shared);
    if(result==kIOReturnSuccess)
        result=accelerator->openGraphicsSession(owner,TegraGraphics::GLContextType,&context);
    if(result==kIOReturnSuccess)result=accelerator->connectGraphicsSession(context,shared);
    if(result==kIOReturnSuccess) {
        nextSurfaceClient=accelerator->surfaceClients;accelerator->surfaceClients=this;registered=true;
    }
    IOLockUnlock(sessions);
    if(result!=kIOReturnSuccess){closeSessions();return false;}
    return true;
}
IOReturn Tegra30SurfaceAcceleratorClient::validateSwap(const TegraSurfaceAccelerator::Transfer &request) {
    if(!(request.flags&TegraSurfaceAccelerator::SignalSwap))return kIOReturnSuccess;
    return TegraDisplay::validateDisplayNotification((uintptr_t)owner,
        request.framebuffer,request.swap,request.layer);
}
void Tegra30SurfaceAcceleratorClient::acceptSwap(const TegraSurfaceAccelerator::Transfer &request) {
    useBlit=false;bzero(&blitQuad,sizeof(blitQuad));
    workRetired=false;swapPending=(request.flags&TegraSurfaceAccelerator::SignalSwap)!=0;
    swapDisplay=request.framebuffer;swapTransaction=request.swap;swapLayer=request.layer;
    if(swapPending && !swapHold){retain();swapHold=true;}
}
bool Tegra30SurfaceAcceleratorClient::dropSwapHoldLocked() {
    if(!swapHold || swapPending)return false;
    // A closed endpoint no longer needs frontend sessions. Abandon preserves
    // any quarantined DMA in the provider's independently owned queue.
    if(closed && !closeSessions())return false;
    swapHold=false;return true;
}
bool Tegra30SurfaceAcceleratorClient::closeSessions() {
    if(!accelerator || !accelerator->graphicsSessionLock())return true;
    IOLockLock(accelerator->graphicsSessionLock());
    if(registered) {
        Tegra30SurfaceAcceleratorClient **entry=&accelerator->surfaceClients;
        while(*entry && *entry!=this)entry=&(*entry)->nextSurfaceClient;
        if(*entry==this)*entry=nextSurfaceClient;
        registered=false;nextSurfaceClient=0;
    }
    conditionID=0;conditionSignaled=false;
    // Backend abandon retains all outstanding DMA backing and arms its own
    // completion timer. Closing this connection never cancels live DMA.
    if(context){accelerator->closeGraphicsSession(context);context=0;}
    // This pool belongs solely to this native endpoint. Close it directly,
    // including when provider readiness has been withdrawn: a live queue
    // retains its independent pool reference and resource leases until drain.
    if(shared){accelerator->closeGraphicsSession(shared);shared=0;}
    for(unsigned i=0;i<2;++i)held[i].resource=0;
    // Actual launches already own independent queue pins/votes/pool leases.
    // An unsignaled job has never mapped these frontend pins into an SMMU.
    // Both cases permit dropping this endpoint's separate parked ownership.
    if(!releaseHeldLocked()){IOLockUnlock(accelerator->graphicsSessionLock());return false;}
    pending=conditionalPending=swapPending=false;IOLockUnlock(accelerator->graphicsSessionLock());return true;
}
bool Tegra30SurfaceAcceleratorClient::releaseHeldLocked() {
    // A parked transfer owns private shared-pool resources as well as these
    // unmapped pins. Actual queue launches take independent leases/pins.
    for(unsigned i=0;i<2;++i)if(held[i].resource) {
        if(!shared)return false;
        IOExternalMethodArguments arguments;bzero(&arguments,sizeof(arguments));
        arguments.scalarInput=&held[i].resource;arguments.scalarInputCount=1;
        if(accelerator->graphicsMethod(shared,2,&arguments)!=kIOReturnSuccess)return false;
        held[i].resource=0;
    }
    for(unsigned i=0;i<2;++i)if(held[i].pin.descriptor && !Tegra30SurfaceDMA::unpin(held[i].pin))return false;
    for(unsigned i=0;i<2;++i) {
        if(held[i].voted && !TegraDisplay::releaseSurfaceGPUUse(held[i].surface,held[i].backing))return false;
        held[i].voted=false;held[i].surface=0;held[i].backing=0;
    }
    return true;
}
IOReturn Tegra30SurfaceAcceleratorClient::holdConditionalLocked(const TegraSurfaceAccelerator::Transfer &request,
    const TegraSurfaceAccelerator::Blit *blit) {
    for(unsigned i=0;i<2;++i) {
        const uint32_t surface=i?request.source:request.target;
        if(!Tegra30SurfaceDMA::pinOwnedSurface((uintptr_t)owner,surface,held[i].pin))return kIOReturnBadArgument;
        held[i].surface=surface;held[i].backing=held[i].pin.descriptor;
        IOReturn result=TegraDisplay::retainSurfaceGPUUse(surface,held[i].backing,i==0);
        if(result!=kIOReturnSuccess)return result;
        held[i].voted=true;
        TegraRender::ImportSurface input={TegraRender::Version,surface,
            i?(uint32_t)TegraRender::ImageTexture:(uint32_t)TegraRender::ImageTarget,0};
        TegraRender::ImageResource output={};
        IOExternalMethodArguments arguments;bzero(&arguments,sizeof(arguments));
        arguments.structureInput=&input;arguments.structureInputSize=sizeof(input);
        arguments.structureOutput=&output;arguments.structureOutputSize=sizeof(output);
        result=accelerator->graphicsMethod(shared,TegraRender::ImportSurfaceSelector,&arguments);
        if(result!=kIOReturnSuccess)return result;
        held[i].resource=output.resource;
        if(output.version!=TegraRender::Version || output.surface!=surface ||
           !TegraRender::imageResourceID(output.resource))return kIOReturnError;
    }
    if(blit) {
        if(!TegraSurfaceAccelerator::buildBlitQuad(*blit,held[0].pin.geometry,held[1].pin.geometry,
            held[0].resource,held[1].resource,blitQuad))return kIOReturnBadArgument;
        useBlit=true;
    }
    return kIOReturnSuccess;
}
IOReturn Tegra30SurfaceAcceleratorClient::launchConditionalLocked() {
    // The producer's signal releases a gate. It does not acknowledge its last
    // GPU write. Drain/cache/retire all prior accepted work under provider lock
    // before this copy can observe the source, even across GLD connections.
    IOExternalMethodArguments barrier;bzero(&barrier,sizeof(barrier));
    IOReturn result=accelerator->graphicsMethod(shared,TegraRender::SurfaceBarrierSelector,&barrier);
    if(result!=kIOReturnSuccess)return result;
    TegraRender::ResourceFrame frame={TegraRender::Version,TegraRender::Copy,
        held[0].resource,held[1].resource,0,conditionalFlags,0};
    TegraRender::Receipt receipt={};
    IOExternalMethodArguments arguments;bzero(&arguments,sizeof(arguments));
    arguments.structureInput=useBlit?(const void *)&blitQuad:(const void *)&frame;
    arguments.structureInputSize=useBlit?sizeof(blitQuad):sizeof(frame);
    arguments.structureOutput=&receipt;arguments.structureOutputSize=sizeof(receipt);
    result=accelerator->graphicsMethod(context,useBlit?TegraRender::SubmitImageQuadSelector:
        TegraRender::SubmitResourceFrameSelector,&arguments);
    if(result==kIOReturnSuccess && receipt.version!=TegraRender::Version)return kIOReturnError;
    return result;
}
void Tegra30SurfaceAcceleratorClient::cancelUnsubmittedLocked(IOReturn result) {
    if(!conditionalPending || conditionalSubmitted)return;
    conditionID=0;conditionSignaled=false;conditionalPending=swapPending=false;conditionalResult=result;
    if(releaseHeldLocked())pending=false;
}
IOReturn Tegra30SurfaceAcceleratorClient::waitCompletion(unsigned attempts) {
    if(!accelerator || !context || !attempts)return kIOReturnNotReady;
    IOExternalMethodArguments arguments;bzero(&arguments,sizeof(arguments));
    for(unsigned attempt=0;attempt<attempts;++attempt) {
        IOLockLock(accelerator->graphicsSessionLock());
        IOReturn result=kIOReturnSuccess;
        if(!workRetired) {
            if(conditionalPending && !conditionalSubmitted) {
                result=conditionSignaled?launchConditionalLocked():kIOReturnBusy;
                if(result!=kIOReturnBusy && (uint32_t)result!=TegraRender::Pending) {
                    // Even an ambiguous publication failure consumes this
                    // attempt: retain backing, but never replay its copy.
                    conditionalSubmitted=true;conditionID=0;conditionalResult=result;
                }
            }
            if(result==kIOReturnSuccess)
                result=accelerator->graphicsMethod(context,TegraGraphics::FinishSelector,&arguments);
            if(result==kIOReturnSuccess) {
                if(!releaseHeldLocked())result=kIOReturnError;
                else {workRetired=true;conditionID=0;conditionSignaled=false;}
            }
        }
        if(workRetired) {
            result=conditionalResult;
            if(result==kIOReturnSuccess && swapPending) {
                result=TegraDisplay::postDisplayNotification((uintptr_t)owner,
                    swapDisplay,swapTransaction,swapLayer);
                // Only enqueue delivery may retry here. The copy and its
                // cache/seed/pin retirement have already completed exactly once.
                if(result==kIOReturnNotReady)result=kIOReturnBusy;
            }
            if(result!=kIOReturnBusy && (uint32_t)result!=TegraRender::Pending) {
                pending=conditionalPending=swapPending=false;
                IOLockUnlock(accelerator->graphicsSessionLock());
                if(timer)timer->cancelTimeout();
                // Native M2 releases the display gate before sending its user
                // callback. This acknowledges delivery, not physical scanout.
                notifyCompletion(result);return result;
            }
        } else if(result!=kIOReturnBusy && (uint32_t)result!=TegraRender::Pending) {
            // A failed or uncertain copy must never release the display gate,
            // even if a later observation succeeds in reclaiming its backing.
            conditionalResult=result;swapPending=false;
        }
        IOLockUnlock(accelerator->graphicsSessionLock());
        if((uint32_t)result!=TegraRender::Pending && result!=kIOReturnBusy) {
            notifyCompletion(result);return result;
        }
        if(attempt+1<attempts)IOSleep(1);
    }
    // An observation timeout does not authorize DMA reclamation or a display
    // signal. Async timers may continue observing the same accepted copy.
    return kIOReturnTimeout;
}
IOReturn Tegra30SurfaceAcceleratorClient::conditionalTransfer(const TegraSurfaceAccelerator::Transfer &request,
    uint32_t &token,const TegraSurfaceAccelerator::Blit *blit,bool conditional) {
    if(!TegraSurfaceAccelerator::supported(request))return kIOReturnUnsupported;
    if(pending) {
        IOReturn previous=waitCompletion(1);
        if(previous!=kIOReturnSuccess)return previous==kIOReturnTimeout?kIOReturnBusy:previous;
    }
    IOReturn checked=validateSwap(request);if(checked!=kIOReturnSuccess)return checked;
    IOReturn scheduled=timer?timer->setTimeoutMS(1):kIOReturnNotReady;
    if(scheduled!=kIOReturnSuccess)return scheduled;
    acceptSwap(request);pollAttempts=0;conditionalResult=kIOReturnSuccess;
    IOLockLock(accelerator->graphicsSessionLock());
    pending=true;
    IOReturn result=holdConditionalLocked(request,blit);
    uint32_t allocated=result==kIOReturnSuccess && conditional?allocateSurfaceConditionID():0;
    if(result==kIOReturnSuccess && conditional && !allocated)result=kIOReturnNoResources;
    if(result!=kIOReturnSuccess) {
        swapPending=false;conditionalResult=result;
        if(releaseHeldLocked())pending=false;
        IOLockUnlock(accelerator->graphicsSessionLock());return result;
    }
    conditionalPending=true;conditionalSubmitted=false;conditionSignaled=!conditional;conditionID=allocated;
    conditionalFlags=nativeCopyFlags(request);
    IOLockUnlock(accelerator->graphicsSessionLock());
    token=allocated;
    if(request.callback) {
        bzero(completionReference,sizeof(completionReference));
        setAsyncReference(completionReference,notificationPort,
            (void *)(uintptr_t)(uint32_t)request.callback,(void *)(uintptr_t)(uint32_t)request.refcon);
        completionArgument=(uint32_t)request.callbackArgument;callbackPending=true;
        return kIOReturnSuccess;
    }
    result=waitCompletion(100);
    if(result==kIOReturnTimeout) {
        IOLockLock(accelerator->graphicsSessionLock());
        // A synchronous caller may time out before its gate is released. That
        // never-started copy can be canceled, so a later stale signal cannot
        // overwrite a fallback image after this request has reported failure.
        cancelUnsubmittedLocked(kIOReturnTimeout);
        conditionalResult=kIOReturnTimeout;swapPending=false;
        IOLockUnlock(accelerator->graphicsSessionLock());
    }
    return result;
}
void Tegra30SurfaceAcceleratorClient::notifyCompletion(IOReturn result) {
    if(!callbackPending)return;
    // Original M2 completion uses OSAsyncReference32 and sends exactly one
    // argument: the low UInt32 from request+0x10. It never calls a user PC in
    // kernel context or dereferences the callback/refcon/argument tokens.
    callbackPending=false;
    void *arguments[1]={(void *)(uintptr_t)completionArgument};
    if(!closed && notificationPort)
        sendAsyncResult(completionReference,result,arguments,1);
    // One attempt, including a dead notification port, consumes this callback.
    // A later completion poll or abort cannot dispatch it a second time.
    bzero(completionReference,sizeof(completionReference));completionArgument=0;
}
void Tegra30SurfaceAcceleratorClient::tick(OSObject *owner,IOTimerEventSource *sender) {
    Tegra30SurfaceAcceleratorClient *client=OSDynamicCast(Tegra30SurfaceAcceleratorClient,owner);
    if(!client || !client->lock)return;
    IOLockLock(client->lock);
    if((!client->closed || client->swapHold) && client->pending && sender==client->timer) {
        IOLockLock(client->accelerator->graphicsSessionLock());
        const bool parked=client->conditionalPending && !client->conditionalSubmitted && !client->conditionSignaled;
        IOLockUnlock(client->accelerator->graphicsSessionLock());
        if(parked) {
            // A live conditional endpoint parks until its producer signals.
            // Close cancels never-published work instead of parking forever.
            IOLockUnlock(client->lock);return;
        }
        client->waitCompletion(1);
        if(client->pending) {
            IOReturn scheduled=kIOReturnTimeout;
            if(++client->pollAttempts<CompletionPollLimit)scheduled=sender->setTimeoutMS(1);
            if(scheduled!=kIOReturnSuccess) {
                IOLockLock(client->accelerator->graphicsSessionLock());
                client->cancelUnsubmittedLocked(scheduled);
                client->conditionalResult=scheduled;client->swapPending=false;
                if(client->workRetired)client->pending=client->conditionalPending=false;
                IOLockUnlock(client->accelerator->graphicsSessionLock());
                client->notifyCompletion(scheduled);
            }
        }
    }
    const bool drop=client->dropSwapHoldLocked();
    IOLockUnlock(client->lock);
    // A last job retain can free this endpoint and remove its event source.
    // Never touch either client or sender after releasing it.
    if(drop)client->release();
}
IOReturn Tegra30SurfaceAcceleratorClient::registerNotificationPort(mach_port_t port,UInt32 type,
    io_user_reference_t) {
    IOReturn result=kIOReturnNotPermitted;
    if(current_task()==owner && !type && lock) {
        IOLockLock(lock);
        result=closed?kIOReturnNotReady:pending?kIOReturnBusy:kIOReturnSuccess;
        if(result==kIOReturnSuccess) {
            if(notificationPort)releaseNotificationPort(notificationPort);
            notificationPort=port;port=0;
        }
        IOLockUnlock(lock);
    }else if(current_task()==owner && type)result=kIOReturnUnsupported;
    // Each registerNotificationPort call owns one send right, including a
    // rejected replacement while an accepted asynchronous transfer is active.
    if(port)releaseNotificationPort(port);return result;
}
IOReturn Tegra30SurfaceAcceleratorClient::transfer(const TegraSurfaceAccelerator::Transfer &request) {
    if(!TegraSurfaceAccelerator::supported(request))return kIOReturnUnsupported;
    if(pending) {
        IOReturn previous=waitCompletion(1);
        if(previous!=kIOReturnSuccess)return previous==kIOReturnTimeout?kIOReturnBusy:previous;
    }
    IOReturn checked=validateSwap(request);if(checked!=kIOReturnSuccess)return checked;
    // Schedule before publication. If the notification workloop cannot be
    // armed, no asynchronous copy has been accepted and no DMA may launch.
    IOReturn scheduled=timer?timer->setTimeoutMS(1):kIOReturnNotReady;
    if(scheduled!=kIOReturnSuccess)return scheduled;
    acceptSwap(request);pollAttempts=0;
    conditionalResult=kIOReturnSuccess;
    bzero(completionReference,sizeof(completionReference));completionArgument=0;
    TegraRender::Frame frame={TegraRender::Version,TegraRender::Copy,request.target,request.source,0,
        nativeCopyFlags(request),{0,0}};
    TegraRender::Receipt receipt={};
    IOExternalMethodArguments arguments;bzero(&arguments,sizeof(arguments));
    arguments.structureInput=&frame;arguments.structureInputSize=sizeof(frame);
    arguments.structureOutput=&receipt;arguments.structureOutputSize=sizeof(receipt);
    IOLockLock(accelerator->graphicsSessionLock());
    // A failed publication can leave a quarantined queue even without a
    // receipt. Keep the pending observation until the backend proves idle.
    pending=true;
    IOReturn result=accelerator->graphicsMethod(context,TegraRender::SubmitFrameSelector,&arguments);
    if(result==kIOReturnSuccess && receipt.version!=TegraRender::Version)result=kIOReturnError;
    if(result!=kIOReturnSuccess){conditionalResult=result;swapPending=false;}
    IOLockUnlock(accelerator->graphicsSessionLock());
    if(result!=kIOReturnSuccess)return result;
    if(request.callback) {
        // Native M2 also permits a zero notification port: the callback token
        // still selects asynchronous submission, with no completion message.
        // Queue observation/retirement must continue for that case as well.
        setAsyncReference(completionReference,notificationPort,
            (void *)(uintptr_t)(uint32_t)request.callback,(void *)(uintptr_t)(uint32_t)request.refcon);
        completionArgument=(uint32_t)request.callbackArgument;callbackPending=true;
        // Success here acknowledges accepted GPU work. The native completion
        // message acknowledges its result only after real queue retirement.
        return kIOReturnSuccess;
    }
    // forceMaxSpeed is an optional scheduling hint, not permission to alter
    // clock ownership. Both settings use the provider's established clocks.
    result=waitCompletion(100);
    if(result==kIOReturnTimeout) {
        IOLockLock(accelerator->graphicsSessionLock());
        // The synchronous API has now reported failure. A later retirement
        // must reclaim DMA without displaying this request as a late success.
        conditionalResult=result;swapPending=false;
        IOLockUnlock(accelerator->graphicsSessionLock());
    }
    return result;
}
IOReturn Tegra30SurfaceAcceleratorClient::externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *,OSObject *,void *) {
    if(current_task()!=owner)return kIOReturnNotPermitted;
    using namespace TegraSurfaceAccelerator;
    const bool transferShape=selector==TransferSelector && shape(arguments,TransferBytes,0);
    const bool idShape=selector==GetIDSelector && shape(arguments,0,1);
    const bool abortShape=selector==AbortTransfersSelector && shape(arguments,0,0);
    const bool conditionalShape=selector==ConditionalTransferSelector && shape(arguments,TransferBytes,0,4);
    const bool blitShape=selector==BlitSelector && shape(arguments,BlitBytes,0);
    const bool conditionalBlitShape=selector==ConditionalBlitSelector && shape(arguments,BlitBytes,0,4);
    const bool signalShape=selector==ConditionSignalSelector && shape(arguments,4,0);
    if(!transferShape && !idShape && !abortShape && !conditionalShape && !signalShape && !blitShape && !conditionalBlitShape)
        return selector==TransferSelector || selector==GetIDSelector || selector==AbortTransfersSelector ||
            selector==ConditionalTransferSelector || selector==ConditionSignalSelector ||
            selector==BlitSelector || selector==ConditionalBlitSelector?
            kIOReturnBadArgument:kIOReturnUnsupported;
    IOLockLock(lock);IOReturn result=kIOReturnNotReady;
    if(!closed && accelerator && accelerator->acceleratorReady() && context && shared) {
        if(idShape){arguments->scalarOutput[0]=identifier;result=kIOReturnSuccess;}
        else if(transferShape || conditionalShape || blitShape || conditionalBlitShape) {
            Transfer request;Blit blit;
            if(blitShape || conditionalBlitShape) {
                memcpy(&blit,arguments->structureInput,sizeof(blit));request=transferRequest(blit);
            }else memcpy(&request,arguments->structureInput,sizeof(request));
            if(transferShape)result=transfer(request);
            else {
                uint32_t token=0;result=conditionalTransfer(request,token,
                    (blitShape || conditionalBlitShape)?&blit:0,!blitShape);
                // Original conditional wrapper copies the four-byte token
                // even when the synchronous completion result is an error.
                if(token && !blitShape){memcpy(arguments->structureOutput,&token,4);arguments->structureOutputSize=4;}
            }
        }else if(signalShape) {
            uint32_t condition;memcpy(&condition,arguments->structureInput,4);
            IOLockLock(accelerator->graphicsSessionLock());
            result=tegra30_signal_surface_condition(accelerator,owner,identifier,condition,0);
            IOLockUnlock(accelerator->graphicsSessionLock());
        }else {
            IOLockLock(accelerator->graphicsSessionLock());
            if(conditionalPending && !conditionalSubmitted) {
                // Cancel only parked/ready work that has not attempted DMA.
                // A published or ambiguously failed launch remains pending.
                conditionID=0;conditionSignaled=false;conditionalSubmitted=true;
                conditionalResult=kIOReturnAborted;
            }
            IOLockUnlock(accelerator->graphicsSessionLock());
            result=pending?waitCompletion(1):kIOReturnSuccess;
            if(result==kIOReturnTimeout)result=kIOReturnBusy;
            if(result==kIOReturnAborted && !pending)result=kIOReturnSuccess;
        }
    }
    const bool drop=dropSwapHoldLocked();
    IOLockUnlock(lock);if(drop)release();return result;
}
bool Tegra30SurfaceAcceleratorClient::close() {
    if(lock)IOLockLock(lock);
    closed=true;callbackPending=false;
    bzero(completionReference,sizeof(completionReference));completionArgument=0;
    if(notificationPort){releaseNotificationPort(notificationPort);notificationPort=0;}
    if(swapHold && swapPending) {
        IOLockLock(accelerator->graphicsSessionLock());
        cancelUnsubmittedLocked(kIOReturnAborted);
        IOLockUnlock(accelerator->graphicsSessionLock());
        if(swapPending) {
            IOReturn scheduled=timer?timer->setTimeoutMS(1):kIOReturnNotReady;
            if(scheduled!=kIOReturnSuccess){swapPending=false;conditionalResult=scheduled;}
        }
    }
    // Published WithSwap jobs retain their sessions and timer until the display
    // notification is delivered or fails. No user callback survives close.
    bool released=true;
    if(!swapPending) {
        if(timer)timer->cancelTimeout();
        released=closeSessions();
    }
    const bool drop=released && dropSwapHoldLocked();
    if(lock)IOLockUnlock(lock);
    if(drop)release();return released;
}
IOReturn Tegra30SurfaceAcceleratorClient::clientClose() {
    retain();close();terminate();release();return kIOReturnSuccess;
}
void Tegra30SurfaceAcceleratorClient::stop(IOService *provider) {
    retain();close();IOUserClient::stop(provider);release();
}
void Tegra30SurfaceAcceleratorClient::free() {
    if(!close()) {
        // Preserve exact parked ownership if an internal unpin/use-count
        // invariant fails. Freeing this record would lose its cleanup handles.
        IOLog("[tegra-graphics] retaining native scaler client after incomplete cleanup\n");return;
    }
    // A callback holds the workloop gate before taking lock. Detach its event
    // source only after releasing lock, so free cannot invert those gates.
    if(timerAttached && loop && timer)loop->removeEventSource(timer);
    timerAttached=false;
    if(timer){timer->release();timer=0;}
    if(loop){loop->release();loop=0;}
    if(accelerator){accelerator->release();accelerator=0;}
    if(lock)IOLockFree(lock);if(owner)task_deallocate(owner);
    IOUserClient::free();
}
bool tegra30_register_surface_accelerator(IOAcceleratorES *accelerator) {
    if(!accelerator || !accelerator->acceleratorReady())return false;
    AppleM2ScalerCSCDriver *service=new AppleM2ScalerCSCDriver;
    if(!service || !service->init()){if(service)service->release();return false;}
    if(!service->attach(accelerator)){service->release();return false;}
    if(!service->start(accelerator)){service->detach(accelerator);service->release();return false;}
    service->setName("AppleM2ScalerCSCDriver");
    service->setProperty("Tegra30Backend","native IOSurfaceAccelerator / GR3D copy");
    service->registerService();service->release();return true;
}
