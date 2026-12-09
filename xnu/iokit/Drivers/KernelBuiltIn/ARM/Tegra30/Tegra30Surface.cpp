/* SPDX-License-Identifier: BSD-2-Clause
 * iOS6 IOCoreSurfaceRoot user-client and owned linear pixel registry.
 * Kept independent of panel/DC registers and GPU command submission.
 */
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
#include "Tegra30Surface.h"
#if TEGRA30_SURFACE_ROW_COPY
#include "Tegra30SurfaceRowCopy.h"
#endif
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
#include "Tegra30SurfaceProfile.h"
#endif
#if TEGRA30_SURFACE_RECLAIM
#include "Tegra30SurfaceReclaim.h"
#endif
#include "Tegra30SurfaceABI.h"
#include "Tegra30SurfaceValues.h"
#include "Tegra30SurfacePurge.h"
#include "Tegra30TextureLayout.h"
#if TEGRA30_LCD_DIRECT_SCANOUT
#include "Tegra30DisplayLease.h"
#endif
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <libkern/c++/OSUnserialize.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/OSAtomic.h>
using namespace TegraDisplay;
namespace TegraDisplay {
SurfaceState surfaceState;
static IOReturn refreshClientMirror(Surface &s) {
    if(!s.clientMirror)return kIOReturnSuccess;
    if(!s.clientMemory || !s.clientPrepared || !s.clientMap || !s.clientMap->getAddress())return kIOReturnNotReady;
    IOReturn result=s.clientMemory->performOperation(kIOMemoryIncoherentIOFlush,0,s.clientGeometry.bytes);
    if(result!=kIOReturnSuccess)return result;
    memcpy(s.clientMirror->getBytesNoCopy(),(const void *)s.clientMap->getAddress(),s.clientGeometry.bytes);
    return s.clientMirror->performOperation(kIOMemoryIncoherentIOFlush,0,s.clientGeometry.bytes);
}
IOReturn publishSurfaceCPUStores(Surface &s,bool fromMirror) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::PublishCPU,s.id,s.g.bytes,fromMirror?2U:0U);
#endif
    s.gpuCacheInvalid=false;
    s.clientSnapshotValid=false;
    if(s.clientMemory && s.clientDirection!=kIODirectionInOut)return kIOReturnNotPermitted;
    if(fromMirror) {
        if(!s.clientMemory || !s.clientMirror || !s.clientMap)return kIOReturnNotReady;
        IOReturn result=s.clientMirror->performOperation(kIOMemoryIncoherentIOFlush,0,s.clientGeometry.bytes);
        if(result!=kIOReturnSuccess)return result;
        memcpy((void *)s.clientMap->getAddress(),s.clientMirror->getBytesNoCopy(),s.clientGeometry.bytes);
    }
    IOMemoryDescriptor *memory=s.clientMemory?s.clientMemory:s.pixels;
    const uint32_t bytes=s.clientMemory?s.clientGeometry.bytes:s.g.bytes;
    IOReturn result=memory?memory->performOperation(kIOMemoryIncoherentIOStore,0,bytes):kIOReturnNotReady;
    return result==kIOReturnSuccess && s.clientMirror?refreshClientMirror(s):result;
}
IOReturn refreshSurfaceBacking(Surface &s) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::Refresh,s.id,s.g.bytes,s.clientMemory?1U:0U);
#endif
    // Completion exposes the fence without repeatedly traversing the entire
    // render target. Invalidate at the actual CPU boundary instead, including
    // speculative clean lines filled while the GPU owned the backing.
    if(s.gpuCacheInvalid) {
        IOReturn result=s.pixels->performOperation(kIOMemoryIncoherentIOFlush,0,s.g.bytes);
        if(result!=kIOReturnSuccess){s.cpuQuarantined=true;return result;}
        s.gpuCacheInvalid=false;
    }
    if(!s.clientMemory)return kIOReturnSuccess;
    if(s.cpuQuarantined || !s.clientPrepared || !s.clientMap || !s.clientMap->getAddress())return kIOReturnNotReady;
    IOReturn result=s.clientMemory->performOperation(kIOMemoryIncoherentIOFlush,0,s.clientGeometry.bytes);
    if(result!=kIOReturnSuccess){s.cpuQuarantined=true;return result;}
    uint8_t *out=(uint8_t *)s.pixels->getBytesNoCopy();
    const uint8_t *in=(const uint8_t *)s.clientMap->getAddress();
    const uint32_t row=s.g.width*s.g.elementBytes;
    // Padding belongs to the driver, never to bytes beyond the caller range.
#if TEGRA30_SURFACE_ROW_COPY
    if(s.clientGeometry.elementBytes==s.g.elementBytes) {
        if(!TegraSurfaceRowCopy::copy(out,s.g.bytes,s.g.row,in,s.clientGeometry.bytes,
                                    s.clientGeometry.row,row,s.g.height))return kIOReturnBadArgument;
    }else {
#endif
    bzero(out,s.g.bytes);
    for(uint32_t y=0;y<s.g.height;++y) {
        if(s.clientGeometry.elementBytes==s.g.elementBytes)memcpy(out+y*s.g.row,in+y*s.clientGeometry.row,row);
        else for(uint32_t x=0;x<s.g.width;++x)for(unsigned lane=0;lane<4;++lane)
            out[y*s.g.row+4*x+lane]=(uint8_t)TegraColor::component(
                in+y*s.clientGeometry.row+x*s.clientGeometry.elementBytes,s.clientGeometry.format,lane);
    }
#if TEGRA30_SURFACE_ROW_COPY
    }
#endif
    s.clientSnapshotValid=true;
    return kIOReturnSuccess;
}
static bool releaseClientBacking(Surface &s) {
    if(s.clientPrepared && s.clientMemory->complete(s.clientDirection)!=kIOReturnSuccess) {
        s.cpuQuarantined=true;return false;
    }
    s.clientPrepared=false;
    if(s.clientMap)s.clientMap->release();s.clientMap=0;
    if(s.clientMemory)s.clientMemory->release();s.clientMemory=0;
    if(s.clientMirror)s.clientMirror->release();s.clientMirror=0;
    if(s.clientTask)task_deallocate(s.clientTask);s.clientTask=0;return true;
}
#if TEGRA30_SURFACE_RECLAIM
bool releaseSurfacePayload(Surface &s) {
    if(!releaseClientBacking(s))return false;
    if(s.values)s.values->release();
    if(s.pixels)s.pixels->release();
    if(s.control)s.control->release();
    return true;
}
#endif
namespace {
// Independent of SurfaceState::initialize: GPU and LCD publication may run
// in either order. This one coordinator is retained for platform lifetime.
IOLock *readCoordinator;
IOLock *displayCoordinator;
IOService *displayReceiver;
uint32_t displayReceiverID;
IOReturn (*displayNotification)(IOService *,uintptr_t,uint32_t,uint32_t,bool);
IOService *readProducer;
IOReturn (*beginProducerRead)(IOService *,bool);
void (*endProducerRead)(IOService *);
SnapshotCopy copyProducerSnapshot;
IOLock *surfaceReadCoordinator() {
    if(!readCoordinator) {
        IOLock *candidate=IOLockAlloc();if(!candidate)return 0;
        if(!OSCompareAndSwapPtr(0,candidate,(void * volatile *)&readCoordinator))IOLockFree(candidate);
    }
    return readCoordinator;
}
}
bool installDisplayNotifications(IOService *display,uint32_t id,
    IOReturn (*action)(IOService *,uintptr_t,uint32_t,uint32_t,bool)) {
    if(!display || !id || !action)return false;
    if(!displayCoordinator) {
        IOLock *candidate=IOLockAlloc();if(!candidate)return false;
        if(!OSCompareAndSwapPtr(0,candidate,(void * volatile *)&displayCoordinator))IOLockFree(candidate);
    }
    IOLockLock(displayCoordinator);
    bool accepted=displayReceiver==display && displayReceiverID==id && displayNotification==action;
    if(!displayReceiver) {
        display->retain();displayReceiver=display;displayReceiverID=id;displayNotification=action;accepted=true;
    }
    IOLockUnlock(displayCoordinator);return accepted;
}
void uninstallDisplayNotifications(IOService *display,uint32_t id) {
    if(!display || !id || !displayCoordinator)return;
    IOService *released=0;
    IOLockLock(displayCoordinator);
    if(displayReceiver==display && displayReceiverID==id) {
        released=displayReceiver;displayReceiver=0;displayReceiverID=0;displayNotification=0;
    }
    IOLockUnlock(displayCoordinator);
    // Releasing under the routing lock could recurse through framebuffer
    // shutdown. New providers use fresh identities, rejecting stale signals.
    if(released)released->release();
}
static IOReturn routeDisplayNotification(uintptr_t owner,uint32_t display,uint32_t transaction,uint32_t layer,
    bool deliver) {
    if(!owner || !display || !transaction || layer>2)return kIOReturnBadArgument;
    if(!displayCoordinator)return kIOReturnNotReady;
    IOLockLock(displayCoordinator);
    IOReturn result=displayReceiver && displayReceiverID==display?
        displayNotification(displayReceiver,owner,transaction,layer,deliver):kIOReturnNotFound;
    IOLockUnlock(displayCoordinator);return result;
}
IOReturn validateDisplayNotification(uintptr_t owner,uint32_t display,uint32_t transaction,uint32_t layer) {
    // Probe the same mailbox without releasing its layer gate. SwapBegin must
    // already have issued this task's transaction before a WithSwap is queued.
    return routeDisplayNotification(owner,display,transaction,layer,false);
}
IOReturn postDisplayNotification(uintptr_t owner,uint32_t display,uint32_t transaction,uint32_t layer) {
    return routeDisplayNotification(owner,display,transaction,layer,true);
}
bool installSurfaceReadBarrier(IOService *producer,IOReturn (*begin)(IOService *,bool),void (*end)(IOService *),SnapshotCopy copy) {
    if(!producer || !begin || !end)return false;
    IOLock *lock=surfaceReadCoordinator();if(!lock)return false;
    IOLockLock(lock);
    bool installed=readProducer==producer && beginProducerRead==begin && endProducerRead==end && copyProducerSnapshot==copy;
    if(!readProducer) {
        producer->retain();readProducer=producer;
        beginProducerRead=begin;endProducerRead=end;copyProducerSnapshot=copy;installed=true;
    }
    IOLockUnlock(lock);return installed;
}
IOReturn retainOwnedSurfaceUse(uintptr_t owner,uint32_t id,IOMemoryDescriptor *&backing,Geometry &geometry) {
    if(!owner || !id || !surfaceState.lock)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    IOReturn result=!s?kIOReturnNotFound:!surfaceState.access.allows(owner,id)?kIOReturnNotPermitted:
        s->cpuQuarantined?kIOReturnNotReady:s->cpuWriters?kIOReturnBusy:
        (s->references==0xffffffffU || s->gpuUseCount>=0xffffffffU-s->useCount)?kIOReturnNoResources:kIOReturnSuccess;
    if(result==kIOReturnSuccess) {
        ++s->references;++s->gpuUseCount;backing=s->pixels;geometry=s->g;
        ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;OSSynchronizeIO();
    }
    IOLockUnlock(surfaceState.lock);return result;
}
IOReturn surfaceGPUAccess(uint32_t id,bool write) {
    if(!surfaceState.lock)return kIOReturnNotReady;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    IOReturn result=!s?kIOReturnNotFound:s->cpuQuarantined?kIOReturnNotReady:
        (write && s->clientMemory && s->clientDirection!=kIODirectionInOut)?kIOReturnNotPermitted:
        (write && s->displayReaders)?kIOReturnBusy:kIOReturnSuccess;
    IOLockUnlock(surfaceState.lock);return result;
}
IOReturn retainSurfaceGPUUse(uint32_t id,IOMemoryDescriptor *expected,bool write) {
    if(!id || !expected || !surfaceState.lock)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    IOReturn result=!s || s->pixels!=expected?kIOReturnNotFound:
        s->cpuQuarantined?kIOReturnNotReady:
        (write && s->clientMemory && s->clientDirection!=kIODirectionInOut)?kIOReturnNotPermitted:
        (write && s->displayReaders)?kIOReturnBusy:
        (s->references==0xffffffffU || s->gpuUseCount>=0xffffffffU-s->useCount)?
            kIOReturnNoResources:kIOReturnSuccess;
    if(result==kIOReturnSuccess) {
        ++s->references;++s->gpuUseCount;
        ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
        OSSynchronizeIO();
    }
    IOLockUnlock(surfaceState.lock);return result;
}
IOReturn prepareSurfaceGPUBacking(uint32_t id,IOMemoryDescriptor *expected) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::PrepareGPU,id,0);
#endif
    if(!id || !expected || !surfaceState.lock)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    if(s)profile.describe(s->id,s->g.bytes,(s->clientMemory?1U:0U)|(s->gpuCacheInvalid?4U:0U));
#endif
    IOReturn result=!s || s->pixels!=expected?kIOReturnNotFound:
        s->cpuQuarantined?kIOReturnNotReady:
        !s->gpuUseCount?kIOReturnNotReady:kIOReturnSuccess;
    // IOSurfaceLock bounds cache access; it is not a GPU exclusion lease.
    // UIKit holds a write lock across CARenderServerRenderDisplay when taking
    // a task-switching snapshot. GPU admission must remain possible there.
    // A live CPU writer can change an imported allocation between draws.
    if(result==kIOReturnSuccess && s->clientMemory && (!s->clientSnapshotValid || s->cpuWriters))
        result=refreshSurfaceBacking(*s);
    if(result==kIOReturnSuccess && (!s->gpuCacheInvalid || s->cpuReaders || s->cpuWriters)) {
        result=s->pixels->performOperation(kIOMemoryIncoherentIOFlush,0,s->g.bytes);
        if(result==kIOReturnSuccess)s->gpuCacheInvalid=!s->cpuReaders && !s->cpuWriters;
        else s->cpuQuarantined=true;
    }
    IOLockUnlock(surfaceState.lock);return result;
}
IOReturn completeSurfaceGPUBacking(uint32_t id,IOMemoryDescriptor *expected) {
    if(!id || !expected || !surfaceState.lock)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    IOReturn result=!s || s->pixels!=expected?kIOReturnNotFound:
        s->cpuQuarantined?kIOReturnNotReady:
        (!s->gpuUseCount || s->displayReaders)?kIOReturnBusy:kIOReturnSuccess;
    // A locked caller can delegate rendering and read the result before
    // Unlock. Publish the completed GPU writes to that existing CPU view;
    // without CPU access, retain lazy invalidation until the next Lock.
    if(result==kIOReturnSuccess && !s->gpuCacheInvalid)
        result=s->pixels->performOperation(kIOMemoryIncoherentIOFlush,0,s->g.bytes);
    if(result!=kIOReturnSuccess && s && s->pixels==expected && result!=kIOReturnBusy)
        s->cpuQuarantined=true;
    IOLockUnlock(surfaceState.lock);return result;
}
bool releaseSurfaceGPUUse(uint32_t id,IOMemoryDescriptor *expected) {
    if(!id || !expected || !surfaceState.lock)return false;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.find(id);
    const bool valid=s && s->pixels==expected && s->gpuUseCount && s->references>=s->gpuUseCount &&
        s->gpuUseCount<=0xffffffffU-s->useCount;
    if(valid) {
        --s->gpuUseCount;
        ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
        OSSynchronizeIO();surfaceState.drop(id);
    }
    IOLockUnlock(surfaceState.lock);return valid;
}
bool publishSurfaceGPUWrite(uint32_t id,IOMemoryDescriptor *expected) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::PublishGPU,id,0);
#endif
    if(!id || !expected || !surfaceState.lock)return false;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    if(s)profile.describe(s->id,s->g.bytes,(s->clientMemory?1U:0U)|(s->gpuCacheInvalid?4U:0U));
#endif
    bool valid=s && s->pixels==expected && !s->cpuQuarantined && !s->displayReaders &&
        (!s->clientMemory || s->clientDirection==kIODirectionInOut);
    if(valid) {
        if(s->clientMemory) {
            // Wrapped backing is copied to the original client allocation.
            // This is a real CPU read and revokes GPU-only cache reuse.
            if(s->gpuCacheInvalid && s->pixels->performOperation(kIOMemoryIncoherentIOFlush,0,s->g.bytes)!=kIOReturnSuccess) {
                s->cpuQuarantined=true;IOLockUnlock(surfaceState.lock);return false;
            }
            s->gpuCacheInvalid=false;
            uint8_t *out=(uint8_t *)s->clientMap->getAddress();
            const uint8_t *in=(const uint8_t *)s->pixels->getBytesNoCopy();
            const uint32_t row=s->g.width*s->g.elementBytes;
            for(uint32_t y=0;y<s->g.height;++y) {
                if(s->clientGeometry.elementBytes==s->g.elementBytes)memcpy(out+y*s->clientGeometry.row,in+y*s->g.row,row);
                else for(uint32_t x=0;x<s->g.width;++x) {
                    const uint8_t *rgba=in+y*s->g.row+4*x;
                    uint8_t *pixel=out+y*s->clientGeometry.row+x*s->clientGeometry.elementBytes;
                    if(s->clientGeometry.format==RGB555) {
                        // Preserve the caller's unused high bit and row
                        // padding; alpha has no storage in native L555.
                        const uint32_t packed=((uint32_t)(pixel[1]&0x80U)<<8)|
                            (((uint32_t)rgba[0]*31U+127U)/255U<<10)|
                            (((uint32_t)rgba[1]*31U+127U)/255U<<5)|
                            (((uint32_t)rgba[2]*31U+127U)/255U);
                        pixel[0]=(uint8_t)packed;pixel[1]=(uint8_t)(packed>>8);
                    }else pixel[0]=rgba[s->clientGeometry.format==Alpha8?3:0];
                }
            }
            if(publishSurfaceCPUStores(*s)!=kIOReturnSuccess){s->cpuQuarantined=true;valid=false;}
            else s->clientSnapshotValid=true; // canonical and external bytes now agree
        }
        if(valid) {
            uint32_t *control=(uint32_t *)s->control->getBytesNoCopy();
            ++control[2];OSSynchronizeIO();
        }
    }
    IOLockUnlock(surfaceState.lock);return valid;
}
IOReturn SurfaceReadLock::acquire(bool wait) {
    if(coordination)return kIOReturnBusy;
    IOLock *lock=surfaceReadCoordinator();if(!lock)return kIOReturnNoMemory;
    IOLockLock(lock);
    // The coordinator protects callback publication through the whole read.
    // A no-provider read cannot race newly published GPU submissions.
    if(readProducer) {
        IOReturn result=beginProducerRead(readProducer,wait);
        if(result!=kIOReturnSuccess){IOLockUnlock(lock);return result;}
        producer=readProducer;finish=endProducerRead;
    }
    if(!surfaceState.lock) {
        if(finish)finish(producer);producer=0;finish=0;
        IOLockUnlock(lock);return kIOReturnNotReady;
    }
    IOLockLock(surfaceState.lock);
    if(!surfaceState.ready) {
        IOLockUnlock(surfaceState.lock);
        if(finish)finish(producer);producer=0;finish=0;
        IOLockUnlock(lock);return kIOReturnNotReady;
    }
    coordination=lock;surfaceLocked=true;return kIOReturnSuccess;
}
IOReturn SurfaceReadLock::copySnapshot(uint32_t id,IOMemoryDescriptor *expected,
    IOBufferMemoryDescriptor *target,const Geometry &geometry,bool &opaque,uint64_t &alphaTicks,bool needOpacity) {
    if(!coordination || !surfaceLocked || !producer || !copyProducerSnapshot)return kIOReturnUnsupported;
    // retain_frame's exact source vote blocks CPU writers. The producer lock
    // remains held, excluding new GPU work while the registry lock is dropped.
    IOLockUnlock(surfaceState.lock);surfaceLocked=false;
    IOReturn result=copyProducerSnapshot(producer,id,expected,target,geometry,opaque,alphaTicks,needOpacity);
    IOLockLock(surfaceState.lock);surfaceLocked=true;return result;
}
SurfaceReadLock::~SurfaceReadLock() {
    if(surfaceLocked)IOLockUnlock(surfaceState.lock);
    if(finish)finish(producer);
    if(coordination)IOLockUnlock(coordination);
}
bool SurfaceState::initialize() {
    if(lock)return true;
    bzero(this,sizeof(*this));lock=IOLockAlloc();
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    if(lock)TegraSurfaceProfile::initialize();
#endif
#if TEGRA30_SURFACE_RECLAIM
    if(lock)initializeSurfaceReclaim(*this);
#endif
    return lock!=0;
}
void SurfaceState::cleanup() {
    ready=false;
#if TEGRA30_SURFACE_RECLAIM
    if(lock && !prepareSurfaceReclaimCleanup(*this))return;
#endif
    for(unsigned i=0;i<MaxSurfaces;++i) {
        if(!releaseClientBacking(surfaces[i]))return;
        if(surfaces[i].pixels)surfaces[i].pixels->release();
        if(surfaces[i].control)surfaces[i].control->release();
        if(surfaces[i].values)surfaces[i].values->release();
        heap-=surfaces[i].g.bytes+surfaces[i].clientCharge+surfaces[i].mirrorCharge;valuesHeap-=surfaces[i].valuesBytes;
        bzero(&surfaces[i],sizeof(surfaces[i]));
    }
    if(lock)IOLockFree(lock);bzero(this,sizeof(*this));
}
Surface *SurfaceState::find(uint32_t id) {
        for(unsigned i=0;i<MaxSurfaces;++i) if(surfaces[i].id==id) return &surfaces[i];
        return 0;
    }
void SurfaceState::drop(uint32_t id) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::Drop,id,0);
#endif
        Surface *s=find(id);
        if(!s || !s->references) return;
        --s->references; if(id==1 || s->references) return;
        // A mismatched reference count must not free a GPU-voted backing.
        if(s->gpuUseCount || s->displayReaders) {s->cpuQuarantined=true;return;}
#if TEGRA30_SURFACE_RECLAIM
        if(deferSurfaceRelease(*this,*s))return;
#endif
        if(!releaseClientBacking(*s))return;
        heap-=s->g.bytes+s->clientCharge+s->mirrorCharge;valuesHeap-=s->valuesBytes;
        if(s->values)s->values->release();
        s->pixels->release(); s->control->release(); bzero(s,sizeof(*s));
    }
Surface *SurfaceState::allocate(const Geometry &g) {
    return allocateStorage(g,true);
}
Surface *SurfaceState::allocateStorage(const Geometry &g,bool initializePixels) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::Allocate,0,g.bytes);
#endif
        if(!geometry(g) || g.bytes>HeapBytes-heap || nextID==0xffffffffU) return 0;
        Surface *s=0;
        for(unsigned i=0;i<MaxSurfaces;++i) if(!surfaces[i].id) { s=&surfaces[i]; break; }
        if(!s) return 0;
        IOOptionBits scanout=0;
#if TEGRA30_LCD_DIRECT_SCANOUT
        scanout=scanoutAllocationOptions(g);
#endif
        IOBufferMemoryDescriptor *p=IOBufferMemoryDescriptor::withOptions(
            kIODirectionInOut|kIOMemoryKernelUserShared|scanout,g.bytes,4096);
        const bool scanoutCapable=p && scanout;
        if(!p && scanout)p=IOBufferMemoryDescriptor::withOptions(
            kIODirectionInOut|kIOMemoryKernelUserShared,g.bytes,4096);
        IOBufferMemoryDescriptor *c=IOBufferMemoryDescriptor::withOptions(
            kIODirectionInOut|kIOMemoryKernelUserShared,4096,4096);
        if(!p || !c || !p->getBytesNoCopy() || !c->getBytesNoCopy()) {
            if(p)p->release(); if(c)c->release(); return 0;
        }
        if(initializePixels)bzero(p->getBytesNoCopy(),g.bytes);
        bzero(c->getBytesNoCopy(),4096);
        ((uint32_t *)c->getBytesNoCopy())[2]=1;
        s->id=++nextID; s->references=0; s->useCount=s->gpuUseCount=0; s->g=g; s->pixels=p; s->control=c;
        s->scanoutCapable=scanoutCapable;
        heap+=g.bytes; return s;
    }
Surface *SurfaceState::wrap(task_t task,const Geometry &input) {
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::Wrap,0,input.bytes,1);
#endif
    // Native selector8 uses Geometry with a task VA in its first UInt64.
    Geometry visible=input;visible.addressLow=visible.addressHigh=0;
    if(!task || input.addressHigh || !input.addressLow || !surfaceLayout(visible) ||
       (uint64_t)input.addressLow+visible.bytes>0x40000000ULL)return 0;
    Geometry gpu=visible;gpu.format=gpuBackingFormat(visible.format);gpu.elementBytes=colorElement(gpu.format);
    gpu.row=TegraTexture::colorRow(gpu.width,gpu.elementBytes);
    gpu.bytes=(gpu.row*gpu.height+4095U)&~4095U;
    const uint32_t charge=(visible.bytes+(input.addressLow&4095U)+4095U)&~4095U;
    if(gpu.bytes>HeapBytes-heap || charge>HeapBytes-heap-gpu.bytes)return 0;
    // Caller holds the registry lock until wrap/describe finishes. On success
    // refresh initializes every canonical byte before this ID is exposed;
    // on failure drop removes it under the same lock. Ordinary allocation
    // still zeros all pixels. Conversion refresh also retains full clearing.
#if TEGRA30_SURFACE_ROW_COPY
    Surface *s=allocateStorage(gpu,false);
#else
    Surface *s=allocate(gpu);
#endif
    if(!s)return 0;
    s->clientCharge=charge;heap+=charge;
    s->clientGeometry=visible;s->clientAddress=input.addressLow;s->clientTask=task;task_reference(task);
    for(unsigned attempt=0;attempt<2;++attempt) {
        s->clientDirection=attempt?kIODirectionOut:kIODirectionInOut;
        s->clientMemory=IOMemoryDescriptor::withAddressRange(input.addressLow,visible.bytes,s->clientDirection,task);
        if(s->clientMemory && s->clientMemory->prepare(s->clientDirection)==kIOReturnSuccess) {
            s->clientPrepared=true;
            IOOptionBits options=kIOMapAnywhere|kIOMapCopybackCache;
            // A cache-mode change itself requires write permission in this
            // VM implementation. A read-only alias inherits the cache mode.
            if(s->clientDirection!=kIODirectionInOut)options=kIOMapAnywhere|kIOMapReadOnly;
            s->clientMap=s->clientMemory->createMappingInTask(kernel_task,0,options);
            if(s->clientMap && s->clientMap->getAddress())break;
            // Mapping may reject write permission even after pages were
            // wired. Balance that successful prepare before the read retry.
            if(s->clientMemory->complete(s->clientDirection)!=kIOReturnSuccess) {
                s->cpuQuarantined=true;break;
            }
            s->clientPrepared=false;
            if(s->clientMap)s->clientMap->release();s->clientMap=0;
        }
        // A failed prepare owns no successful wire vote. Recreate rather than
        // reuse a descriptor carrying partial direction-specific metadata.
        if(s->clientMemory)s->clientMemory->release();s->clientMemory=0;
    }
    if(s->clientPrepared && s->clientMap && s->clientMap->getAddress() &&
       refreshSurfaceBacking(*s)==kIOReturnSuccess)return s;
#if TEGRA30_SURFACE_ROW_COPY
    // Failed unwire may retain this descriptor in quarantine. Keep its pixels
    // initialized too, even though quarantine rejects every public lookup.
    bzero(s->pixels->getBytesNoCopy(),s->g.bytes);
#endif
    s->references=1;drop(s->id);return 0;
}
}
namespace {
static bool shape(IOExternalMethodArguments *a,unsigned si,unsigned bi,unsigned so,unsigned bo) {
    return a && !a->structureInputDescriptor && !a->structureOutputDescriptor &&
        a->scalarInputCount==si && (!si || a->scalarInput) &&
        a->structureInputSize==bi && (!bi || a->structureInput) &&
        a->scalarOutputCount==so && (!so || a->scalarOutput) &&
        a->structureOutputSize==bo && (!bo || a->structureOutput);
}
static bool number(OSDictionary *d,const char *key,uint32_t *out,bool required=true) {
    OSObject *o=d->getObject(key); if(!o) return !required;
    OSNumber *n=OSDynamicCast(OSNumber,o); if(!n || n->unsigned64BitValue()>0xffffffffULL) return false;
    *out=n->unsigned32BitValue(); return true;
}
}
class Tegra30SurfaceClient;
// Protected by surfaceState.lock; membership never retains clients.
static Tegra30SurfaceClient *rootClients;
class Tegra30SurfaceClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30SurfaceClient)
    task_t owner;
    bool closed;
    Tegra30SurfaceClient *nextRoot;
    void unregisterRoot();
    struct Mapping { uint32_t id,useCount,cpuReaders,cpuWriters; IOMemoryMap *pixels,*control; } maps[MaxSurfaces];
    IOReturn describe(Surface *,IOExternalMethodArguments *);
    void unmap(unsigned);
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    // Called under surfaceState.lock by an authorized transfer endpoint.
    static IOReturn lookupFromPort(task_t,Surface *,IOExternalMethodArguments *);
    virtual void free();
    virtual IOReturn clientClose();
    virtual IOService *getService() { return getProvider(); }
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
// A transferable send right holds backing, never a creator virtual mapping.
class Tegra30SurfacePortClient : public IOUserClient {
    OSDeclareDefaultStructors(Tegra30SurfacePortClient)
    uint32_t surfaceID;
    bool closed;
    void dropBacking();
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *);
    virtual void free();
    virtual IOReturn clientClose();
    virtual IOService *getService() { return getProvider(); }
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch * =0,OSObject * =0,void * =0);
};
class IOSurfaceRoot : public IOService {
    OSDeclareDefaultStructors(IOSurfaceRoot)
public:
    virtual IOReturn newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **);
};
class IOCoreSurfaceRoot : public IOSurfaceRoot { OSDeclareDefaultStructors(IOCoreSurfaceRoot) };
OSDefineMetaClassAndStructors(Tegra30SurfaceClient,IOUserClient)
OSDefineMetaClassAndStructors(Tegra30SurfacePortClient,IOUserClient)
OSDefineMetaClassAndStructors(IOSurfaceRoot,IOService)
OSDefineMetaClassAndStructors(IOCoreSurfaceRoot,IOSurfaceRoot)

bool Tegra30SurfaceClient::initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) {
    owner=0; closed=false; nextRoot=0; bzero(maps,sizeof(maps));
    if(!t || type || !surfaceState.lock || !IOUserClient::initWithTask(t,s,type,p)) return false;
    task_reference(t); owner=t;
    IOLockLock(surfaceState.lock);nextRoot=rootClients;rootClients=this;IOLockUnlock(surfaceState.lock);
    return true;
}
void Tegra30SurfaceClient::unregisterRoot() {
    Tegra30SurfaceClient **cursor=&rootClients;
    while(*cursor && *cursor!=this)cursor=&(*cursor)->nextRoot;
    if(*cursor==this)*cursor=nextRoot;
    nextRoot=0;
}
void Tegra30SurfaceClient::unmap(unsigned i) {
    Surface *s=maps[i].id?surfaceState.find(maps[i].id):0;
    if(s) {
        // Closing a connection relinquishes only its CPU votes. An abandoned
        // writer must publish its stores before another producer may use it.
        if(maps[i].cpuWriters) {
            if(publishSurfaceCPUStores(*s,s->clientMemory && s->clientTask!=owner)!=kIOReturnSuccess)
                s->cpuQuarantined=true;
            else ++((uint32_t *)s->control->getBytesNoCopy())[2];
        }
        if(maps[i].cpuReaders>s->cpuReaders || maps[i].cpuWriters>s->cpuWriters)s->cpuQuarantined=true;
        else {s->cpuReaders-=maps[i].cpuReaders;s->cpuWriters-=maps[i].cpuWriters;}
        updateSurfaceUse(s->useCount,maps[i].useCount,1,s->gpuUseCount);
        ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
        OSSynchronizeIO();
    }
    if(maps[i].pixels)maps[i].pixels->release(); if(maps[i].control)maps[i].control->release();
    surfaceState.access.revoke((uintptr_t)owner,maps[i].id);
    surfaceState.drop(maps[i].id); bzero(&maps[i],sizeof(maps[i]));
}
IOReturn Tegra30SurfaceClient::clientClose() {
    IOLockLock(surfaceState.lock); closed=true;unregisterRoot();
    for(unsigned i=0;i<MaxSurfaces;++i) unmap(i);
    IOLockUnlock(surfaceState.lock); terminate(); return kIOReturnSuccess;
}
void Tegra30SurfaceClient::free() {
    if(surfaceState.lock) { IOLockLock(surfaceState.lock); unregisterRoot(); for(unsigned i=0;i<MaxSurfaces;++i)unmap(i); IOLockUnlock(surfaceState.lock); }
    if(owner)task_deallocate(owner); IOUserClient::free();
}
IOReturn Tegra30SurfaceClient::describe(Surface *s,IOExternalMethodArguments *a) {
    if(!s) return kIOReturnNotFound;
    if(s->cpuQuarantined || (s->clientMemory && (!s->clientPrepared || !s->clientMap)))return kIOReturnNotReady;
    const Geometry &visible=s->clientMemory?s->clientGeometry:s->g;
    const bool original=s->clientMemory && s->clientTask==owner;
    if(s->clientMemory && !original && !s->clientMirror) {
        // A user range can share its first/last physical page with unrelated
        // malloc objects. Foreign CPU mappings use a zero-padded owned mirror,
        // synchronized at CPU lock/unlock and GPU completion, never those pages.
        const uint32_t bytes=(visible.bytes+4095U)&~4095U;
        if(bytes>HeapBytes-surfaceState.heap)return kIOReturnNoMemory;
        IOBufferMemoryDescriptor *mirror=IOBufferMemoryDescriptor::withOptions(
            kIODirectionInOut|kIOMemoryKernelUserShared,bytes,4096);
        if(!mirror || !mirror->getBytesNoCopy()){if(mirror)mirror->release();return kIOReturnNoMemory;}
        bzero(mirror->getBytesNoCopy(),bytes);s->clientMirror=mirror;s->mirrorCharge=bytes;surfaceState.heap+=bytes;
        if(!s->cpuWriters && refreshClientMirror(*s)!=kIOReturnSuccess) {
            s->cpuQuarantined=true;return kIOReturnError;
        }
    }
    unsigned slot=MaxSurfaces;
    for(unsigned i=0;i<MaxSurfaces;++i) if(maps[i].id==s->id) {slot=i;break;}
    if(slot==MaxSurfaces) {
        for(unsigned i=0;i<MaxSurfaces;++i)if(!maps[i].id){slot=i;break;}
        if(slot==MaxSurfaces)return kIOReturnNoResources;
        if(s->references==0xffffffffU || !surfaceState.access.grant((uintptr_t)owner,s->id))return kIOReturnNoResources;
        maps[slot].id=s->id; ++s->references;
        IOOptionBits options=kIOMapAnywhere|kIOMapCopybackCache;
        if(s->clientMemory && s->clientDirection!=kIODirectionInOut)options=kIOMapAnywhere|kIOMapReadOnly;
        if(!original)maps[slot].pixels=(s->clientMemory?(IOMemoryDescriptor *)s->clientMirror:(IOMemoryDescriptor *)s->pixels)->
            createMappingInTask(owner,0,options);
        maps[slot].control=s->control->createMappingInTask(owner,0,kIOMapAnywhere|kIOMapCopybackCache);
        if((!original && (!maps[slot].pixels || !maps[slot].pixels->getAddress())) || !maps[slot].control ||
           !maps[slot].control->getAddress() ||
           (uint64_t)(original?s->clientAddress:maps[slot].pixels->getAddress())+visible.bytes>0x40000000ULL ||
           (uint64_t)maps[slot].control->getAddress()+4096>0x40000000ULL) {
            unmap(slot);return kIOReturnNoMemory;
        }
    }
    uint32_t info[SurfaceInfoBytes/4];
    if(!encodeSurfaceInfo(info,visible,s->id,original?s->clientAddress:maps[slot].pixels->getAddress(),
        maps[slot].control->getAddress(),((uint32_t *)s->control->getBytesNoCopy())[2]))
        return kIOReturnBadArgument;
    memcpy(a->structureOutput,info,sizeof(info));a->structureOutputSize=sizeof(info);
    return kIOReturnSuccess;
}
IOReturn Tegra30SurfaceClient::lookupFromPort(task_t recipient,Surface *s,IOExternalMethodArguments *a) {
    if(!recipient || !s)return kIOReturnNotFound;
    Tegra30SurfaceClient *root=0;
    for(Tegra30SurfaceClient *c=rootClients;c;c=c->nextRoot)if(c->owner==recipient && !c->closed) {
        // Native IOSurface uses one process-global root connection. An
        // ambiguous private IOKit configuration must not publish a mapping
        // that its final root-selector1 release cannot identify.
        if(root)return kIOReturnNotReady;
        root=c;
    }
    if(!root)return kIOReturnNotFound;
    bool cached=false;
    for(unsigned i=0;i<MaxSurfaces;++i)if(root->maps[i].id==s->id){cached=true;break;}
    IOReturn result=root->describe(s,a);
    if(result==kIOReturnSuccess && cached) {
        // The actual client reuses its process CF cache when pixel VA is
        // zero. It retains that client locally, not another kernel mapping.
        uint64_t zero=0;memcpy(a->structureOutput,&zero,sizeof(zero));
    }
    return result;
}

bool Tegra30SurfacePortClient::initWithTask(task_t t,void *security,UInt32 type,OSDictionary *p) {
    surfaceID=0;closed=false;
    if(!t || !type || t!=current_task() || !surfaceState.lock ||
       !IOUserClient::initWithTask(t,security,type,p))return false;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.find(type);
    bool valid=surfaceState.ready && s && surfaceState.access.allows((uintptr_t)t,type) &&
        s->references!=0xffffffffU;
    if(valid){++s->references;surfaceID=type;}
    IOLockUnlock(surfaceState.lock);return valid;
}
void Tegra30SurfacePortClient::dropBacking() {
    if(surfaceID){surfaceState.drop(surfaceID);surfaceID=0;}
}
IOReturn Tegra30SurfacePortClient::clientClose() {
    if(surfaceState.lock){IOLockLock(surfaceState.lock);closed=true;dropBacking();IOLockUnlock(surfaceState.lock);}
    terminate();return kIOReturnSuccess;
}
void Tegra30SurfacePortClient::free() {
    if(surfaceState.lock){IOLockLock(surfaceState.lock);dropBacking();IOLockUnlock(surfaceState.lock);}
    IOUserClient::free();
}
IOReturn Tegra30SurfacePortClient::externalMethod(uint32_t selector,IOExternalMethodArguments *a,
                                                IOExternalMethodDispatch *,OSObject *,void *) {
    if(!a || a->structureInputDescriptor || a->structureOutputDescriptor)return kIOReturnBadArgument;
    if(selector!=0)return kIOReturnUnsupported;
    if(!shape(a,0,0,0,SurfaceInfoBytes))return kIOReturnBadArgument;
    if(!surfaceState.lock)return kIOReturnNotReady;
    IOLockLock(surfaceState.lock);
    IOReturn result=(closed || !surfaceState.ready)?kIOReturnNotReady:
        Tegra30SurfaceClient::lookupFromPort(current_task(),surfaceState.find(surfaceID),a);
    IOLockUnlock(surfaceState.lock);return result;
}

IOReturn Tegra30SurfaceClient::externalMethod(uint32_t sel,IOExternalMethodArguments *a,
                                            IOExternalMethodDispatch *,OSObject *,void *) {
    if(!a)return kIOReturnBadArgument;
    if(current_task()!=owner)return kIOReturnNotPermitted;
#if TEGRA30_PROFILE && TEGRA30_SURFACE_PROFILE
    TegraSurfaceProfile::Scope profile(TegraSurfaceProfile::UserCall,0,0,sel);
#endif
    // Bounded boot-time allocation diagnostics for native CA requests. Only
    // property XML / geometry is printed, never caller pixel contents.
    static unsigned createTraces;
    if((sel==0 || sel==8) && createTraces++<8) {
        IOLog("[surface] create selector=%u scalar=%u/%u bytes=%u/%u descriptors=%u/%u\n",
            sel,a->scalarInputCount,a->scalarOutputCount,(unsigned)a->structureInputSize,
            (unsigned)a->structureOutputSize,a->structureInputDescriptor!=0,a->structureOutputDescriptor!=0);
        if(sel==0 && a->structureInput && a->structureInputSize && a->structureInputSize<=4096 &&
           !((const char *)a->structureInput)[a->structureInputSize-1])
            IOLog("[surface] properties=%s\n",(const char *)a->structureInput);
    }
    if(sel>=TegraDisplay::SetValuesSelector && sel<=TegraDisplay::RemoveValuesSelector) {
        if(!surfaceState.lock)return kIOReturnNotReady;
        IOLockLock(surfaceState.lock);
        IOReturn result=closed || !surfaceState.ready?kIOReturnNotReady:
            TegraDisplay::surfaceValuesMethod((uintptr_t)owner,sel,a);
        IOLockUnlock(surfaceState.lock);return result;
    }
    if(a->structureInputDescriptor || a->structureOutputDescriptor)return kIOReturnBadArgument;
    if(sel==SurfaceSetTiledSelector) {
        // Original IOSurfaceClientSetTiled sends UInt64 ID/Boolean at24.
        // Every registry backing has immutable linear geometry. Keeping it
        // linear is a real idempotent request, including with active leases;
        // enabling tiling would require a separate allocation/command path.
        if(!shape(a,2,0,0,0) || a->asyncWakePort || a->asyncReferenceCount ||
           !a->scalarInput[0] || a->scalarInput[0]>0xffffffffULL || a->scalarInput[1]>1)
            return kIOReturnBadArgument;
        if(!surfaceState.lock)return kIOReturnNotReady;
        const uint32_t id=(uint32_t)a->scalarInput[0];
        IOLockLock(surfaceState.lock);IOReturn result=kIOReturnNotReady;
        if(!closed && surfaceState.ready) {
            result=kIOReturnNotFound;
            if(surfaceState.find(id))for(unsigned i=0;i<MaxSurfaces;++i)if(maps[i].id==id) {
                result=!surfaceState.access.allows((uintptr_t)owner,id)?kIOReturnNotPermitted:
                    a->scalarInput[1]?kIOReturnUnsupported:kIOReturnSuccess;
                break;
            }
        }
        IOLockUnlock(surfaceState.lock);return result;
    }
    if(sel==SurfacePurgeSelector) {
        if(!shape(a,2,0,1,0) || a->asyncWakePort || a->asyncReferenceCount)
            return kIOReturnBadArgument;
        const uint64_t id=a->scalarInput[0],state=a->scalarInput[1];
        if(!id || id>0xffffffffULL || state>PurgeKeepCurrent)return kIOReturnBadArgument;
        uint32_t previous=0;IOReturn result;
        if(state==PurgeEmpty) {
            // A global producer barrier covers orphaned/shared-context work,
            // and holds its submission lock until all discarded bytes and the
            // seed are published. Registry-only locking cannot provide this.
            SurfaceReadLock read;result=read.acquire(false);
            if(result!=kIOReturnSuccess)return result;
            if(closed)return kIOReturnNotReady;
            result=setSurfacePurgeability((uintptr_t)owner,(uint32_t)id,(uint32_t)state,previous);
        }else {
            if(!surfaceState.lock)return kIOReturnNotReady;
            IOLockLock(surfaceState.lock);
            result=closed || !surfaceState.ready?kIOReturnNotReady:
                setSurfacePurgeability((uintptr_t)owner,(uint32_t)id,(uint32_t)state,previous);
            IOLockUnlock(surfaceState.lock);
        }
        if(result==kIOReturnSuccess)a->scalarOutput[0]=previous;
        return result;
    }
    if(sel==2) {
        if(!shape(a,0,12,0,SurfaceInfoBytes))return kIOReturnBadArgument;
        uint32_t request[3];memcpy(request,a->structureInput,sizeof(request));
        if(request[1]&~3U)return kIOReturnUnsupported;
        // AvoidSync bit1 never waits for GPU completion. Both forms still
        // require proven producer completion before granting CPU ownership.
        SurfaceReadLock read;IOReturn result=read.acquire(!(request[1]&2U));
        if(result!=kIOReturnSuccess)
            return (request[1]&2U) && result==kIOReturnBusy?kIOReturnCannotLock:result;
        if(closed)return kIOReturnNotReady;
        Surface *s=surfaceState.find(request[0]);unsigned slot=MaxSurfaces;
        for(unsigned i=0;i<MaxSurfaces;++i)if(maps[i].id==request[0] && request[0]){slot=i;break;}
        if(!s || slot==MaxSurfaces)return kIOReturnNotFound;
        if(s->cpuQuarantined)return kIOReturnNotReady;
        const bool readonly=(request[1]&1U)!=0;
        if(!readonly && s->clientMemory && s->clientDirection!=kIODirectionInOut)return kIOReturnNotPermitted;
        if(s->cpuWriters || (!readonly && (s->cpuReaders || s->displayReaders)))return kIOReturnBusy;
        if(readonly && (s->cpuReaders==0xffffffffU || maps[slot].cpuReaders==0xffffffffU))return kIOReturnNoResources;
        if(s->gpuCacheInvalid) {
            result=s->pixels->performOperation(kIOMemoryIncoherentIOFlush,0,s->g.bytes);
            if(result!=kIOReturnSuccess){s->cpuQuarantined=true;return result;}
            s->gpuCacheInvalid=false;
        }
        // Refresh before the first reader, including an original-owner read:
        // later foreign readers must join the same synchronized CPU view.
        if(s->clientMirror && !s->cpuReaders) {
            result=refreshClientMirror(*s);
            if(result!=kIOReturnSuccess){s->cpuQuarantined=true;return result;}
        }
        result=describe(s,a);
        if(result!=kIOReturnSuccess)return result;
        if(readonly){++s->cpuReaders;++maps[slot].cpuReaders;}
        else {++s->cpuWriters;++maps[slot].cpuWriters;}
        return kIOReturnSuccess;
    }
    IOReturn result=kIOReturnUnsupported;
    IOLockLock(surfaceState.lock);
    if(closed || !surfaceState.ready){IOLockUnlock(surfaceState.lock);return kIOReturnNotReady;}
    if(sel==SurfaceSnapshotSelector && shape(a,1,0,0,sizeof(SurfaceSnapshot))) {
        if(clientHasPrivilege(owner,kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)result=kIOReturnNotPrivileged;
        else if(a->scalarInput[0]>=MaxSurfaces || a->scalarInput[0]%SurfaceSnapshotEntries)result=kIOReturnBadArgument;
        else {
            const unsigned first=(unsigned)a->scalarInput[0];
            SurfaceSnapshot &snapshot=*(SurfaceSnapshot *)a->structureOutput;
            bzero(&snapshot,sizeof(snapshot));snapshot.version=1;
            snapshot.heapBytes=surfaceState.heap;snapshot.budgetBytes=HeapBytes;
            for(unsigned i=0;i<MaxSurfaces;++i) {
                const Surface &s=surfaceState.surfaces[i];if(!s.id)continue;
                ++snapshot.count;
                if(i<first || i>=first+SurfaceSnapshotEntries)continue;
                SurfaceSnapshotEntry &e=snapshot.entries[i-first];
                e.id=s.id;e.width=s.g.width;e.height=s.g.height;e.bytes=s.g.bytes;
                e.clientBytes=s.clientCharge;e.mirrorBytes=s.mirrorCharge;e.references=s.references;
                e.gpuUses=s.gpuUseCount;e.clientUses=s.useCount;e.cpuReaders=s.cpuReaders;e.cpuWriters=s.cpuWriters;
                e.quarantined=s.cpuQuarantined;
                for(Tegra30SurfaceClient *c=rootClients;c;c=c->nextRoot)
                    for(unsigned n=0;n<MaxSurfaces;++n)if(c->maps[n].id==s.id)++e.rootMappings;
            }
            result=kIOReturnSuccess;
        }
    } else if(sel==16 && shape(a,0,0,0,20)) {
        uint32_t limits[5]={4095,63,16384,2048,2048};memcpy(a->structureOutput,limits,20);result=kIOReturnSuccess;
    } else if((sel==0 || sel==8) && !a->scalarInputCount && !a->scalarOutputCount &&
              a->structureOutput && a->structureOutputSize==SurfaceInfoBytes && a->structureInput) {
        Geometry g={0,0,0,0,BGRA,4,0,0};bool valid=false,imported=false;
        if(sel==8 && a->structureInputSize==sizeof(g)) {
            memcpy(&g,a->structureInput,sizeof(g));
            if(g.addressLow) {
                imported=true;Geometry visible=g;visible.addressLow=visible.addressHigh=0;
                valid=!g.addressHigh && surfaceLayout(visible) &&
                    (uint64_t)g.addressLow+visible.bytes<=0x40000000ULL;
            }else {
                if(!g.row && g.width<=2048)g.row=(g.width*colorElement(g.format)+63)&~63U;
                if(!g.bytes && g.row<=16384 && g.height<=2048)g.bytes=(g.row*g.height+4095)&~4095U;
                valid=geometry(g);
            }
        } else if(sel==0 && a->structureInputSize>0 && a->structureInputSize<=4096 &&
                  ((const char *)a->structureInput)[a->structureInputSize-1]==0) {
            OSObject *o=OSUnserializeXML((const char *)a->structureInput,0);
            OSDictionary *d=OSDynamicCast(OSDictionary,o);
            if(d) {
                valid=number(d,"IOSurfaceWidth",&g.width) && number(d,"IOSurfaceHeight",&g.height) &&
                    number(d,"IOSurfacePixelFormat",&g.format,false) && number(d,"IOSurfaceBytesPerElement",&g.elementBytes,false) &&
                    number(d,"IOSurfaceBytesPerRow",&g.row,false) && number(d,"IOSurfaceAllocSize",&g.bytes,false) &&
                    !d->getObject("IOSurfaceAddress") && !d->getObject("IOSurfacePlaneInfo") &&
                    (!d->getObject("IOSurfaceBufferTileMode") || d->getObject("IOSurfaceBufferTileMode")==kOSBooleanFalse) &&
                    (!d->getObject("IOSurfaceIsTiled") || d->getObject("IOSurfaceIsTiled")==kOSBooleanFalse);
                if(!d->getObject("IOSurfaceBytesPerElement"))g.elementBytes=colorElement(g.format);
                if(!g.row && g.width<=2048)g.row=(g.width*colorElement(g.format)+63)&~63U;
                if(!g.bytes && g.row<=16384 && g.height<=2048)g.bytes=(g.row*g.height+4095)&~4095U;
                valid=valid && geometry(g);
            }
            if(o)o->release();
        }
        if(valid) {
            Surface *s=imported?surfaceState.wrap(owner,g):surfaceState.allocate(g);
            result=s?describe(s,a):kIOReturnNoMemory;
            // Access-table exhaustion can reject before describe acquires a
            // reference. Mapping failure may already have dropped/zeroed s.
            if(result!=kIOReturnSuccess && s && s->id && !s->references) {
                s->references=1;surfaceState.drop(s->id);
            }
        }
        else result=kIOReturnBadArgument;
        static unsigned rejectedCreates;
        if(result!=kIOReturnSuccess && rejectedCreates++<8) {
            IOLog("[surface] create rejected=%x valid=%u imported=%u size=%ux%u format=%x element=%u row=%u bytes=%u heap=%u\n",
                result,valid,imported,g.width,g.height,g.format,g.elementBytes,g.row,g.bytes,surfaceState.heap);
            unsigned live=0,volatileCount=0,emptyCount=0,pinned=0;uint32_t volatileBytes=0;
            for(unsigned i=0;i<MaxSurfaces;++i)if(surfaceState.surfaces[i].id) {
                const Surface &entry=surfaceState.surfaces[i];++live;
                if(entry.purgeability==PurgeVolatile){++volatileCount;volatileBytes+=entry.g.bytes;}
                if(entry.purgeability==PurgeEmpty)++emptyCount;
                if(entry.useCount || entry.gpuUseCount || entry.cpuReaders || entry.cpuWriters)++pinned;
            }
            IOLog("[surface] capacity live=%u volatile=%u volatileBytes=%u empty=%u active=%u\n",
                live,volatileCount,volatileBytes,emptyCount,pinned);
        }
    } else if((sel==6 && shape(a,1,0,0,SurfaceInfoBytes)) ||
              ((sel==1 || sel==17 || sel==18) && shape(a,1,0,0,0)) ||
              (sel==SurfaceIsTiledSelector && shape(a,1,0,1,0))) {
        uint64_t id=a->scalarInput[0];Surface *s=id<=0xffffffffULL?surfaceState.find((uint32_t)id):0;
        if(sel==6)result=describe(s,a);
        else {
            result=kIOReturnNotFound;
            for(unsigned i=0;i<MaxSurfaces;++i)if(maps[i].id==id && id) {
                if(sel==1) {unmap(i);result=kIOReturnSuccess;}
                // Actual IOSurfaceClientIsTiled queries selector 25. Uses are
                // read directly from control[3], not through this selector.
                else if(sel==SurfaceIsTiledSelector) {a->scalarOutput[0]=0;result=kIOReturnSuccess;}
                else if(updateSurfaceUse(s->useCount,maps[i].useCount,sel,s->gpuUseCount)) {
                    ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
                    OSSynchronizeIO();result=kIOReturnSuccess;
                } else result=kIOReturnBadArgument;
                break;
            }
        }
    } else if(sel==3 && shape(a,0,12,0,4)) {
        uint32_t request[3];memcpy(request,a->structureInput,12);
        Surface *s=surfaceState.find(request[0]);unsigned slot=MaxSurfaces;
        for(unsigned i=0;i<MaxSurfaces;++i)if(maps[i].id==request[0] && request[0]){slot=i;break;}
        if(!s || slot==MaxSurfaces)result=kIOReturnNotFound;
        else if(request[1]&~3U)result=kIOReturnUnsupported;
        else {
            const bool readonly=(request[1]&1U)!=0;
            uint32_t &owned=readonly?maps[slot].cpuReaders:maps[slot].cpuWriters;
            uint32_t &total=readonly?s->cpuReaders:s->cpuWriters;
            if(!owned || !total || owned>total)result=kIOReturnBadArgument;
            else if(!readonly && publishSurfaceCPUStores(*s,s->clientMemory && s->clientTask!=owner)!=kIOReturnSuccess) {
                s->cpuQuarantined=true;result=kIOReturnError;
            }else {
                --owned;--total;uint32_t *control=(uint32_t *)s->control->getBytesNoCopy();
                if(!readonly)++control[2];OSSynchronizeIO();
                memcpy(a->structureOutput,control+2,4);result=kIOReturnSuccess;
            }
        }
    }
    IOLockUnlock(surfaceState.lock);return result;
}
static IOReturn openClient(IOService *service,IOUserClient *c,task_t t,void *security,UInt32 type,
                           OSDictionary *p,IOUserClient **out) {
    if(!out){if(c)c->release();return kIOReturnBadArgument;}*out=0;
    if(!c)return kIOReturnNoMemory;
    if(!c->initWithTask(t,security,type,p)){c->release();return kIOReturnNoMemory;}
    if(!c->attach(service)){c->release();return kIOReturnError;}
    if(!c->start(service)){c->detach(service);c->release();return kIOReturnError;}
    *out=c;return kIOReturnSuccess;
}
IOReturn IOSurfaceRoot::newUserClient(task_t t,void *s,UInt32 type,OSDictionary *p,IOUserClient **out) {
    if(!out)return kIOReturnBadArgument;
    *out=0;
    if(type)return openClient(this,new Tegra30SurfacePortClient,t,s,type,p,out);
    return openClient(this,new Tegra30SurfaceClient,t,s,type,p,out);
}

IOService *tegra30_create_surface_service() { return new IOCoreSurfaceRoot; }
#endif
