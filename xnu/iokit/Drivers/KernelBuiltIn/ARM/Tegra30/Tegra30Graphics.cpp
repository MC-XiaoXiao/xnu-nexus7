/* SPDX-License-Identifier: BSD-2-Clause
 * 10B329 IOAccelerator device frontend. No GPU emulation and no automatic
 * publication: a concrete GR3D provider must implement readiness/config/fence.
 * Shared/context endpoints delegate to the concrete backend session domain.
 */
#include "Tegra30Graphics.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include "Tegra30GraphicsRequest.h"
#include "Tegra30RenderABI.h"
#include "Tegra30ProgramInput.h"
#if TEGRA30_PROGRAM_CATALOG
#include "Tegra30ProgramCatalog.h"
#endif
#if TEGRA30_PROGRAM_BATCH
#include "Tegra30ProgramBatchInput.h"
#endif
extern "C" {
extern void task_reference(task_t);
extern void task_deallocate(task_t);
}
using namespace TegraGraphics;
OSDefineMetaClassAndAbstractStructors(IOAcceleratorES,IOService)
bool IOAcceleratorES::init(OSDictionary *properties) {
    sessionLock=0;surfaceClients=0;if(!IOService::init(properties))return false;
    sessionLock=IOLockAlloc();return sessionLock!=0;
}
void IOAcceleratorES::free() {
    if(sessionLock)IOLockFree(sessionLock);IOService::free();
}
namespace {
bool shape(IOExternalMethodArguments *a,unsigned scalarsOut,unsigned bytesOut) {
    return a && !a->structureInputDescriptor && !a->structureOutputDescriptor &&
        a->scalarInputCount==0 && a->structureInputSize==0 &&
        a->scalarOutputCount==scalarsOut && (!scalarsOut || a->scalarOutput) &&
        a->structureOutputSize==bytesOut && (!bytesOut || a->structureOutput);
}
}
class Tegra30GraphicsDeviceClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30GraphicsDeviceClient)
    task_t owner;
    IOAcceleratorES *accelerator;
    IOLock *lock;
    IOBufferMemoryDescriptor *counters,*events;
    IOMemoryMap *counterMap,*eventMap;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    bool closed;
    static void tick(OSObject *,IOTimerEventSource *);
    IOReturn info(IOExternalMethodArguments *);
    void unmap();
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual bool start(IOService *);
    virtual IOService *getService() { return getProvider(); }
    virtual IOReturn clientClose();
    virtual void free();
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,
        IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
OSDefineMetaClassAndStructors(Tegra30GraphicsDeviceClient,IOUserClient)
bool Tegra30GraphicsDeviceClient::initWithTask(task_t t,void *security,UInt32 type,OSDictionary *p) {
    owner=0;accelerator=0;lock=0;counters=events=0;counterMap=eventMap=0;
    loop=0;timer=0;closed=false;
    if(!t || type!=DeviceType || !IOUserClient::initWithTask(t,security,type,p))return false;
    task_reference(t);owner=t;
    lock=IOLockAlloc();if(!lock)return false;
    counters=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut|kIOMemoryKernelUserShared,4096,4096);
    events=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut|kIOMemoryKernelUserShared,4096,4096);
    if(!counters || !events || !counters->getBytesNoCopy() || !events->getBytesNoCopy())return false;
    bzero(counters->getBytesNoCopy(),4096);bzero(events->getBytesNoCopy(),4096);
    loop=IOWorkLoop::workLoop();
    timer=IOTimerEventSource::timerEventSource(this,&Tegra30GraphicsDeviceClient::tick);
    return loop && timer && loop->addEventSource(timer)==kIOReturnSuccess;
}
bool Tegra30GraphicsDeviceClient::start(IOService *p) {
    accelerator=OSDynamicCast(IOAcceleratorES,p);
    if(!accelerator || !accelerator->acceleratorReady() || !IOUserClient::start(p))return false;
    timer->setTimeoutUS(1000);return true;
}
void Tegra30GraphicsDeviceClient::tick(OSObject *object,IOTimerEventSource *sender) {
    Tegra30GraphicsDeviceClient *c=OSDynamicCast(Tegra30GraphicsDeviceClient,object);if(!c)return;
    IOLockLock(c->lock);
    if(!c->closed && c->accelerator->acceleratorReady()) {
        *(volatile uint32_t *)c->counters->getBytesNoCopy()=c->accelerator->completedCounter(c->owner);
        OSSynchronizeIO();sender->setTimeoutUS(1000);
    }
    IOLockUnlock(c->lock);
}
void Tegra30GraphicsDeviceClient::unmap() {
    if(counterMap)counterMap->release();if(eventMap)eventMap->release();
    counterMap=eventMap=0;
}
IOReturn Tegra30GraphicsDeviceClient::clientClose() {
    IOLockLock(lock);closed=true;if(timer)timer->cancelTimeout();unmap();IOLockUnlock(lock);
    terminate();return kIOReturnSuccess;
}
void Tegra30GraphicsDeviceClient::free() {
    if(timer)timer->cancelTimeout();
    if(loop && timer)loop->removeEventSource(timer);
    if(timer)timer->release();if(loop)loop->release();
    unmap();
    if(counters)counters->release();if(events)events->release();
    if(lock)IOLockFree(lock);if(owner)task_deallocate(owner);
    IOUserClient::free();
}
IOReturn Tegra30GraphicsDeviceClient::info(IOExternalMethodArguments *a) {
    if(!counterMap || !eventMap) {
        unmap();
        counterMap=counters->createMappingInTask(owner,0,kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        eventMap=events->createMappingInTask(owner,0,kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        if(!counterMap || !eventMap){unmap();return kIOReturnNoMemory;}
    }
    uint64_t cv=counterMap->getAddress(),ev=eventMap->getAddress();
    DeviceInfo wire;
    if(cv>0xffffffffULL || ev>0xffffffffULL || !singleCounterInfo(wire,(uint32_t)cv,(uint32_t)ev)) {
        unmap();return kIOReturnNoMemory;
    }
    uint32_t privateBytes=accelerator->resourcePrivateBytes(owner);
    if(privateBytes>MaxResourcePrivateBytes)return kIOReturnUnsupported;
    wire.resourcePrivateBytes=privateBytes;
    *(volatile uint32_t *)counters->getBytesNoCopy()=accelerator->completedCounter(owner);
    OSSynchronizeIO();memcpy(a->structureOutput,&wire,sizeof(wire));return kIOReturnSuccess;
}
IOReturn Tegra30GraphicsDeviceClient::externalMethod(uint32_t sel,IOExternalMethodArguments *a,
    IOExternalMethodDispatch *,OSObject *,void *) {
    if(!a || a->structureInputDescriptor || a->structureOutputDescriptor)return kIOReturnBadArgument;
    IOLockLock(lock);IOReturn result=kIOReturnUnsupported;
    if(closed || !accelerator || !accelerator->acceleratorReady())result=kIOReturnNotReady;
    else if(sel==DeviceInfoSelector) {
        result=shape(a,0,DeviceInfoBytes)?info(a):kIOReturnBadArgument;
    } else if(sel==DeviceConfigSelector) {
        result=shape(a,DeviceConfigCount,0)?accelerator->deviceConfiguration(owner,a->scalarOutput):kIOReturnBadArgument;
    } else if(sel==DeviceNameSelector) {
        if(!shape(a,0,DeviceNameBytes))result=kIOReturnBadArgument;
        else {
            char name[DeviceNameBytes]={0};const char text[]="Tegra30 GR3D";
            memcpy(name,text,sizeof(text));memcpy(a->structureOutput,name,sizeof(name));result=kIOReturnSuccess;
        }
    }
    IOLockUnlock(lock);return result;
}
// Shared/context session frontend. The backend supplies actual resource and
// GPU fence pages, never a placeholder that would satisfy GLES initialization.
class Tegra30GraphicsSessionClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30GraphicsSessionClient)
    task_t owner;
    IOAcceleratorES *accelerator;
    uint32_t clientType;
    void *session;
    bool closed;
    // One provider-wide lock prevents shared-close/connect racing. Keeping it
    // in the shared client also makes context->shared lifetime explicit.
    IOLock *sessionLock;
    Tegra30GraphicsSessionClient *sharedClient;
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual bool start(IOService *);
    virtual IOService *getService() { return getProvider(); }
    virtual IOReturn clientClose();
    virtual void free();
    virtual IOReturn connectClient(IOUserClient *);
    virtual IOReturn clientMemoryForType(UInt32,IOOptionBits *,IOMemoryDescriptor **);
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,
        IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
OSDefineMetaClassAndStructors(Tegra30GraphicsSessionClient,IOUserClient)
bool Tegra30GraphicsSessionClient::initWithTask(task_t t,void *security,UInt32 type,OSDictionary *p) {
    owner=0;accelerator=0;sessionLock=0;session=0;closed=false;sharedClient=0;clientType=type;
    if(!t || (type!=GLContextType && type!=SharedType) ||
       !IOUserClient::initWithTask(t,security,type,p))return false;
    task_reference(t);owner=t;return true;
}
bool Tegra30GraphicsSessionClient::start(IOService *p) {
    accelerator=OSDynamicCast(IOAcceleratorES,p);
    if(!accelerator || !IOUserClient::start(p))return false;
    sessionLock=accelerator->graphicsSessionLock();if(!sessionLock)return false;
    IOLockLock(sessionLock);
    IOReturn result=accelerator->acceleratorReady()?
        accelerator->openGraphicsSession(owner,clientType,&session):kIOReturnNotReady;
    if(result!=kIOReturnSuccess && session){accelerator->closeGraphicsSession(session);session=0;}
    IOLockUnlock(sessionLock);return result==kIOReturnSuccess && session;
}
IOReturn Tegra30GraphicsSessionClient::clientClose() {
    IOLockLock(sessionLock);closed=true;IOLockUnlock(sessionLock);
    // Session stays alive until free: retained contexts and mappings may still
    // reference shared resources. Operations on a closed endpoint are rejected.
    terminate();return kIOReturnSuccess;
}
void Tegra30GraphicsSessionClient::free() {
    if(sessionLock) {
        IOLockLock(sessionLock);
        if(session && accelerator)accelerator->closeGraphicsSession(session);
        session=0;IOLockUnlock(sessionLock);
    }
    if(sharedClient)sharedClient->release();if(owner)task_deallocate(owner);
    IOUserClient::free();
}
IOReturn Tegra30GraphicsSessionClient::connectClient(IOUserClient *other) {
    Tegra30GraphicsSessionClient *shared=OSDynamicCast(Tegra30GraphicsSessionClient,other);
    if(!shared || shared==this || accelerator!=shared->accelerator ||
       owner!=shared->owner || clientType!=GLContextType ||
       shared->clientType!=SharedType)return kIOReturnBadArgument;
    IOLockLock(sessionLock);IOReturn result=kIOReturnBadArgument;
    if(closed || shared->closed || !session || !shared->session)result=kIOReturnNotReady;
    else if(clientType==GLContextType && shared->clientType==SharedType &&
            owner==shared->owner && accelerator==shared->accelerator) {
        if(sharedClient)result=sharedClient==shared?kIOReturnSuccess:kIOReturnBusy;
        else {
            result=accelerator->connectGraphicsSession(session,shared->session);
            if(result==kIOReturnSuccess){shared->retain();sharedClient=shared;}
        }
    }
    IOLockUnlock(sessionLock);return result;
}
IOReturn Tegra30GraphicsSessionClient::clientMemoryForType(UInt32 type,IOOptionBits *options,
    IOMemoryDescriptor **memory) {
    if(!options || !memory)return kIOReturnBadArgument;*memory=0;
    IOLockLock(sessionLock);IOReturn result=kIOReturnNotReady;
    if(!closed && session && accelerator->acceleratorReady()) {
        if(clientType!=GLContextType || type>FenceReadbackMemory)result=kIOReturnUnsupported;
        else if(!sharedClient || sharedClient->closed)result=kIOReturnNotReady;
        else result=accelerator->graphicsMemory(session,type,options,memory);
    }
    if(result!=kIOReturnSuccess && *memory){(*memory)->release();*memory=0;}
    if(result==kIOReturnSuccess && !*memory)result=kIOReturnNoMemory;
    IOLockUnlock(sessionLock);return result;
}
IOReturn Tegra30GraphicsSessionClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,
    IOExternalMethodDispatch *,OSObject *,void *) {
    const bool program=clientType==GLContextType &&
        (selector==TegraRender::SubmitProgramSelector || selector==TegraRender::EnqueueProgramSelector);
#if TEGRA30_PROGRAM_CATALOG
    const bool registration=clientType==GLContextType && selector==TegraRender::RegisterProgramSelector;
#else
    const bool registration=false;
#endif
#if TEGRA30_PROGRAM_BATCH
    const bool batch=clientType==GLContextType &&
        (selector==TegraRender::SubmitProgramBatchSelector || selector==TegraRender::EnqueueProgramBatchSelector
#if TEGRA30_PROGRAM_CATALOG
         || selector==TegraRender::EnqueueRegisteredBatchSelector
#endif
        );
#else
    const bool batch=false;
#endif
    if(!a || (a->structureInputDescriptor && !program && !batch && !registration) || a->structureOutputDescriptor ||
       (a->scalarInputCount && !a->scalarInput) ||
       (a->scalarOutputCount && !a->scalarOutput) ||
       (a->structureInputSize && !a->structureInput) ||
       (a->structureOutputSize && !a->structureOutput))return kIOReturnBadArgument;
    if(program && (a->scalarInputCount || a->scalarOutputCount ||
       a->structureOutputSize!=sizeof(TegraRender::Receipt) ||
       !TegraRender::programInputShape(a->structureInput,a->structureInputSize,a->structureInputDescriptor)))
        return kIOReturnBadArgument;
#if TEGRA30_PROGRAM_CATALOG
    if(registration && (a->scalarInputCount || a->scalarOutputCount ||
       a->structureOutputSize!=sizeof(TegraRender::ProgramCodeReceipt) ||
       !TegraRender::programInputShape(a->structureInput,a->structureInputSize,a->structureInputDescriptor)))
        return kIOReturnBadArgument;
#endif
#if TEGRA30_PROGRAM_BATCH
    if(batch && (a->scalarInputCount || a->scalarOutputCount ||
       a->structureOutputSize!=sizeof(TegraRender::Receipt) ||
       !TegraRender::programBatchInputShape(a->structureInput,a->structureInputSize,a->structureInputDescriptor,
#if TEGRA30_PROGRAM_CATALOG
            selector==TegraRender::EnqueueRegisteredBatchSelector
#else
            false
#endif
            )))
        return kIOReturnBadArgument;
#endif
    if(clientType==GLContextType && selector==FinishSelector &&
       (a->scalarInputCount || a->scalarOutputCount ||
        a->structureInputSize || a->structureOutputSize))return kIOReturnBadArgument;
    if(clientType==GLContextType && selector==SubmitSelector &&
       (a->scalarInputCount || a->scalarOutputCount ||
        a->structureInputSize!=SubmitBytes || a->structureOutputSize<16))return kIOReturnBadArgument;
    if(clientType==GLContextType && selector==SubmitSelector) {
        SubmitRequest request;memcpy(&request,a->structureInput,sizeof(request));
        if(!TegraGraphicsRequest::validateSubmit(request,16*1024*1024U))return kIOReturnBadArgument;
    }
    if(clientType==GLContextType && selector==RequestDataBufferSelector &&
       (a->scalarInputCount || a->scalarOutputCount ||
        a->structureInputSize!=sizeof(RequestDataBuffer) ||
        a->structureOutputSize<DataBufferRecordBytes))return kIOReturnBadArgument;
    if(clientType==GLContextType && selector==RequestDataBufferSelector) {
        RequestDataBuffer request;memcpy(&request,a->structureInput,sizeof(request));
        TegraGraphicsRequest::Validated validated;
        if(!TegraGraphicsRequest::validate(request,validated))return kIOReturnBadArgument;
    }
    if(clientType==GLContextType && selector==TegraRender::SubmitFrameSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraRender::Frame) ||
           a->structureOutputSize!=sizeof(TegraRender::Receipt))return kIOReturnBadArgument;
        TegraRender::Frame frame;memcpy(&frame,a->structureInput,sizeof(frame));
        if(!TegraRender::validate(frame))return kIOReturnBadArgument;
    }
    if(clientType==GLContextType && selector==TegraRender::SubmitResourceFrameSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraRender::ResourceFrame) ||
           a->structureOutputSize!=sizeof(TegraRender::Receipt))return kIOReturnBadArgument;
        TegraRender::ResourceFrame frame;memcpy(&frame,a->structureInput,sizeof(frame));
        if(!TegraRender::validate(frame))return kIOReturnBadArgument;
    }
    if(clientType==SharedType && selector==TegraAttachment::AllocateSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraAttachment::Allocate) ||
           a->structureOutputSize!=sizeof(TegraRender::ImageResource))return kIOReturnBadArgument;
        TegraAttachment::Allocate request;memcpy(&request,a->structureInput,sizeof(request));
        if(!TegraAttachment::validate(request))return kIOReturnBadArgument;
    }
    if(clientType==SharedType && selector==TegraAttachment::ClearSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraAttachment::Clear) || a->structureOutputSize)return kIOReturnBadArgument;
        TegraAttachment::Clear request;memcpy(&request,a->structureInput,sizeof(request));
        if(!TegraAttachment::validate(request))return kIOReturnBadArgument;
    }
    if(clientType==SharedType && selector==TegraRender::ImportSurfaceSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraRender::ImportSurface) ||
           a->structureOutputSize!=sizeof(TegraRender::ImageResource))return kIOReturnBadArgument;
        TegraRender::ImportSurface request;memcpy(&request,a->structureInput,sizeof(request));
        if(!TegraRender::validate(request))return kIOReturnBadArgument;
    }
    if(clientType==GLContextType && selector==TegraRender::SubmitImageQuadSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraRender::ImageQuad) ||
           a->structureOutputSize!=sizeof(TegraRender::Receipt))return kIOReturnBadArgument;
        TegraRender::ImageQuad quad;memcpy(&quad,a->structureInput,sizeof(quad));
        if(!TegraRender::validate(quad))return kIOReturnBadArgument;
    }
    if(clientType==GLContextType && selector==TegraRender::SubmitImageCompositeSelector) {
        if(a->scalarInputCount || a->scalarOutputCount ||
           a->structureInputSize!=sizeof(TegraRender::ImageComposite) ||
           a->structureOutputSize!=sizeof(TegraRender::Receipt))return kIOReturnBadArgument;
        TegraRender::ImageComposite quad;memcpy(&quad,a->structureInput,sizeof(quad));
        if(!TegraRender::validate(quad))return kIOReturnBadArgument;
    }
    IOLockLock(sessionLock);IOReturn result=kIOReturnNotReady;
    if(!closed && session && accelerator->acceleratorReady() &&
       (clientType==SharedType || (sharedClient && !sharedClient->closed)))
        result=accelerator->graphicsMethod(session,selector,a);
    IOLockUnlock(sessionLock);return result;
}
IOReturn IOAcceleratorES::newUserClient(task_t task,void *security,UInt32 type,
    OSDictionary *properties,IOUserClient **out) {
    if(!out)return kIOReturnBadArgument;*out=0;
    if(!acceleratorReady())return kIOReturnNotReady;
    if(type!=DeviceType && type!=SharedType && type!=GLContextType)return kIOReturnUnsupported;
    if(!graphicsSessionLock())return kIOReturnNotReady;
    IOUserClient *client=type==DeviceType?(IOUserClient *)new Tegra30GraphicsDeviceClient:
        (IOUserClient *)new Tegra30GraphicsSessionClient;
    if(!client)return kIOReturnNoMemory;
    if(!client->initWithTask(task,security,type,properties)){client->release();return kIOReturnNoMemory;}
    if(!client->attach(this)){client->release();return kIOReturnError;}
    if(!client->start(this)){client->detach(this);client->release();return kIOReturnNotReady;}
    *out=client;return kIOReturnSuccess;
}
