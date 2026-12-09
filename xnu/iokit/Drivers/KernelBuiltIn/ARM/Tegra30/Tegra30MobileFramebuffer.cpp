/* SPDX-License-Identifier: BSD-2-Clause
 * Surface-provider bridge only. DC/panel/IRQ lifetime belongs to Tegra30LCD.
 */
#include "../LCD/IOMobileFramebuffer.h"
#include "../LCD/LCDComposite.h"
#include "Tegra30Surface.h"
#if TEGRA30_LCD_COPY_RELEASE
#include "Tegra30DisplayCopyRelease.h"
#endif
#if TEGRA30_LCD_DIRECT_SCANOUT
#include "Tegra30DisplayLease.h"
#endif
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSData.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
extern "C" {
#include <pexpert/pexpert.h>
}
#if TEGRA30_FRAME_CAPTURE
void tegra30CaptureStartupFrame(IOService *,const LCD::Pixels &,uint64_t,uint64_t);
#endif
namespace {
struct FramePhaseTime {
    uint64_t &total,start;
    explicit FramePhaseTime(uint64_t &t):total(t),start(mach_absolute_time()) {}
    ~FramePhaseTime(){total+=mach_absolute_time()-start;}
};
}
class Tegra30CLCDFramebuffer : public AppleCLCD {
    OSDeclareDefaultStructors(Tegra30CLCDFramebuffer)
    IOService *surfaces;
    uint8_t *composition;
    uint32_t compositionBytes;
    uint32_t dotPitch;
    uint64_t presentedFrames,directFrames,copyTicks,composeTicks,presentTicks,lastCopyTicks;
    uint64_t snapshotAllocations,snapshotReuses,retainTicks,releaseTicks,attemptTicks,attemptCount;
    uint64_t sourceAcquireTicks,sourceRefreshTicks,snapshotCopyTicks;
    uint64_t gpuSnapshotFrames,gpuSnapshotTicks,snapshotAlphaTicks;
    uint64_t sourceScanoutFrames,scanoutAlphaTicks,blackSourceFrames;
    bool sourceScanoutActive;
    LCD::Pixels sourceScanoutPixels;
    struct FrameTimes {uint64_t frames,ticks[128];} startupTimes,recentTimes;
    struct FrameStage {uint64_t copy,compose,present,flags;};
    struct FrameStages {uint64_t frames;FrameStage entries[128];} startupStages,recentStages;
    IOBufferMemoryDescriptor *spareSnapshots[3];
    uint32_t spareSnapshotBytes[3];
    bool surfacesAttached,surfacesStarted,stateOwned,statePublished;
    struct RetainedFrame {
        MobileFB::Frame frame;
        struct Backing {
            uint32_t id;IOMemoryDescriptor *descriptor;
            IOBufferMemoryDescriptor *snapshot;uint32_t snapshotBytes;LCD::Pixels pixels;bool opaque;
            bool memoryPublished;
            uint32_t scanoutID,transaction;IOMemoryDescriptor *scanoutDescriptor;bool scanoutQuarantined;
        } backings[3];
        uint32_t transaction;
        uint64_t copyTime;
        bool copied;
        RetainedFrame *next;
    };
    // Copied planes own immutable snapshots. A directly scanned plane owns
    // an independent IOSurface read vote through replacement and cleanup.
    RetainedFrame displayed;
    bool displayedValid;
    RetainedFrame *cleanupFrames;
    bool release_backings(RetainedFrame *);
    bool drain_cleanup();
    bool handoff_source_scanout();
    bool direct_shape(const RetainedFrame &,unsigned) const;
    IOReturn allocate_snapshot(RetainedFrame *,unsigned);
    IOReturn copy_frame(RetainedFrame *);
    static IOReturn freeAction(OSObject *,void *,void *,void *,void *);
    IOReturn render_frame(const MobileFB::Frame &,const RetainedFrame &);
public:
    virtual bool init(OSDictionary *p=0) {
        surfaces=0;composition=0;compositionBytes=0;dotPitch=0;
        presentedFrames=directFrames=copyTicks=composeTicks=presentTicks=lastCopyTicks=0;
        snapshotAllocations=snapshotReuses=retainTicks=releaseTicks=attemptTicks=attemptCount=0;
        sourceAcquireTicks=sourceRefreshTicks=snapshotCopyTicks=0;
        gpuSnapshotFrames=gpuSnapshotTicks=snapshotAlphaTicks=0;
        sourceScanoutFrames=scanoutAlphaTicks=blackSourceFrames=0;sourceScanoutActive=false;
        bzero(&sourceScanoutPixels,sizeof(sourceScanoutPixels));
        bzero(&startupTimes,sizeof(startupTimes));bzero(&recentTimes,sizeof(recentTimes));
        bzero(&startupStages,sizeof(startupStages));bzero(&recentStages,sizeof(recentStages));
        bzero(spareSnapshots,sizeof(spareSnapshots));bzero(spareSnapshotBytes,sizeof(spareSnapshotBytes));
        bzero(&displayed,sizeof(displayed));displayedValid=false;cleanupFrames=0;
        surfacesAttached=surfacesStarted=stateOwned=statePublished=false;return AppleCLCD::init(p);
    }
    virtual void free();
    virtual IOService *probe(IOService *p,SInt32 *score) {
        int enabled=1;PE_parse_boot_argn("nexus7_mobilefb",&enabled,sizeof(enabled));
        return enabled==1?AppleCLCD::probe(p,score):0;
    }
protected:
    virtual bool start_surfaces();
    virtual void stop_surfaces();
    virtual bool reset_frame_state();
    virtual bool retains_scanout_surface() const {return false;}
    virtual bool retains_transaction(uint32_t) const;
    virtual IOReturn present_surface(task_t,uint32_t);
    virtual IOReturn present_layer_surface(task_t,uint32_t,uint32_t);
    virtual IOReturn wait_surface(task_t,uint32_t);
    virtual IOReturn present_frame(task_t,const MobileFB::Frame &);
    virtual bool publish_gpu_notifications() {
        return TegraDisplay::installDisplayNotifications(this,displayID,enqueueProducerSignal);
    }
    virtual void unpublish_gpu_notifications() {
        TegraDisplay::uninstallDisplayNotifications(this,displayID);
    }
    virtual IOReturn retain_frame(task_t,const MobileFB::Frame &,void **);
    virtual IOReturn present_retained_frame(void *);
#if TEGRA30_LCD_COPY_RELEASE
    virtual IOReturn prepare_retained_transaction(void *,uint32_t,bool &);
#endif
    virtual IOReturn present_retained_transaction(void *,uint32_t);
    virtual bool release_frame(void *);
    virtual uint32_t dot_pitch() const {return dotPitch;}
};
OSDefineMetaClassAndStructors(Tegra30CLCDFramebuffer,AppleCLCD)
bool Tegra30CLCDFramebuffer::start_surfaces() {
    using namespace TegraDisplay;
    // The files/conf-selected adapter reads the panel metadata from the LCD's
    // device-tree provider. Older trees may omit it; size/power/presentation
    // remain available while native density/area queries report NotFound.
    IOService *panel=lcd?lcd->getProvider():0;
    if(!panel)return false;
    OSData *pitch=OSDynamicCast(OSData,panel->getProperty("dot-pitch"));
    if(pitch) {
        if(pitch->getLength()!=sizeof(dotPitch))return false;
        memcpy(&dotPitch,pitch->getBytesNoCopy(),sizeof(dotPitch));
        if(!dotPitch || dotPitch>4096)return false;
    }
    /* A second surface/display owner is a startup error, not a reset request. */
    if(surfaceState.lock || !surfaceState.initialize())return false;
    stateOwned=true;
    if((uint64_t)mode.width*mode.height*4>0xffffffffULL)return false;
    compositionBytes=mode.width*mode.height*4;
    composition=(uint8_t *)IOMalloc(compositionBytes);
    if(!composition)return false;
    IOLockLock(surfaceState.lock);
#if TEGRA30_LCD_DIRECT_SCANOUT
    surfaceState.scanoutWidth=mode.width;surfaceState.scanoutHeight=mode.height;
#endif
    Geometry g={0,0,mode.width,mode.height,BGRA,4,mode.width*4,
        (mode.width*mode.height*4+4095)&~4095U};
    Surface *s=surfaceState.allocate(g);
    if(s)defaultSurface=s->id;
    IOLockUnlock(surfaceState.lock);
    if(!s)return false;
    surfaces=tegra30_create_surface_service();
    if(!surfaces || !surfaces->init())return false;
    surfacesAttached=surfaces->attach(lcd);
    if(!surfacesAttached)return false;
    surfacesStarted=surfaces->start(lcd);
    if(!surfacesStarted)return false;
    surfaces->setName("IOCoreSurfaceRoot");
    surfaceState.ready=true;statePublished=true;surfaces->registerService();return true;
}
void Tegra30CLCDFramebuffer::stop_surfaces() {
    if(!reset_frame_state())IOLog("[mobilefb] display backing cleanup remains pending\n");
    if(composition)IOFree(composition,compositionBytes);composition=0;dotPitch=0;
    if(surfacesStarted) {surfaces->terminate();surfacesStarted=false;}
    if(surfacesAttached) {surfaces->detach(lcd);surfacesAttached=false;}
    if(surfaces)surfaces->release();surfaces=0;
    if(stateOwned && !statePublished) {TegraDisplay::surfaceState.cleanup();stateOwned=false;}
    /* Shared surface backing may still be referenced by another IOKit client.
     * Keep the registry alive; never free a surface underneath a DMA consumer. */
}
IOReturn Tegra30CLCDFramebuffer::present_surface(task_t task,uint32_t id) {
    using namespace TegraDisplay;
    SurfaceReadLock read;IOReturn synchronized=read.acquire();
    if(synchronized!=kIOReturnSuccess)return synchronized;
    Surface *s=surfaceState.find(id);
    IOReturn error=kIOReturnNotFound;
    if(s && !surfaceState.access.allows((uintptr_t)task,id))error=kIOReturnNotPermitted;
    else if(s && s->cpuQuarantined)error=kIOReturnNotReady;
    else if(s && s->cpuWriters)error=kIOReturnBusy;
    else if(s) {
        error=refreshSurfaceBacking(*s);if(error!=kIOReturnSuccess)return error;
        LCD::Pixels pixels={s->pixels->getBytesNoCopy(),s->g.width,s->g.height,
            s->g.row,s->g.bytes,s->g.format};
        error=lcd->presentPixels(&pixels);
        if(!error)releaseConsole();
    }
    return error;
}
IOReturn Tegra30CLCDFramebuffer::wait_surface(task_t task,uint32_t id) {
    using namespace TegraDisplay;
    SurfaceReadLock read;IOReturn synchronized=read.acquire();
    if(synchronized!=kIOReturnSuccess)return synchronized;
    Surface *s=surfaceState.find(id);
    IOReturn error=!s?kIOReturnNotFound:
        !surfaceState.access.allows((uintptr_t)task,id)?kIOReturnNotPermitted:
        s->cpuQuarantined?kIOReturnNotReady:s->cpuWriters?kIOReturnBusy:kIOReturnSuccess;
    /* Producer completion/cache retirement and display workloop serialization
     * cover this wait. DC and persistent planes own independent pixel copies. */
    return error;
}
IOReturn Tegra30CLCDFramebuffer::present_layer_surface(task_t task,uint32_t id,uint32_t layer) {
    if(layer>2)return kIOReturnBadArgument;
    // Direct native swaps carry no rectangle. Support the panel-sized form
    // without inventing scaling/placement for that older API; SwapSetLayer
    // supplies explicit geometry for scaled planes.
    if(!TegraDisplay::surfaceState.lock)return kIOReturnNotReady;
    TegraDisplay::Geometry geometry;
    IOLockLock(TegraDisplay::surfaceState.lock);
    TegraDisplay::Surface *surface=TegraDisplay::surfaceState.find(id);
    IOReturn result=!surface?kIOReturnNotFound:
        !TegraDisplay::surfaceState.access.allows((uintptr_t)task,id)?kIOReturnNotPermitted:kIOReturnSuccess;
    if(result==kIOReturnSuccess)geometry=surface->g;
    IOLockUnlock(TegraDisplay::surfaceState.lock);
    if(result!=kIOReturnSuccess)return result;
    if(geometry.width!=mode.width || geometry.height!=mode.height)result=kIOReturnUnsupported;
    else {
        MobileFB::Frame frame;bzero(&frame,sizeof(frame));frame.changed=1U<<layer;
        frame.layers[layer].surface=id;
        MobileFB::Rect rectangle={0,0,geometry.width,geometry.height};
        frame.layers[layer].source=frame.layers[layer].dest=rectangle;
        // present_frame revalidates authorization and takes the actual hold.
        // Geometry is immutable and IDs never recycle: a root close between
        // lookup and acceptance can only fail, never select another backing.
        // Share retained/merged state with subsequent background-only swaps.
        result=present_frame(task,frame);
    }
    return result;
}
IOReturn Tegra30CLCDFramebuffer::retain_frame(task_t task,const MobileFB::Frame &frame,void **out) {
    FramePhaseTime phase(retainTicks);
    if(!out)return kIOReturnBadArgument;*out=0;
    if(!frame.changed || (frame.changed&~(MobileFB::LayerMask|MobileFB::BackgroundChanged)))
        return kIOReturnBadArgument;
    for(unsigned l=0;l<3;++l)
        if(frame.layers[l].surface && !(frame.changed&(1U<<l)))return kIOReturnBadArgument;
    RetainedFrame *owned=(RetainedFrame *)IOMalloc(sizeof(RetainedFrame));if(!owned)return kIOReturnNoMemory;
    bzero(owned,sizeof(*owned));owned->frame=frame;
    IOReturn result=kIOReturnSuccess;
    for(unsigned l=0;l<3;++l)if(frame.layers[l].surface) {
        if(!MobileFB::rectangle(frame.layers[l].dest,mode.width,mode.height)) {
            result=kIOReturnBadArgument;break;
        }
        TegraDisplay::Geometry geometry;
        result=TegraDisplay::retainOwnedSurfaceUse((uintptr_t)task,frame.layers[l].surface,
            owned->backings[l].descriptor,geometry);
        if(result!=kIOReturnSuccess)break;
        owned->backings[l].id=frame.layers[l].surface;
        IOBufferMemoryDescriptor *pixels=(IOBufferMemoryDescriptor *)owned->backings[l].descriptor;
        LCD::Pixels input={pixels->getBytesNoCopy(),geometry.width,geometry.height,geometry.row,geometry.bytes,geometry.format};
        if(!LCD::validLayer(input,frame.layers[l])) {result=kIOReturnBadArgument;break;}
        owned->backings[l].pixels=input;
    }
    if(result==kIOReturnSuccess)*out=owned;
    else if(!release_frame(owned))*out=owned; // preserve incomplete cleanup ownership
    return result;
}
bool Tegra30CLCDFramebuffer::release_backings(RetainedFrame *owned) {
    if(!owned)return true;
    for(unsigned l=0;l<3;++l) {
        const bool sourceSnapshot=owned->backings[l].scanoutID!=0;
        if(owned->backings[l].id) {
            if(!TegraDisplay::releaseSurfaceGPUUse(owned->backings[l].id,owned->backings[l].descriptor))return false;
            owned->backings[l].id=0;owned->backings[l].descriptor=0;
        }
#if TEGRA30_LCD_DIRECT_SCANOUT
        if(sourceSnapshot) {
            if(owned->backings[l].scanoutQuarantined && lcd->retainsScanoutMemory(owned->backings[l].snapshot))return false;
            if(!TegraDisplay::releaseSurfaceScanoutRead(owned->backings[l].scanoutID,
                owned->backings[l].scanoutDescriptor))return false;
            owned->backings[l].scanoutID=owned->backings[l].transaction=0;
            owned->backings[l].scanoutDescriptor=0;owned->backings[l].scanoutQuarantined=false;
        }
#endif
        // Only retired immutable snapshots enter the spare slot. The image
        // still owned by displayed is never offered to a new producer copy.
        if(owned->backings[l].snapshot) {
            // DC may still retain either candidate after a failed latch.
            // A retained descriptor stays immutable even when this swap fails.
            if(sourceSnapshot || owned->backings[l].snapshot->getRetainCount()!=1 ||
               owned->backings[l].snapshotBytes>compositionBytes ||
               (spareSnapshots[l] && spareSnapshotBytes[l]>=owned->backings[l].snapshotBytes))
                owned->backings[l].snapshot->release();
            else {
                if(spareSnapshots[l])spareSnapshots[l]->release();
                spareSnapshots[l]=owned->backings[l].snapshot;
                spareSnapshotBytes[l]=owned->backings[l].snapshotBytes;
            }
        }
        owned->backings[l].snapshot=0;owned->backings[l].snapshotBytes=0;
    }
    return true;
}
bool Tegra30CLCDFramebuffer::release_frame(void *token) {
    FramePhaseTime phase(releaseTicks);
    RetainedFrame *owned=(RetainedFrame *)token;if(!owned)return true;
    if(!release_backings(owned))return false;
    IOFree(owned,sizeof(*owned));return true;
}
bool Tegra30CLCDFramebuffer::drain_cleanup() {
    while(cleanupFrames) {
        RetainedFrame *next=cleanupFrames->next;
        if(!release_frame(cleanupFrames))return false;
        cleanupFrames=next;
    }
    return true;
}
bool Tegra30CLCDFramebuffer::reset_frame_state() {
    // Invalidate before cleanup: even an invariant failure cannot let a new
    // display client inherit another client's old plane content.
    displayedValid=false;
    if(!handoff_source_scanout())return false;
    if(!release_backings(&displayed) || !drain_cleanup())return false;
    for(unsigned l=0;l<3;++l) {
        if(spareSnapshots[l])spareSnapshots[l]->release();
        spareSnapshots[l]=0;spareSnapshotBytes[l]=0;
    }
    bzero(&displayed,sizeof(displayed));return true;
}
bool Tegra30CLCDFramebuffer::handoff_source_scanout() {
    if(!sourceScanoutActive)return true;
    // Detach/power handoff preserves the last image in LCD-owned storage.
    // The source read vote stays live until this replacement has latched.
#if TEGRA30_LCD_GPU_HANDOFF && TEGRA30_LCD_DIRECT_SCANOUT
    bool found=false;
    for(unsigned l=0;l<3;++l)if(displayed.backings[l].scanoutID &&
        displayed.backings[l].pixels.address==sourceScanoutPixels.address) {
        found=true;
        if(displayed.backings[l].memoryPublished &&
           TegraDisplay::refreshSurfaceScanoutCPU(displayed.backings[l].scanoutID,
               displayed.backings[l].scanoutDescriptor)!=kIOReturnSuccess)return false;
        break;
    }
    if(!found)return false;
#endif
    if(lcd->presentPixels(&sourceScanoutPixels,0)!=kIOReturnSuccess)return false;
    sourceScanoutActive=false;bzero(&sourceScanoutPixels,sizeof(sourceScanoutPixels));return true;
}
bool Tegra30CLCDFramebuffer::retains_transaction(uint32_t id) const {
    if(!id)return false;
    for(unsigned l=0;l<3;++l)if(displayed.backings[l].scanoutID && displayed.backings[l].transaction==id)return true;
    return false;
}
IOReturn Tegra30CLCDFramebuffer::present_retained_transaction(void *token,uint32_t transaction) {
    if(!token)return kIOReturnBadArgument;
    ((RetainedFrame *)token)->transaction=transaction;return present_retained_frame(token);
}
IOReturn Tegra30CLCDFramebuffer::freeAction(OSObject *object,void *,void *,void *,void *) {
    Tegra30CLCDFramebuffer *framebuffer=(Tegra30CLCDFramebuffer *)object;
    if(!framebuffer->reset_frame_state())return kIOReturnError;
    framebuffer->AppleCLCD::free();return kIOReturnSuccess;
}
void Tegra30CLCDFramebuffer::free() {
    // Public runAction serializes the ownership check through base shutdown.
    // Keep the loop alive after the action frees this framebuffer object.
    IOWorkLoop *workloop=getWorkLoop();IOReturn result;
    if(workloop) {
        workloop->retain();result=workloop->runAction(freeAction,this);workloop->release();
    }else result=freeAction(this,0,0,0,0);
    if(result!=kIOReturnSuccess)
        IOLog("[mobilefb] retaining framebuffer after incomplete backing cleanup\n");
}
#if TEGRA30_LCD_COPY_RELEASE
IOReturn Tegra30CLCDFramebuffer::prepare_retained_transaction(void *token,uint32_t transaction,bool &released) {
    released=false;RetainedFrame *owned=(RetainedFrame *)token;
    if(!owned)return kIOReturnBadArgument;
    owned->transaction=transaction;
    if(!drain_cleanup())return kIOReturnError;
    if(!owned->copied) {
        const uint64_t start=mach_absolute_time();
        IOReturn result=copy_frame(owned);owned->copyTime+=mach_absolute_time()-start;
        if(result!=kIOReturnSuccess)return result;
    }
    uint32_t ids[3];IOMemoryDescriptor *backings[3];
    for(unsigned i=0;i<3;++i) {
        if(owned->backings[i].scanoutID)return kIOReturnNotReady;
        ids[i]=owned->backings[i].id;backings[i]=owned->backings[i].descriptor;
    }
    const IOReturn result=TegraDisplay::releaseCopiedProducerUses(ids,backings);
    for(unsigned i=0;i<3;++i) {owned->backings[i].id=ids[i];owned->backings[i].descriptor=backings[i];}
    released=result==kIOReturnSuccess;return result;
}
#endif
IOReturn Tegra30CLCDFramebuffer::present_retained_frame(void *token) {
    FramePhaseTime phase(attemptTicks);++attemptCount;
    RetainedFrame *owned=(RetainedFrame *)token;
    if(!owned)return kIOReturnBadArgument;
    if(!drain_cleanup())return kIOReturnError;
    if(!displayedValid && !release_backings(&displayed))return kIOReturnError;
    IOReturn result=kIOReturnSuccess;
    if(!owned->copied) {
        const uint64_t copyStart=mach_absolute_time();
        result=copy_frame(owned);owned->copyTime+=mach_absolute_time()-copyStart;
        if(result!=kIOReturnSuccess)return result;
    }
    lastCopyTicks=owned->copyTime;
    RetainedFrame merged;bzero(&merged,sizeof(merged));
    if(displayedValid)merged=displayed;
    else merged.frame.background=0xff000000U;
    const uint32_t changed=owned->frame.changed;
    if(changed&MobileFB::BackgroundChanged)merged.frame.background=owned->frame.background;
    for(unsigned l=0;l<3;++l)if(changed&(1U<<l)) {
        merged.frame.layers[l]=owned->frame.layers[l];
        merged.backings[l]=owned->backings[l];
    }
    // Merge at actual presentation, not SwapEnd acceptance: another ready
    // connection may have displayed a newer plane while this request waited.
    // References above are borrowed under the LCD gate from displayed/owned.
    // CA detaches all planes before RequestPowerChange(false), and also
    // during startup. This releases producer storage; the LCD already owns
    // the last image and can keep it until power-off or a new pixel update.
    // Explicit background-only changes still paint a solid-color frame.
    const bool paints=MobileFB::paintsFrame(merged.frame,changed);
    result=paints?render_frame(merged.frame,merged):
        handoff_source_scanout()?kIOReturnSuccess:kIOReturnError;
    if(result!=kIOReturnSuccess) {
        for(unsigned l=0;l<3;++l)if(owned->backings[l].scanoutID)owned->backings[l].scanoutQuarantined=true;
        return result;
    }
    for(unsigned l=0;l<3;++l)if(changed&(1U<<l)) {
        // Move only the snapshot into displayed state. The request keeps its
        // original producer vote through cleanup, together with the replaced
        // snapshot. A reused IOSurface cannot mutate unchanged display planes.
        IOBufferMemoryDescriptor *old=displayed.backings[l].snapshot;
        uint32_t oldBytes=displayed.backings[l].snapshotBytes;
        const uint32_t oldScanoutID=displayed.backings[l].scanoutID,oldTransaction=displayed.backings[l].transaction;
        IOMemoryDescriptor *oldScanoutDescriptor=displayed.backings[l].scanoutDescriptor;
        const bool oldQuarantined=displayed.backings[l].scanoutQuarantined;
        displayed.backings[l].snapshot=owned->backings[l].snapshot;
        displayed.backings[l].snapshotBytes=owned->backings[l].snapshotBytes;
        displayed.backings[l].pixels=owned->backings[l].pixels;
        displayed.backings[l].opaque=owned->backings[l].opaque;
        displayed.backings[l].memoryPublished=owned->backings[l].memoryPublished;
        displayed.backings[l].scanoutID=owned->backings[l].scanoutID;
        displayed.backings[l].scanoutDescriptor=owned->backings[l].scanoutDescriptor;
        displayed.backings[l].transaction=owned->backings[l].transaction;
        displayed.backings[l].scanoutQuarantined=owned->backings[l].scanoutQuarantined;
        owned->backings[l].snapshot=old;
        owned->backings[l].snapshotBytes=oldBytes;
        owned->backings[l].scanoutID=oldScanoutID;owned->backings[l].transaction=oldTransaction;
        owned->backings[l].scanoutDescriptor=oldScanoutDescriptor;owned->backings[l].scanoutQuarantined=oldQuarantined;
    }
    displayed.frame=merged.frame;
    displayed.frame.changed=MobileFB::LayerMask|MobileFB::BackgroundChanged;
    displayedValid=true;return kIOReturnSuccess;
}
IOReturn Tegra30CLCDFramebuffer::present_frame(task_t task,const MobileFB::Frame &frame) {
    void *token=0;IOReturn result=retain_frame(task,frame,&token);
    if(result==kIOReturnSuccess)result=present_retained_frame(token);
    if(token && !release_frame(token)) {
        // This synchronous internal entry has no user-client pending token.
        // Keep cleanup records on the provider instead of losing ownership.
        RetainedFrame *owned=(RetainedFrame *)token;
        owned->next=cleanupFrames;cleanupFrames=owned;
        if(result==kIOReturnSuccess)result=kIOReturnError;
    }
    return result;
}
bool Tegra30CLCDFramebuffer::direct_shape(const RetainedFrame &owned,unsigned plane) const {
#if TEGRA30_LCD_DIRECT_SCANOUT
    const MobileFB::Layer &layer=owned.frame.layers[plane];
    if(!layer.surface || layer.rotation || layer.source.x || layer.source.y || layer.dest.x || layer.dest.y ||
       layer.source.w!=mode.width || layer.source.h!=mode.height || layer.dest.w!=mode.width || layer.dest.h!=mode.height ||
       owned.backings[plane].pixels.format!=LCD::BGRA)return false;
    for(unsigned l=0;l<3;++l)if(l!=plane) {
        const uint32_t id=owned.frame.changed&(1U<<l)?owned.frame.layers[l].surface:
            displayedValid?displayed.frame.layers[l].surface:0;
        if(id)return false;
    }
    return true;
#else
    (void)owned;(void)plane;return false;
#endif
}
IOReturn Tegra30CLCDFramebuffer::allocate_snapshot(RetainedFrame *owned,unsigned l) {
    using namespace TegraDisplay;
    if(!owned->backings[l].snapshot) {
        const MobileFB::Rect &source=owned->frame.layers[l].source;
        const uint64_t bytes=(uint64_t)source.w*source.h*LCD::colorElement(owned->backings[l].pixels.format);
        if(!bytes || bytes>MaxBytes)return kIOReturnBadArgument;
        if(spareSnapshots[l] && spareSnapshotBytes[l]>=bytes) {
            owned->backings[l].snapshot=spareSnapshots[l];owned->backings[l].snapshotBytes=spareSnapshotBytes[l];
            spareSnapshots[l]=0;spareSnapshotBytes[l]=0;++snapshotReuses;
        } else {
#if TEGRA30_FRAME_CAPTURE
            const uint64_t allocationStart=mach_absolute_time();
#endif
            // Full BGRA snapshots can also serve as immutable DC scanout.
            // Fall back to ordinary pages if contiguous allocation fails.
            const unsigned contiguous=bytes==compositionBytes && owned->backings[l].pixels.format==LCD::BGRA?
                (kIOMemoryPhysicallyContiguous|kIOMapCopybackCache):0;
            owned->backings[l].snapshot=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut|contiguous,(uint32_t)bytes,4096);
            if(!owned->backings[l].snapshot && contiguous)
                owned->backings[l].snapshot=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,(uint32_t)bytes,4096);
            owned->backings[l].snapshotBytes=(uint32_t)bytes;++snapshotAllocations;
#if TEGRA30_FRAME_CAPTURE
            uint64_t ns;(absolutetime_to_nanoseconds)(mach_absolute_time()-allocationStart,&ns);
            IOLog("[lcd-startup] snapshot allocation=%llu bytes=%u duration-us=%llu\n",
                snapshotAllocations,(unsigned)bytes,ns/1000);
#endif
        }
        if(!owned->backings[l].snapshot || !owned->backings[l].snapshot->getBytesNoCopy())return kIOReturnNoMemory;
    }
    return kIOReturnSuccess;
}
IOReturn Tegra30CLCDFramebuffer::copy_frame(RetainedFrame *owned) {
    using namespace TegraDisplay;
    if(owned->copied)return kIOReturnSuccess;
#if TEGRA30_LCD_DIRECT_SCANOUT
    const uint32_t background=owned->frame.changed&MobileFB::BackgroundChanged?owned->frame.background:
        displayedValid?displayed.frame.background:0xff000000U;
#endif
    bool sources=false,potentialDirect[3]={false,false,false};
    for(unsigned l=0;l<3;++l)sources|=owned->frame.layers[l].surface!=0;
    if(!sources) {owned->copied=true;return kIOReturnSuccess;}
    // Ordinary snapshots allocate outside producer locks. A full-size direct
    // candidate needs no spare image; allocate its fallback only if rejected.
    for(unsigned l=0;l<3;++l)if(owned->frame.layers[l].surface) {
        potentialDirect[l]=direct_shape(*owned,l);
#if TEGRA30_LCD_COPY_RELEASE
        potentialDirect[l]=false;
#endif
        if(!potentialDirect[l]) {
            IOReturn result=allocate_snapshot(owned,l);if(result!=kIOReturnSuccess)return result;
        }
    }
    const uint64_t acquireStart=mach_absolute_time();
    SurfaceReadLock read;IOReturn error=read.acquire(false);
    sourceAcquireTicks+=mach_absolute_time()-acquireStart;
    if(error!=kIOReturnSuccess)return error;
    LCD::Pixels inputs[3];bzero(inputs,sizeof(inputs));
    bool gpuCandidate[3]={false,false,false};Geometry geometries[3];
    // Validate all live sources before copying or rebasing any rectangle.
    for(unsigned l=0;l<3;++l)if(owned->frame.layers[l].surface) {
        Surface *s=surfaceState.find(owned->frame.layers[l].surface);
        if(!s || s->id!=owned->backings[l].id || s->pixels!=owned->backings[l].descriptor)return kIOReturnNotFound;
        if(s->cpuQuarantined || s->cpuWriters)return s->cpuQuarantined?kIOReturnNotReady:kIOReturnBusy;
        const MobileFB::Rect &crop=owned->frame.layers[l].source;
        bool directSource=owned->backings[l].scanoutID!=0;
#if TEGRA30_LCD_DIRECT_SCANOUT
        if(!directSource && potentialDirect[l] && s->scanoutCapable && !s->clientMemory &&
           s->g.width==mode.width && s->g.height==mode.height && s->g.row==mode.width*4) {
            const bool black=LCD::blackBackground(background);
            bool memoryPublished=false;
#if TEGRA30_LCD_GPU_HANDOFF && TEGRA30_LCD_DIRECT_SCANOUT
            // GPU acquisition published CPU stores before launch. The read
            // coordinator has now proven completion; LCD is another RAM
            // consumer, so no CPU invalidation is needed for a black direct
            // plane. Preserve the flag until an actual CPU pixel read.
            memoryPublished=s->gpuCacheInvalid;
#endif
            if(!black || !memoryPublished) {
                const uint64_t refreshStart=mach_absolute_time();
                error=refreshSurfaceBacking(*s);sourceRefreshTicks+=mach_absolute_time()-refreshStart;
                if(error!=kIOReturnSuccess)return error;
            }
            const LCD::Pixels pixels={s->pixels->getBytesNoCopy(),s->g.width,s->g.height,s->g.row,s->g.bytes,s->g.format};
            bool opaque=false;
            if(!black) {
                const uint64_t alphaStart=mach_absolute_time();opaque=LCD::opaque(pixels);
                scanoutAlphaTicks+=mach_absolute_time()-alphaStart;
            }
            if(black || opaque) {
                error=retainSurfaceScanoutReadLocked(s->id,s->pixels);if(error!=kIOReturnSuccess)return error;
                if(owned->backings[l].snapshot)owned->backings[l].snapshot->release();
                s->pixels->retain();owned->backings[l].snapshot=s->pixels;
                owned->backings[l].snapshotBytes=compositionBytes;owned->backings[l].pixels=pixels;
                // Keep actual opacity separate: a later background-only
                // color change must blend this same immutable retained image.
                owned->backings[l].opaque=opaque;owned->backings[l].scanoutID=s->id;
                owned->backings[l].memoryPublished=memoryPublished;
                owned->backings[l].scanoutDescriptor=s->pixels;owned->backings[l].transaction=owned->transaction;
                directSource=true;
            }
        }
#endif
#if TEGRA30_LCD_GPU_SNAPSHOT
        gpuCandidate[l]=!directSource && !s->clientMemory && s->g.format==BGRA && !crop.x && !crop.y &&
            crop.w==mode.width && crop.h==mode.height && s->g.width==crop.w && s->g.height==crop.h &&
            s->g.row==crop.w*4 && s->g.bytes==compositionBytes;
#else
        (void)crop;
#endif
        geometries[l]=s->g;
        if(!directSource && !owned->backings[l].snapshot) {
            error=allocate_snapshot(owned,l);if(error!=kIOReturnSuccess)return error;
        }
        if(!gpuCandidate[l] && !directSource) {
            const uint64_t refreshStart=mach_absolute_time();
            error=refreshSurfaceBacking(*s);
            sourceRefreshTicks+=mach_absolute_time()-refreshStart;
            if(error!=kIOReturnSuccess)return error;
        }
        LCD::Pixels p={s->pixels->getBytesNoCopy(),s->g.width,s->g.height,s->g.row,s->g.bytes,s->g.format};
        if(!LCD::validLayer(p,owned->frame.layers[l]))return kIOReturnBadArgument;
        inputs[l]=p;
    }
    for(unsigned l=0;l<3;++l)if(inputs[l].address) {
        if(owned->backings[l].scanoutID)continue;
        MobileFB::Rect &source=owned->frame.layers[l].source;
        const uint32_t element=LCD::colorElement(inputs[l].format),row=source.w*element;
        uint8_t *to=(uint8_t *)owned->backings[l].snapshot->getBytesNoCopy();
        const uint8_t *from=(const uint8_t *)inputs[l].address+source.y*inputs[l].rowBytes+source.x*element;
        LCD::Pixels crop={from,source.w,source.h,inputs[l].rowBytes,
            (source.h-1)*inputs[l].rowBytes+row,inputs[l].format};
        const uint64_t snapshotStart=mach_absolute_time();
        LCD::Pixels pixels={to,source.w,source.h,row,row*source.h,inputs[l].format};
        bool gpuCopied=false;
        if(gpuCandidate[l]) {
            uint64_t alphaTicks=0;
            bool needOpacity=true;
#if TEGRA30_LCD_COPY_RELEASE
            // Premultiplied BGRA over black has the same displayed RGB at
            // every alpha. Keep alpha intact for a later colored background.
            needOpacity=!(direct_shape(*owned,l) && LCD::blackBackground(background));
#endif
            error=read.copySnapshot(owned->backings[l].id,owned->backings[l].descriptor,
                owned->backings[l].snapshot,geometries[l],owned->backings[l].opaque,alphaTicks,needOpacity);
            if(error==kIOReturnSuccess) {
                gpuSnapshotTicks+=mach_absolute_time()-snapshotStart;++gpuSnapshotFrames;
                snapshotAlphaTicks+=alphaTicks;gpuCopied=true;
            }else if(error==kIOReturnUnsupported) {
                Surface *s=surfaceState.find(owned->backings[l].id);
                if(!s || s->pixels!=owned->backings[l].descriptor)return kIOReturnNotFound;
                const uint64_t refreshStart=mach_absolute_time();
                error=refreshSurfaceBacking(*s);sourceRefreshTicks+=mach_absolute_time()-refreshStart;
                if(error!=kIOReturnSuccess)return error;
            }else return error;
        }
        if(!gpuCopied)owned->backings[l].opaque=LCD::snapshot(to,row,crop);
        snapshotCopyTicks+=mach_absolute_time()-snapshotStart;
        owned->backings[l].pixels=pixels;source.x=source.y=0;
    }
    owned->copied=true;return kIOReturnSuccess;
}
IOReturn Tegra30CLCDFramebuffer::render_frame(const MobileFB::Frame &f,const RetainedFrame &owned) {
    using namespace TegraDisplay;
    if(!composition)return kIOReturnNotReady;
    LCD::Pixels inputs[3];bzero(inputs,sizeof(inputs));
    IOReturn error=kIOReturnSuccess;unsigned planes=0,first=0;
    for(unsigned l=0;l<3;++l)if(f.layers[l].surface) {
        if(!owned.backings[l].snapshot) {error=kIOReturnNotReady;break;}
        const LCD::Pixels &p=owned.backings[l].pixels;
        if(!LCD::validLayer(p,f.layers[l]) ||
           !MobileFB::rectangle(f.layers[l].dest,mode.width,mode.height)) {error=kIOReturnBadArgument;break;}
        inputs[l]=p;
        ++planes;first=l;
    }
    /* Validate every plane before touching the retained last displayed frame. */
    if(!error) {
        const uint64_t begin=mach_absolute_time();
        const MobileFB::Layer &plane=f.layers[first];
        bool privateBlack=false;
#if TEGRA30_LCD_COPY_RELEASE
        privateBlack=LCD::blackBackground(f.background) && inputs[first].format==LCD::BGRA &&
            owned.backings[first].snapshot && !owned.backings[first].scanoutID &&
            owned.backings[first].snapshotBytes==compositionBytes &&
            inputs[first].address==owned.backings[first].snapshot->getBytesNoCopy();
#endif
        const bool direct=planes==1 && !plane.rotation && !plane.dest.x && !plane.dest.y &&
            plane.dest.w==mode.width && plane.dest.h==mode.height &&
            plane.source.w==mode.width && plane.source.h==mode.height &&
            (owned.backings[first].opaque || privateBlack ||
             (owned.backings[first].scanoutID && LCD::blackBackground(f.background)));
        static int trace=-1;
        if(trace<0) {trace=0;PE_parse_boot_argn("nexus7_setup_trace",&trace,sizeof(trace));}
#if TEGRA30_LCD_GPU_HANDOFF && TEGRA30_LCD_DIRECT_SCANOUT
        if(!direct || trace)for(unsigned l=0;l<3;++l)if(inputs[l].address && owned.backings[l].memoryPublished) {
            error=refreshSurfaceScanoutCPU(owned.backings[l].scanoutID,owned.backings[l].scanoutDescriptor);
            if(error!=kIOReturnSuccess)return error;
        }
#endif
        LCD::Pixels out={composition,mode.width,mode.height,mode.width*4,compositionBytes,LCD::BGRA};
        if(direct)out=inputs[first];
        else {
            LCD::background(composition,mode.width*mode.height,f.background);
            for(unsigned l=0;l<3;++l)if(inputs[l].address)LCD::blend(composition,mode.width*4,inputs[l],f.layers[l]);
        }
        const uint64_t composed=mach_absolute_time();
        error=lcd->presentPixels(&out,direct?owned.backings[first].snapshot:0,
            direct && owned.backings[first].memoryPublished);
        if(!error) {
            const uint64_t finished=mach_absolute_time();
            sourceScanoutActive=direct && owned.backings[first].scanoutID;
            if(sourceScanoutActive) {
                sourceScanoutPixels=out;++sourceScanoutFrames;
                if(!owned.backings[first].opaque)++blackSourceFrames;
            }
            else bzero(&sourceScanoutPixels,sizeof(sourceScanoutPixels));
            releaseConsole();++presentedFrames;if(direct)++directFrames;
#if TEGRA30_FRAME_CAPTURE
#if TEGRA30_LCD_GPU_HANDOFF && TEGRA30_LCD_DIRECT_SCANOUT
            if(direct && owned.backings[first].memoryPublished)
                error=refreshSurfaceScanoutCPU(owned.backings[first].scanoutID,owned.backings[first].scanoutDescriptor);
            if(error==kIOReturnSuccess)
#endif
            tegra30CaptureStartupFrame(this,out,presentedFrames,finished);
            // A diagnostic read failure cannot turn a confirmed display latch
            // into a failed swap and release the new scanout's ownership.
            error=kIOReturnSuccess;
#endif
            // Retain exact presentation completion times for short transitions.
            // Reading these after an animation avoids per-frame IPC sampling.
            recentTimes.frames=presentedFrames;
            recentTimes.ticks[(presentedFrames-1)&127U]=finished;
            uint64_t flags=(uint64_t(planes)<<8)|(direct?1U:0U)|(sourceScanoutActive?8U:0U);
            for(unsigned l=0;l<3;++l)if(inputs[l].address) {
                const MobileFB::Layer &layer=f.layers[l];
                if(layer.rotation)flags|=2;
                if((layer.rotation?layer.source.h:layer.source.w)!=layer.dest.w ||
                   (layer.rotation?layer.source.w:layer.source.h)!=layer.dest.h)flags|=4;
            }
            FrameStage stage={lastCopyTicks,composed-begin,finished-composed,flags};
            recentStages.frames=presentedFrames;recentStages.entries[(presentedFrames-1)&127U]=stage;
            if(presentedFrames<=128) {
                startupTimes.frames=presentedFrames;startupTimes.ticks[presentedFrames-1]=finished;
                startupStages.frames=presentedFrames;startupStages.entries[presentedFrames-1]=stage;
            }
            copyTicks+=lastCopyTicks;composeTicks+=composed-begin;presentTicks+=finished-composed;
            // Cumulative phase timings allow native UI measurements without
            // logging or copying the scanout on each animation frame.
            if(presentedFrames<=4 || !(presentedFrames&7U)) {
                uint64_t ns;
                setProperty("IOMFBRecentFrameTimes",&recentTimes,sizeof(recentTimes));
                setProperty("IOMFBRecentFrameStages",&recentStages,sizeof(recentStages));
                if(presentedFrames<=128) {
                    setProperty("IOMFBStartupFrameTimes",&startupTimes,sizeof(startupTimes));
                    setProperty("IOMFBStartupFrameStages",&startupStages,sizeof(startupStages));
                }
                setProperty("IOMFBPresentAttempts",attemptCount,64);
                (absolutetime_to_nanoseconds)(retainTicks,&ns);setProperty("IOMFBRetainTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(releaseTicks,&ns);setProperty("IOMFBReleaseTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(attemptTicks,&ns);setProperty("IOMFBAttemptTimeNS",ns,64);
                setProperty("IOMFBPresentedFrames",presentedFrames,64);
                setProperty("IOMFBDirectFrames",directFrames,64);
                setProperty("IOMFBSnapshotAllocations",snapshotAllocations,64);
                setProperty("IOMFBSnapshotReuses",snapshotReuses,64);
                (absolutetime_to_nanoseconds)(finished,&ns);setProperty("IOMFBLastFrameTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(copyTicks,&ns);setProperty("IOMFBSourceCopyTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(sourceAcquireTicks,&ns);setProperty("IOMFBSourceAcquireTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(sourceRefreshTicks,&ns);setProperty("IOMFBSourceRefreshTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(snapshotCopyTicks,&ns);setProperty("IOMFBSnapshotCopyTimeNS",ns,64);
                setProperty("IOMFBGPUSnapshotFrames",gpuSnapshotFrames,64);
                setProperty("IOMFBSourceScanoutFrames",sourceScanoutFrames,64);
                (absolutetime_to_nanoseconds)(scanoutAlphaTicks,&ns);setProperty("IOMFBSourceScanoutAlphaTimeNS",ns,64);
                setProperty("IOMFBSourceBlackBackgroundFrames",blackSourceFrames,64);
                (absolutetime_to_nanoseconds)(gpuSnapshotTicks,&ns);setProperty("IOMFBGPUSnapshotTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(snapshotAlphaTicks,&ns);setProperty("IOMFBSnapshotAlphaTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(composeTicks,&ns);setProperty("IOMFBComposeTimeNS",ns,64);
                (absolutetime_to_nanoseconds)(presentTicks,&ns);setProperty("IOMFBPresentTimeNS",ns,64);
            }
        }
        static unsigned diagnostics;
        if(!error && trace && diagnostics++<8) {
            unsigned colored=0;
            for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
                const uint8_t *p=(const uint8_t *)out.address+(y*mode.height/32)*out.rowBytes+
                    (x*mode.width/32)*LCD::colorElement(out.format);
                if(LCD::colorLane(p,out.format,0) || LCD::colorLane(p,out.format,1) || LCD::colorLane(p,out.format,2))++colored;
            }
            IOLog("[mobilefb] frame=%u bg=%x changed=%x colored=%u/1024\n",
                diagnostics,f.background,f.changed,colored);
            for(unsigned l=0;l<3;++l)if(inputs[l].address) {
                const LCD::Pixels &p=inputs[l];const MobileFB::Layer &plane=f.layers[l];
                unsigned nonblack=0;
                for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
                    const uint8_t *pixel=(const uint8_t *)p.address+(y*p.height/32)*p.rowBytes+
                        (x*p.width/32)*LCD::colorElement(p.format);
                    if(LCD::colorLane(pixel,p.format,0) || LCD::colorLane(pixel,p.format,1) ||
                       LCD::colorLane(pixel,p.format,2))++nonblack;
                }
                IOLog("[mobilefb] plane%u id=%u size=%ux%u src=%u,%u,%u,%u dst=%u,%u,%u,%u rotation=%u colored=%u/1024\n",
                    l,plane.surface,p.width,p.height,plane.source.x,plane.source.y,plane.source.w,plane.source.h,
                    plane.dest.x,plane.dest.y,plane.dest.w,plane.dest.h,plane.rotation,nonblack);
            }
        }
    }
    return error;
}
/* AppleARMPE still calls this legacy publication hook. New display publication
 * is by IOKit matching after Tegra30LCD has validated/initialized hardware. */
void tegra30_register_display(IOService *) {}
