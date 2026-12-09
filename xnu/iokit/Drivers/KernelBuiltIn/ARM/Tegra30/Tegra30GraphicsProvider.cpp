/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 IOAcceleratorES provider boundary.
 *
 * MMIO mapping is a prerequisite, not accelerator readiness. Publication
 * also requires GPU ownership and real DMA/completion support.
 */
#include "Tegra30Graphics.h"
#include "Tegra30GraphicsABI.h"
#include "Tegra30Host1x.h"
#include "Tegra30GR3D.h"
#include "Tegra30DMA.h"
#include "Tegra30SMMUDomain.h"
#include "Tegra30GraphicsImports.h"
#include "Tegra30DataBuffers.h"
#include "Tegra30SurfaceDMA.h"
#include "Tegra30Surface.h"
#include "Tegra30RenderQueue.h"
#if TEGRA30_LCD_GPU_SNAPSHOT
#include "Tegra30DisplaySnapshot.h"
#include "../LCD/LCDPixels.h"
#endif
#include "Tegra30ProgramInput.h"
#if TEGRA30_PROGRAM_BATCH
#include "Tegra30ProgramBatchInput.h"
#include "Tegra30ProgramPending.h"
#if TEGRA30_PROGRAM_CATALOG
#include "Tegra30ProgramCatalog.h"
#endif
#endif
#if TEGRA30_GPU_INTERRUPT
#include "Tegra30GraphicsInterrupt.h"
#endif
#include "Tegra30GPUControl.h"
#if TEGRA30_GPU_COMMAND_WC
#include "Tegra30GPUCommandMemory.h"
#endif
#if TEGRA30_GPU_BUFFER_BENCH
#include "Tegra30GPUBufferBenchmark.h"
#endif
#if TEGRA30_MC_SHARED_OWNERSHIP
#include "Tegra30MCSharedOwnership.h"
#endif
#if TEGRA30_GRAPHICS_CLOCKS
#include "Tegra30GraphicsClockPolicy.h"
#endif
#include <libkern/OSAtomic.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#if TEGRA30_PROFILE
#include <pexpert/arm/tegra30_profile.h>
#endif

extern "C" int printf(const char *, ...);
#if TEGRA30_GPU_COMMAND_WC
static const IOOptionBits CommandCacheMode=kIOMapWriteCombineCache;
#else
static const IOOptionBits CommandCacheMode=kIOMapCopybackCache;
#endif

// Read-only startup evidence survives interleaved SMP boot console output.
// 100 means publication after the real OP_DONE probe, not rendered pixels.
static unsigned gpuStartupStage,gpuStartupFence;
static unsigned gpuRenderSubmissions,gpuRenderCompletions,gpuRenderFence;
static SYSCTL_UINT(_debug,OID_AUTO,tegra_gpu_startup_stage,
    CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&gpuStartupStage,0,"GPU startup phase (100 = published)");
static SYSCTL_UINT(_debug,OID_AUTO,tegra_gpu_startup_fence,
    CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&gpuStartupFence,0,"Observed GPU startup OP_DONE counter");
static SYSCTL_UINT(_debug,OID_AUTO,tegra_gpu_render_submissions,
    CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&gpuRenderSubmissions,0,"Accepted GR3D render jobs");
static SYSCTL_UINT(_debug,OID_AUTO,tegra_gpu_render_completions,
    CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&gpuRenderCompletions,0,"GR3D render jobs retired after hardware completion");
static SYSCTL_UINT(_debug,OID_AUTO,tegra_gpu_render_fence,
    CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&gpuRenderFence,0,"Last hardware OP_DONE render counter");

namespace {
enum { Host1xBase=0x50000000, Host1xBytes=0x24000,
       GR3DBase=0x54180000, GR3DBytes=0x40000,
       MCBase=0x7000f000, MCBytes=0x400,
       CARBase=0x60006000, CARBytes=0x1000,
       PMCBase=0x7000e400, PMCBytes=0x400,
       AHBBase=0x6000c000, AHBBytes=0x150,
       CommandBytes=64*1024, CommandIOVA=0x1000,CompletionPollLimit=1000,
       SmmuDomainPages=1+Tegra30SMMU::MaxTables,
       SmmuDomainBytes=SmmuDomainPages*4096,SmmuBytes=2*SmmuDomainBytes };

// The platform's sole GPU provider owns all Host1x consumers and two ASIDs.
// DC has independent CPU-programmed MMIO and is never reset by this lease.
// Retained after any hardware mutation until platform reset/detach exists.
volatile UInt32 gpuReservation=0;
uint64_t renderProfileTime() {
#if TEGRA30_PROFILE
    return mach_absolute_time();
#else
    return 0;
#endif
}

struct Session {
    task_t owner;
    uint32_t type,id,lastFence;
    bool submitted;
    bool connected;
    Session *shared;
    TegraDataBuffers::Pool buffers;
    TegraSurfaceResources::Pool *images;
#if TEGRA30_PROGRAM_CATALOG
    TegraRender::ProgramCatalog programs;
#endif
};
}

class Tegra30GraphicsProvider : public IOAcceleratorES {
    OSDeclareDefaultStructors(Tegra30GraphicsProvider)
    IOMemoryDescriptor *hostDescriptor;
    IOMemoryDescriptor *gr3dDescriptor;
    IOMemoryDescriptor *mcDescriptor;
    IOMemoryDescriptor *carDescriptor;
    IOMemoryDescriptor *pmcDescriptor,*ahbDescriptor;
    IOMemoryMap *hostMap;
    IOMemoryMap *gr3dMap;
    IOMemoryMap *mcMap;
    IOMemoryMap *carMap;
    IOMemoryMap *pmcMap,*ahbMap;
    IOBufferMemoryDescriptor *commandMemory;
    IOMemoryMap *commandMap;
    bool commandWriteCombined;
    IOBufferMemoryDescriptor *smmuMemory;
    IOMemoryMap *smmuMap;
    bool smmuPrepared;
    Tegra30SMMU::Domain hostDomain,gr3dDomain;
    TegraGraphicsImports::Imports imports;
    TegraHost1x::Channel hostChannel;
    TegraRender::Queue renderQueue;
    Tegra30MC::Operations mcOperations;
    TegraGPU::Control gpuControl;
    TegraGPU::Operations gpuOperations;
    uint32_t nextSessionID;
    bool renderConfigured,quarantineRetain;
    bool hostOwnership,gr3dOwnership,syncpointOwnership,channelBound;
    // Physical allocation is retained for later MC/IOMMU import. It is not a
    // Host1x DMA address until that domain has been explicitly configured.
    uint32_t commandDMA;
    bool commandDomainMapped;
    bool hostDomainMapped;
    bool gr3dDomainMapped;
    Tegra30SurfaceDMA::Pinned commandPin;
    TegraHost1x::RegisterWindow host1xWindow;
    TegraHost1x::Operations host1xOperations;
    volatile uint32_t completion;
    IOWorkLoop *completionLoop;
    IOTimerEventSource *completionTimer;
    uint32_t completionPollAttempts;
    bool completionTimerAttached;
#if TEGRA30_GPU_INTERRUPT
    TegraHost1x::CompletionInterrupt *completionIRQ;
    uint64_t completionIRQActions;
    void armCompletionInterrupt();
    static void completionInterrupted(OSObject *);
#endif
    bool ready;
    bool resetAndClocksReady;
    bool startHardware();
    void releaseRegisters();
    IOMemoryMap *controlMap(TegraGPU::Block,uint32_t *) const;
    static uint32_t readControl(void *,TegraGPU::Block,uint32_t);
    static void writeControl(void *,TegraGPU::Block,uint32_t,uint32_t);
    static void delayControl(void *,uint32_t);
    static bool reserveControl(void *);
    static void releaseControl(void *);
    void releaseSMMUStorage();
    bool releaseCommandStorage();
    static uint32_t readChannel(void *,uint32_t);
    static void writeChannel(void *,uint32_t,uint32_t);
    static uint32_t readSyncpoint(void *,uint32_t);
    static bool rebaseSyncpoint(void *,uint32_t,uint32_t);
    static bool publishCommands(void *,uint32_t *,uint32_t);
    static void barrier(void *);
    static bool prepareCopyQuad(void *,const TegraGR3D::CopyQuad &);
    static bool prepareSourceOverQuad(void *,const TegraGR3D::SourceOverQuad &);
    static uint32_t readMC(void *,uint32_t);
    static void writeMC(void *,uint32_t,uint32_t);
    static bool ownsMC(void *,Tegra30DMA::Domain,uint32_t);
#if TEGRA30_MC_SHARED_OWNERSHIP
    static bool ownsGraphicsPairMC(void *,Tegra30DMA::Domain,uint32_t);
#endif
    static bool publishTables(void *,const Tegra30SMMU::Domain &);
    uint32_t pollCompletion(bool flushPending=false);
    uint32_t retireCompletedQueue();
    void recordSubmission(uint64_t,uint32_t draws=1);
    uint64_t submitTicks,retireTicks,completionTicks,lastSubmission;
    uint64_t tablePublishTicks,tablePublishBytes,inputTicks;uint32_t tablePublishCount;
    uint64_t finishQueries,finishPending;
#if TEGRA30_PROGRAM_CATALOG
    uint64_t registeredDraws;
#endif
    uint64_t programDraws[5],programBatchLaunches,programBatchDraws,programOverlappedDraws;
    uint64_t programCacheHits,programCacheMisses;
    uint32_t lastStatisticsCompletion;
    TegraRender::ProgramInput programInput;
#if TEGRA30_PROGRAM_BATCH
    TegraRender::ProgramBatchInput programBatchInput;
    TegraRender::ProgramPending pendingPrograms;
#endif
#if TEGRA30_PROFILE
    virtual bool serializeProperties(OSSerialize *) const;
#endif
    static void completionTimerFired(OSObject *,IOTimerEventSource *);
    void armCompletionPolling();
    void stopCompletionPolling();
    static IOReturn beginDisplayRead(IOService *,bool);
    static void endDisplayRead(IOService *);
#if TEGRA30_LCD_GPU_SNAPSHOT
    TegraDisplaySnapshot::Copy displaySnapshot;
    static IOReturn copyDisplaySnapshot(IOService *,uint32_t,IOMemoryDescriptor *,IOBufferMemoryDescriptor *,const TegraDisplay::Geometry &,bool &,uint64_t &,bool);
#endif
    bool preserveOutstanding(bool fromFree=false);
public:
    virtual bool init(OSDictionary *properties=0);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free();
    virtual bool acceleratorReady() const { return ready; }
    virtual uint32_t completedCounter(task_t owner);
    virtual IOReturn deviceConfiguration(task_t owner,uint64_t output[5]);
    virtual uint32_t resourcePrivateBytes(task_t owner) const;
    virtual IOReturn openGraphicsSession(task_t owner,uint32_t type,void **session);
    virtual void closeGraphicsSession(void *session);
    virtual IOReturn connectGraphicsSession(void *context,void *shared);
    virtual IOReturn graphicsMemory(void *session,uint32_t type,
        IOOptionBits *options,IOMemoryDescriptor **memory);
    virtual IOReturn graphicsMethod(void *session,uint32_t selector,
        IOExternalMethodArguments *arguments);
    void updateReadiness();
};

OSDefineMetaClassAndStructors(Tegra30GraphicsProvider,IOAcceleratorES)

bool Tegra30GraphicsProvider::init(OSDictionary *p) {
    submitTicks=retireTicks=completionTicks=lastSubmission=0;
    tablePublishTicks=tablePublishBytes=inputTicks=0;tablePublishCount=0;
    finishQueries=finishPending=0;
#if TEGRA30_PROGRAM_CATALOG
    registeredDraws=0;
#endif
    bzero(programDraws,sizeof(programDraws));
    programBatchLaunches=programBatchDraws=programOverlappedDraws=0;
    programCacheHits=programCacheMisses=0;
    lastStatisticsCompletion=0;
    imports.enableImageCache();
#if TEGRA30_PROFILE
    imports.setTimeSource((mach_absolute_time));renderQueue.setTimeSource((mach_absolute_time));
#endif
#if TEGRA30_PROGRAM_BATCH && TEGRA30_PROFILE
    programBatchInput.setTimeSource((mach_absolute_time));
    hostChannel.setProfileClock((mach_absolute_time));
#endif
    hostDescriptor=gr3dDescriptor=mcDescriptor=carDescriptor=pmcDescriptor=ahbDescriptor=0;
    hostMap=gr3dMap=mcMap=carMap=pmcMap=ahbMap=0;
    commandMemory=0;commandMap=0;smmuMemory=0;smmuMap=0;smmuPrepared=false;commandWriteCombined=false;
    commandDMA=0;commandDomainMapped=false;
    hostDomainMapped=false;gr3dDomainMapped=false;
    host1xWindow.base=0;host1xWindow.bytes=0;host1xWindow.channel=0;
    host1xOperations.context=this;
    host1xOperations.readChannel=readChannel;
    host1xOperations.writeChannel=writeChannel;
    host1xOperations.readSyncpoint=readSyncpoint;
    host1xOperations.publishCommands=publishCommands;
    host1xOperations.barrier=barrier;
    host1xOperations.prepareCopyQuad=prepareCopyQuad;
    host1xOperations.prepareSourceOverQuad=prepareSourceOverQuad;
    host1xOperations.rebaseSyncpoint=rebaseSyncpoint;
    mcOperations.context=this;mcOperations.read=readMC;mcOperations.write=writeMC;
    mcOperations.barrier=barrier;mcOperations.owns=ownsMC;mcOperations.publishTables=publishTables;
    mcOperations.ownsGraphicsPair=0;
#if TEGRA30_MC_SHARED_OWNERSHIP
    mcOperations.ownsGraphicsPair=ownsGraphicsPairMC;
#endif
    gpuOperations.context=this;gpuOperations.read=readControl;gpuOperations.write=writeControl;
    gpuOperations.barrier=barrier;gpuOperations.delayUS=delayControl;
    gpuOperations.reserve=reserveControl;gpuOperations.release=releaseControl;
    nextSessionID=0;renderConfigured=false;quarantineRetain=false;
    hostOwnership=gr3dOwnership=syncpointOwnership=channelBound=false;
    completion=0;ready=false;resetAndClocksReady=false;
    completionLoop=0;completionTimer=0;completionPollAttempts=0;completionTimerAttached=false;
#if TEGRA30_GPU_INTERRUPT
    completionIRQ=0;completionIRQActions=0;
#endif
    return IOAcceleratorES::init(p);
}

void Tegra30GraphicsProvider::updateReadiness() {
    Tegra30DMA::Readiness state={
        hostMap && gr3dMap && mcMap && carMap && pmcMap && ahbMap,
        resetAndClocksReady,
        hostOwnership,gr3dOwnership,
        hostDomainMapped && !hostDomain.updateQuarantined,
        gr3dDomainMapped && gr3dDomain.nv2Bound && !gr3dDomain.updateQuarantined,
        channelBound,syncpointOwnership,
        commandDomainMapped && commandDMA!=0
    };
    ready=Tegra30DMA::acceleratorReady(state) && completionLoop && completionTimer && completionTimerAttached;
}

bool Tegra30GraphicsProvider::start(IOService *p) {
    IOByteCount smmuContiguous=0;
    addr64_t smmuPhysical=0;
    if(hostDomain.initialized || gr3dDomain.initialized || commandPin.descriptor)return false;
    if(!IOAcceleratorES::start(p))return false;
    gpuStartupStage=3;
    completionLoop=IOWorkLoop::workLoop();
    completionTimer=IOTimerEventSource::timerEventSource(this,completionTimerFired);
    if(!completionLoop || !completionTimer ||
       completionLoop->addEventSource(completionTimer)!=kIOReturnSuccess)goto fail;
    completionTimerAttached=true;
    gpuStartupStage=4;
    hostDescriptor=IOMemoryDescriptor::withPhysicalAddress(Host1xBase,Host1xBytes,kIODirectionInOut);
    gr3dDescriptor=IOMemoryDescriptor::withPhysicalAddress(GR3DBase,GR3DBytes,kIODirectionInOut);
    mcDescriptor=IOMemoryDescriptor::withPhysicalAddress(MCBase,MCBytes,kIODirectionInOut);
    carDescriptor=IOMemoryDescriptor::withPhysicalAddress(CARBase,CARBytes,kIODirectionInOut);
    pmcDescriptor=IOMemoryDescriptor::withPhysicalAddress(PMCBase,PMCBytes,kIODirectionInOut);
    ahbDescriptor=IOMemoryDescriptor::withPhysicalAddress(AHBBase,AHBBytes,kIODirectionInOut);
    if(!hostDescriptor || !gr3dDescriptor || !mcDescriptor || !carDescriptor || !pmcDescriptor || !ahbDescriptor)goto fail;
    hostMap=hostDescriptor->map(kIOMapInhibitCache);
    gr3dMap=gr3dDescriptor->map(kIOMapInhibitCache);
    mcMap=mcDescriptor->map(kIOMapInhibitCache);
    carMap=carDescriptor->map(kIOMapInhibitCache);
    pmcMap=pmcDescriptor->map(kIOMapInhibitCache);ahbMap=ahbDescriptor->map(kIOMapInhibitCache);
    if(!hostMap || !gr3dMap || !mcMap || !carMap || !pmcMap || !ahbMap || !hostMap->getAddress() ||
       !gr3dMap->getAddress() || !mcMap->getAddress() || !carMap->getAddress() ||
       !pmcMap->getAddress() || !ahbMap->getAddress())goto fail;
    host1xWindow.base=(volatile uint8_t *)hostMap->getAddress();
    host1xWindow.bytes=Host1xBytes;
    gpuStartupStage=5;
#if TEGRA30_GPU_BUFFER_BENCH
    TegraGPUBufferBenchmark::run();
#endif
    commandMemory=IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut|kIOMemoryPhysicallyContiguous|CommandCacheMode,
        CommandBytes,4096);
    if(!commandMemory || !Tegra30SurfaceDMA::pin(commandMemory,CommandBytes,commandPin))goto fail;
    commandMap=commandMemory->map(CommandCacheMode);
    if(!commandMap || !commandMap->getAddress())goto fail;
#if TEGRA30_GPU_COMMAND_WC
    if(!TegraGPUCommandMemory::initialize(commandMemory,commandMap,CommandBytes))goto fail;
    commandWriteCombined=true;
#endif
    // Pinned uses the 64-bit physical-segment API with kIOMemoryMapperNone and
    // validates every page. Physical backing is never exposed as commandDMA.
    commandDMA=0;commandDomainMapped=false;hostDomainMapped=false;gr3dDomainMapped=false;
    gpuStartupStage=6;
    smmuMemory=IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut|kIOMemoryPhysicallyContiguous|kIOMapCopybackCache,
        SmmuBytes,4096);
    if(!smmuMemory || smmuMemory->prepare(kIODirectionInOut)!=kIOReturnSuccess)goto fail;
    smmuPrepared=true;smmuMap=smmuMemory->map(kIOMapCopybackCache);
    smmuPhysical=smmuMemory->getPhysicalSegment(0,&smmuContiguous,kIOMemoryMapperNone);
    if(!smmuMap || !smmuMap->getAddress() || !smmuPhysical || smmuPhysical>0x100000000ULL-SmmuBytes ||
       smmuContiguous<SmmuBytes ||
       !Tegra30SMMU::initialize(hostDomain,Tegra30DMA::Host1xHC,
          (uint32_t *)smmuMap->getAddress(),smmuPhysical,
          (uint32_t *)((uint8_t *)smmuMap->getAddress()+4096),smmuPhysical+4096,1,0x250) ||
       !Tegra30SMMU::initialize(gr3dDomain,Tegra30DMA::GR3DNV,
          (uint32_t *)((uint8_t *)smmuMap->getAddress()+SmmuDomainBytes),smmuPhysical+SmmuDomainBytes,
          (uint32_t *)((uint8_t *)smmuMap->getAddress()+SmmuDomainBytes+4096),smmuPhysical+SmmuDomainBytes+4096,2,0x268))goto fail;
    for(uint32_t i=1;i<Tegra30SMMU::MaxTables;++i) {
        uint32_t hostOffset=(1+i)*4096,gr3dOffset=(SmmuDomainPages+1+i)*4096;
        if(!Tegra30SMMU::attachTable(hostDomain,i,
           (uint32_t *)((uint8_t *)smmuMap->getAddress()+hostOffset),smmuPhysical+hostOffset) ||
           !Tegra30SMMU::attachTable(gr3dDomain,i,
           (uint32_t *)((uint8_t *)smmuMap->getAddress()+gr3dOffset),smmuPhysical+gr3dOffset))goto fail;
    }
    // Build the actual HC translation while the domain is unpublished. The
    // installed-domain/readiness flags remain false until MC install succeeds.
    if(!Tegra30SurfaceDMA::mapPinned(hostDomain,commandPin,CommandIOVA,Tegra30DMA::Read))goto fail;
    if(!startHardware())goto fail;
    gpuStartupStage=11;
    // Install before ready/publication. A display read excludes future
    // submissions until its CPU pixel copy has finished.
    if(!TegraDisplay::installSurfaceReadBarrier(this,beginDisplayRead,endDisplayRead
#if TEGRA30_LCD_GPU_SNAPSHOT
        ,copyDisplaySnapshot
#endif
        ))goto fail;
    // Read-only bootstrap clock evidence; does not change voltage or clocks.
    { volatile uint32_t *car=(volatile uint32_t *)carMap->getAddress();
    setProperty("TegraCPUClockPolicy",car[0x368/4],32);
    setProperty("TegraCPUClockDivider",car[0x36c/4],32);
    setProperty("TegraCPUPLL",car[0xe0/4],32);
    setProperty("TegraClockOscillator",car[0x50/4],32); }
    updateReadiness();
    if(!ready)goto fail;
#if TEGRA30_GPU_INTERRUPT
    completionIRQ=TegraHost1x::CompletionInterrupt::create(this,completionLoop,host1xWindow.base,
        host1xWindow.bytes,TegraGPU::Syncpoint,this,completionInterrupted);
    setProperty("TegraRenderCompletionInterruptEnabled",completionIRQ!=0);
    IOLog("[tegra-graphics] syncpoint completion IRQ=%u timer-fallback=1\n",completionIRQ?97U:0U);
#endif
    return true;
fail:
    printf("[tegra-graphics] startup failed phase=%u reserved=%u touched=%u\n",
        gpuStartupStage,gpuControl.reserved(),gpuControl.touched());
    stopCompletionPolling();
    if(preserveOutstanding())return false;
    releaseRegisters();
    imports.releaseAll();
    releaseCommandStorage();
    releaseSMMUStorage();
    // Preserve mapped/quarantined state if cleanup could not revoke DMA.
    host1xWindow.base=0;host1xWindow.bytes=0;
    return false;
}

void Tegra30GraphicsProvider::stop(IOService *p) {
    stopCompletionPolling();
    if(preserveOutstanding()){IOAcceleratorES::stop(p);return;}
    releaseRegisters();
    imports.releaseAll();
    releaseCommandStorage();
    releaseSMMUStorage();
    // Preserve mapped/quarantined state if cleanup could not revoke DMA.
    host1xWindow.base=0;host1xWindow.bytes=0;
    IOAcceleratorES::stop(p);
}

void Tegra30GraphicsProvider::free() {
    stopCompletionPolling();
    if(preserveOutstanding(true))return;
    releaseRegisters();
    imports.releaseAll();
    releaseCommandStorage();
    releaseSMMUStorage();
    host1xWindow.base=0;host1xWindow.bytes=0;
    IOAcceleratorES::free();
}

void Tegra30GraphicsProvider::releaseRegisters() {
    IOMemoryMap **maps[]={&hostMap,&gr3dMap,&mcMap,&carMap,&pmcMap,&ahbMap};
    IOMemoryDescriptor **descriptors[]={&hostDescriptor,&gr3dDescriptor,&mcDescriptor,
        &carDescriptor,&pmcDescriptor,&ahbDescriptor};
    for(unsigned i=0;i<6;++i) {
        if(*maps[i]){(*maps[i])->release();*maps[i]=0;}
        if(*descriptors[i]){(*descriptors[i])->release();*descriptors[i]=0;}
    }
}
IOMemoryMap *Tegra30GraphicsProvider::controlMap(TegraGPU::Block block,uint32_t *bytes) const {
    IOMemoryMap *maps[]={carMap,pmcMap,mcMap,hostMap,ahbMap};
    const uint32_t sizes[]={CARBytes,PMCBytes,MCBytes,Host1xBytes,AHBBytes};
    if((unsigned)block>=TegraGPU::BlockCount || !bytes)return 0;
    *bytes=sizes[block];return maps[block];
}
uint32_t Tegra30GraphicsProvider::readControl(void *opaque,TegraGPU::Block block,uint32_t offset) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;uint32_t bytes=0;
    IOMemoryMap *map=p?p->controlMap(block,&bytes):0;
    if(!map || !map->getAddress() || (offset&3) || offset>=bytes)return 0;
    return ((volatile uint32_t *)map->getAddress())[offset/4];
}
void Tegra30GraphicsProvider::writeControl(void *opaque,TegraGPU::Block block,uint32_t offset,uint32_t value) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;uint32_t bytes=0;
    IOMemoryMap *map=p?p->controlMap(block,&bytes):0;
    if(!map || !map->getAddress() || (offset&3) || offset>=bytes)return;
    ((volatile uint32_t *)map->getAddress())[offset/4]=value;
}
void Tegra30GraphicsProvider::delayControl(void *opaque,uint32_t us) {
    if(opaque)IODelay(us);
}
bool Tegra30GraphicsProvider::reserveControl(void *opaque) {
    return opaque && OSCompareAndSwap(0,1,&gpuReservation);
}
void Tegra30GraphicsProvider::releaseControl(void *opaque) {
    if(opaque)OSCompareAndSwap(1,0,&gpuReservation);
}
bool Tegra30GraphicsProvider::startHardware() {
    gpuStartupStage=7;
    uint32_t qualifiedClock=102000000U;
#if TEGRA30_GRAPHICS_CLOCKS
    qualifiedClock=TegraGPU::verifiedGraphicsClock();
#endif
    if(!gpuControl.initialize(gpuOperations,qualifiedClock)) {
        printf("[tegra-graphics] cold handoff failed reserved=%u touched=%u\n",
            gpuControl.reserved(),gpuControl.touched());return false;
    }
    setProperty("TegraGraphicsClockHz",gpuControl.clockFrequency(),32);
    resetAndClocksReady=true;hostOwnership=gr3dOwnership=syncpointOwnership=true;
    host1xWindow.channel=TegraGPU::Channel;
    gpuStartupStage=8;
    if(!Tegra30MC::install(hostDomain,mcOperations))return false;
    hostDomainMapped=true;commandDomainMapped=true;commandDMA=CommandIOVA;
    gpuStartupStage=9;
    // Empty NV root is valid: the probe has no image/vertex references.
    if(!Tegra30MC::install(gr3dDomain,mcOperations))return false;
    gr3dDomainMapped=true;
    if(!Tegra30MC::bindNV2(gr3dDomain,mcOperations))return false;
    gpuStartupStage=10;
    TegraHost1x::CommandStorage commands={
        (uint32_t *)commandMap->getAddress(),commandDMA,CommandBytes};
    if(hostChannel.bind(host1xOperations,commands,TegraGPU::Syncpoint)!=TegraHost1x::Success)return false;
    channelBound=true;
    uint32_t fence=0,observed=0;
    if(hostChannel.submitFenceProbe(&fence)!=TegraHost1x::Success)return false;
    for(unsigned attempt=0;attempt<100;++attempt) {
        TegraHost1x::Result result=hostChannel.poll(&observed);
        if(result==TegraHost1x::Success) {
            if(observed!=fence)return false;
            completion=observed;
            gpuStartupFence=observed;
            printf("[tegra-graphics] cold GPU/MC handoff and OP_DONE probe complete\n");return true;
        }
        if(result!=TegraHost1x::Pending)return false;
        IOSleep(1);
    }
    hostChannel.timeout();
    printf("[tegra-graphics] OP_DONE probe timed out; retaining DMA storage\n");return false;
}
bool Tegra30GraphicsProvider::preserveOutstanding(bool fromFree) {
    // Queue contains domain pointers and quarantined pins. Keep the entire
    // provider alive rather than freeing domain objects under those pins.
    // A future platform reset/detach path must own recovery of this object.
    IOLock *lock=graphicsSessionLock();if(lock)IOLockLock(lock);
    ready=false;
    bool queueStopped=renderQueue.shutdown();
#if TEGRA30_PROGRAM_BATCH
    if(pendingPrograms.busy())queueStopped=false;
#endif
    // Even an idle GPU may still reference its command page and MC roots.
    // Any cold-handoff mutation, or installed/attempted domain, needs a
    // platform detach before freeing registers, command storage or tables.
    bool liveDomain=gpuControl.reserved() || hostDomain.installAttempted || hostDomain.installed ||
        gr3dDomain.installAttempted || gr3dDomain.installed;
    if(queueStopped && !liveDomain) {
        renderConfigured=false;if(lock)IOLockUnlock(lock);return false;
    }
    if(!fromFree && !quarantineRetain){quarantineRetain=true;retain();}
    if(lock)IOLockUnlock(lock);
    printf("[tegra-graphics] preserving provider and GPU mappings pending recovery\n");
    return true;
}
bool Tegra30GraphicsProvider::releaseCommandStorage() {
    // Before installation unpin revokes the exact HC PTEs first. After an
    // install attempt, even a stopped channel cannot prove MC no longer uses
    // this storage; keep descriptor, prepare and kernel map until detach/reset.
    if(!Tegra30SurfaceDMA::unpin(commandPin))return false;
    if(commandMap){commandMap->release();commandMap=0;}
    if(commandMemory){commandMemory->release();commandMemory=0;}
    commandDMA=0;commandDomainMapped=false;commandWriteCombined=false;return true;
}
void Tegra30GraphicsProvider::releaseSMMUStorage() {
    // Never complete/free a page table possibly referenced by MC, or one
    // retaining resource mappings. Future detach/reset must clear that state.
    if(commandPin.descriptor || hostDomain.mapped || gr3dDomain.mapped || hostDomain.installAttempted ||
       gr3dDomain.installAttempted || hostDomain.installed || gr3dDomain.installed)return;
    Tegra30SMMU::discardEmpty(hostDomain);Tegra30SMMU::discardEmpty(gr3dDomain);
    if(smmuMap){smmuMap->release();smmuMap=0;}
    if(smmuMemory) {
        if(smmuPrepared)smmuMemory->complete(kIODirectionInOut);
        smmuMemory->release();smmuMemory=0;smmuPrepared=false;
    }
}

bool Tegra30GraphicsProvider::publishCommands(void *opaque,uint32_t *words,uint32_t bytes) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(!p || !words || !bytes || !p->commandDomainMapped || !p->commandMap ||
       !p->commandMap->getAddress() || !p->commandPin.prepared ||
       !p->commandMemory || p->commandPin.descriptor!=p->commandMemory ||
       p->commandPin.bytes!=CommandBytes || p->commandPin.permissions!=Tegra30DMA::Read ||
       p->commandPin.domain!=&p->hostDomain || !p->hostDomain.installed ||
       p->hostDomain.updateQuarantined || p->commandPin.iova!=CommandIOVA ||
       p->commandDMA!=CommandIOVA || bytes>CommandBytes)return false;
    if(words!=(uint32_t *)p->commandMap->getAddress())return false;
#if TEGRA30_GPU_COMMAND_WC
    if(p->commandWriteCombined) {
        // These private mappings were proved NC and initially flushed before
        // channel binding. DSB SY completes all stores before the doorbell;
        // targets, textures, vertices and page tables keep their cache paths.
        OSSynchronizeIO();return true;
    }
#endif
    // IOKit's prepared-descriptor operation resolves physical segments without
    // IOMapper and synchronizes CPU cache stores before DMA sees the packet.
    // Unsupported/underrun must not start the channel. Host1x adds its own
    // barrier after this callback, before programming DMA registers.
    if(p->commandPin.descriptor->performOperation(kIOMemoryIncoherentIOStore,0,bytes)!=kIOReturnSuccess)
        return false;
    OSSynchronizeIO();return true;
}

uint32_t Tegra30GraphicsProvider::readChannel(void *opaque,uint32_t reg) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    return p?TegraHost1x::RegisterWindow::readChannel(&p->host1xWindow,reg):0;
}

void Tegra30GraphicsProvider::writeChannel(void *opaque,uint32_t reg,uint32_t value) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(p)TegraHost1x::RegisterWindow::writeChannel(&p->host1xWindow,reg,value);
}

uint32_t Tegra30GraphicsProvider::readSyncpoint(void *opaque,uint32_t id) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    return p?TegraHost1x::RegisterWindow::readSyncpoint(&p->host1xWindow,id):0;
}

bool Tegra30GraphicsProvider::rebaseSyncpoint(void *opaque,uint32_t id,uint32_t completed) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    // The platform reservation excludes other Host1x users. All GPU work and
    // channel fetches must be retired; DC's separate syncpoint26 is preserved.
    if(!p || id!=TegraGPU::Syncpoint || !p->ready ||
       !p->gpuControl.owns(Tegra30DMA::Host1xHC,TegraGPU::HostASID) ||
       !(readChannel(p,TegraHost1x::DMAControl)&TegraHost1x::Stop) ||
       !(readChannel(p,TegraHost1x::FIFOStatus)&TegraHost1x::FIFOEmpty) ||
       readSyncpoint(p,id)!=completed)return false;
    if(!TegraHost1x::RegisterWindow::writeSyncpoint(&p->host1xWindow,id,0))return false;
    OSSynchronizeIO();
    const uint32_t observed=readSyncpoint(p,id);
    if(observed)printf("[tegra-graphics] owned counter reset readback failed value=%x\n",observed);
    return !observed;
}

void Tegra30GraphicsProvider::barrier(void *opaque) {
    if(opaque)OSSynchronizeIO();
}

bool Tegra30GraphicsProvider::prepareCopyQuad(void *opaque,const TegraGR3D::CopyQuad &quad) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    return p && p->imports.prepareCopy(quad);
}

bool Tegra30GraphicsProvider::prepareSourceOverQuad(void *opaque,const TegraGR3D::SourceOverQuad &quad) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    return p && p->imports.prepareSourceOver(quad);
}
uint32_t Tegra30GraphicsProvider::readMC(void *opaque,uint32_t offset) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(!p || !p->mcMap || (offset&3) || offset>=MCBytes)return 0;
    return ((volatile uint32_t *)p->mcMap->getAddress())[offset/4];
}
void Tegra30GraphicsProvider::writeMC(void *opaque,uint32_t offset,uint32_t value) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(!p || !p->mcMap || (offset&3) || offset>=MCBytes)return;
    ((volatile uint32_t *)p->mcMap->getAddress())[offset/4]=value;
}
bool Tegra30GraphicsProvider::ownsMC(void *opaque,Tegra30DMA::Domain kind,uint32_t asid) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(!p || !p->gpuControl.owns(kind,asid))return false;
    // The cold sequence has no bound channel yet. Once bound, require its
    // genuine OP_DONE and FIFO-drain checks before any live PTE mutation.
    if(!p->channelBound)return true;
    uint32_t completed=0;
    return p->hostChannel.poll(&completed)==TegraHost1x::Success;
}
#if TEGRA30_MC_SHARED_OWNERSHIP
bool Tegra30GraphicsProvider::ownsGraphicsPairMC(void *opaque,Tegra30DMA::Domain kind,uint32_t asid) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    return p && TegraGPU::ownsGraphicsPair(p->gpuControl,p->channelBound?&p->hostChannel:0,kind,asid);
}
#endif
bool Tegra30GraphicsProvider::publishTables(void *opaque,const Tegra30SMMU::Domain &domain) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)opaque;
    if(!p || !p->smmuPrepared || !p->smmuMemory || !p->smmuMap ||
       (&domain!=&p->hostDomain && &domain!=&p->gr3dDomain))return false;
    const uint64_t begin=renderProfileTime();
    const unsigned offset=&domain==&p->hostDomain?0:SmmuDomainBytes;
    uint32_t start=0,bytes=0;
    // performOperation cleans physical backing through the kernel's linear
    // mapping. Cortex-A9's data cache is PIPT (ARM DDI0388G, section7.1).
    if(!Tegra30SMMU::publicationRange(domain,start,bytes) ||
       start>SmmuDomainBytes || bytes>SmmuDomainBytes-start)return false;
    IOReturn result=p->smmuMemory->performOperation(kIOMemoryIncoherentIOStore,offset+start,bytes);
    p->tablePublishBytes+=bytes;
    p->tablePublishTicks+=renderProfileTime()-begin;++p->tablePublishCount;
    if(result!=kIOReturnSuccess)return false;
    OSSynchronizeIO();return true;
}
uint32_t Tegra30GraphicsProvider::pollCompletion(bool flushPending) {
    // Always observe the submitted batch first. Accepted CPU work can overlap
    // it, but no later command/vertex storage may be published before its
    // OP_DONE, FIFO drain, output publication and mapping retirement.
    const uint32_t retired=retireCompletedQueue();
    if(retired==TegraRender::Error)return retired;
#if TEGRA30_PROGRAM_BATCH
    if(pendingPrograms.busy()) {
        if(pendingPrograms.error())return TegraRender::Error;
        if(renderQueue.busy() || !flushPending)return TegraRender::Pending;
        const uint32_t draws=pendingPrograms.size();
        const uint32_t flushed=pendingPrograms.flush(renderQueue);
        if(flushed!=TegraRender::Success)return flushed;
        ++programBatchLaunches;programBatchDraws+=draws;
        return retireCompletedQueue();
    }
#else
    (void)flushPending;
#endif
    return retired;
}
#if TEGRA30_PROFILE
bool Tegra30GraphicsProvider::serializeProperties(OSSerialize *serialize) const {
    // A reader must see current IRQ samples even while rendering stalls.
    // Keep formatting off the draw/retirement path and use per-query heap
    // storage so concurrent registry readers cannot mix ring generations.
    tegra30_profile_start();
    struct Query {Tegra30ProfileSnapshot snapshot;char text[Tegra30ProfileCapacity*27+1];char times[Tegra30ProfileCapacity*17+1];};
    Query *query=(Query *)IOMalloc(sizeof(Query));
    if(!query)return false;
    if(!tegra30_profile_snapshot(&query->snapshot)) {
        IOFree(query,sizeof(Query));return IOAcceleratorES::serializeProperties(serialize);
    }
    static const char digits[]="0123456789abcdef";
    unsigned at=0,timeAt=0;
    for(unsigned i=0;i<query->snapshot.count;++i) {
        const Tegra30ProfileSample &sample=query->snapshot.samples[i];
        for(int shift=60;shift>=0;shift-=4)query->times[timeAt++]=digits[(sample.ticks>>shift)&15];
        query->times[timeAt++]=' ';
        for(unsigned field=0;field<3;++field) {
            const uint32_t value=field==2?sample.lr:field?sample.pc:sample.pid;
            for(int shift=28;shift>=0;shift-=4)query->text[at++]=digits[(value>>shift)&15];
            query->text[at++]=field==2?' ':':';
        }
    }
    query->text[at]=0;query->times[timeAt]=0;
    OSDictionary *properties=dictionaryWithProperties();
    OSNumber *first=OSNumber::withNumber(query->snapshot.first,32);
    OSString *pcs=OSString::withCString(query->text);
    OSString *times=OSString::withCString(query->times);
    bool ok=properties && first && pcs && times && properties->setObject("TegraProfileFirst",first) &&
        properties->setObject("TegraProfilePCs",pcs) && properties->setObject("TegraProfileTimes",times) &&
        properties->serialize(serialize);
    if(times)times->release();if(pcs)pcs->release();if(first)first->release();if(properties)properties->release();
    IOFree(query,sizeof(Query));return ok;
}
#endif

uint32_t Tegra30GraphicsProvider::retireCompletedQueue() {
#if TEGRA30_PROFILE
    tegra30_profile_start();
#endif
    uint32_t observed=0;
    const uint64_t begin=renderProfileTime();
    uint32_t result=renderQueue.poll(&observed);
    if(result==TegraRender::Success) {
        completion=observed;gpuRenderFence=observed;gpuRenderCompletions+=renderQueue.drawCount();OSSynchronizeIO();
        retireTicks+=renderProfileTime()-begin;
        if(lastSubmission)completionTicks+=begin-lastSubmission;
        if((gpuRenderCompletions^lastStatisticsCompletion)&~63U) {
            lastStatisticsCompletion=gpuRenderCompletions;

            setProperty("TegraRenderCompletedJobs",gpuRenderCompletions,32);
            setProperty("TegraRenderFinishQueries",finishQueries,64);
            setProperty("TegraRenderFinishPending",finishPending,64);
#if TEGRA30_PROGRAM_CATALOG
            setProperty("TegraRenderRegisteredDraws",registeredDraws,64);
#endif
#if TEGRA30_GPU_INTERRUPT
            setProperty("TegraRenderCompletionIRQs",completionIRQ?completionIRQ->interrupts():0,64);
            setProperty("TegraRenderCompletionIRQActions",completionIRQActions,64);
#endif
#if TEGRA30_PROFILE
            uint64_t ns;
            static const char *drawKeys[]={"TegraRenderDraw3","TegraRenderDraw4",
                "TegraRenderDraw6","TegraRenderDraw9","TegraRenderDrawOther"};
            for(unsigned i=0;i<5;++i)setProperty(drawKeys[i],programDraws[i],64);
            setProperty("TegraRenderProgramBatches",programBatchLaunches,64);
            setProperty("TegraRenderBatchedDraws",programBatchDraws,64);
            setProperty("TegraRenderOverlappedDraws",programOverlappedDraws,64);
            setProperty("TegraRenderProgramCacheHits",programCacheHits,64);
            setProperty("TegraRenderProgramCacheMisses",programCacheMisses,64);
            (absolutetime_to_nanoseconds)(submitTicks,&ns);setProperty("TegraRenderSubmitTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(retireTicks,&ns);setProperty("TegraRenderRetireTimeNS",ns,64);
            // Includes scheduling and polling delay, not just GR3D execution.
            (absolutetime_to_nanoseconds)(completionTicks,&ns);setProperty("TegraRenderObservedWaitTimeNS",ns,64);
            setProperty("TegraRenderTablePublishes",tablePublishCount,32);
            setProperty("TegraRenderTablePublishBytes",tablePublishBytes,64);
            (absolutetime_to_nanoseconds)(tablePublishTicks,&ns);setProperty("TegraRenderTablePublishTimeNS",ns,64);
            setProperty("TegraRenderImageCacheHits",imports.imageCacheHits(),64);
            setProperty("TegraRenderImageCacheMisses",imports.imageCacheMisses(),64);
            setProperty("TegraRenderImageCacheEvictions",imports.imageCacheEvictions(),64);
            const TegraGraphicsImports::Timings &t=imports.getTimings();
            (absolutetime_to_nanoseconds)(inputTicks,&ns);setProperty("TegraRenderInputTimeNS",ns,64);
#if TEGRA30_PROGRAM_BATCH && TEGRA30_PROFILE
            static const char *channelKeys[]={"TegraRenderCommandBuildTimeNS","TegraRenderResourcePrepareTimeNS","TegraRenderCommandLaunchTimeNS"};
            for(unsigned i=0;i<3;++i) {
                (absolutetime_to_nanoseconds)(hostChannel.batchPhaseTime(i),&ns);setProperty(channelKeys[i],ns,64);
            }
            (absolutetime_to_nanoseconds)(t.available,&ns);setProperty("TegraRenderImportAvailableTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.pin,&ns);setProperty("TegraRenderImportPinTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.removeMap,&ns);setProperty("TegraRenderRemoveMapTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.removePin,&ns);setProperty("TegraRenderRemovePinTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.reserve,&ns);setProperty("TegraRenderImportReserveTimeNS",ns,64);
            const TegraRender::ProgramBatchInput::Timings &packet=programBatchInput.getTimings();
            (absolutetime_to_nanoseconds)(packet.allocation,&ns);setProperty("TegraRenderPacketAllocateTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(packet.prepare,&ns);setProperty("TegraRenderPacketPrepareTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(packet.copy,&ns);setProperty("TegraRenderPacketCopyTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(packet.complete,&ns);setProperty("TegraRenderPacketCompleteTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(packet.decode,&ns);setProperty("TegraRenderPacketDecodeTimeNS",ns,64);
            setProperty("TegraRenderPacketBytes",packet.bytes,64);
#endif
            (absolutetime_to_nanoseconds)(t.map,&ns);setProperty("TegraRenderMapTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.publish,&ns);setProperty("TegraRenderCachePrepareTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.publishTarget,&ns);setProperty("TegraRenderTargetPrepareTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.publishTexture,&ns);setProperty("TegraRenderTexturePrepareTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.publishPrivate,&ns);setProperty("TegraRenderPrivatePrepareTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.complete,&ns);setProperty("TegraRenderCacheCompleteTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(t.release,&ns);setProperty("TegraRenderUnmapTimeNS",ns,64);
            (absolutetime_to_nanoseconds)(renderQueue.getCleanupTicks(),&ns);setProperty("TegraRenderCleanupTimeNS",ns,64);
            static const char *batchKeys[]={"TegraRenderBatchCheckTimeNS","TegraRenderBatchLeaseTimeNS",
                "TegraRenderBatchMapTimeNS","TegraRenderBatchVerticesTimeNS",
                "TegraRenderBatchViewsTimeNS","TegraRenderBatchChannelTimeNS"};
            for(unsigned i=0;i<6;++i) {
                (absolutetime_to_nanoseconds)(renderQueue.getBatchTicks(i),&ns);setProperty(batchKeys[i],ns,64);
            }
            setProperty("TegraRenderBatchAttempts",renderQueue.getBatchAttempts(),64);
#endif
        }
    }
#if TEGRA30_GPU_INTERRUPT
    armCompletionInterrupt();
#endif
    return result;
}
void Tegra30GraphicsProvider::recordSubmission(uint64_t begin,uint32_t draws) {
    lastSubmission=renderProfileTime();submitTicks+=lastSubmission-begin;gpuRenderSubmissions+=draws;
}
void Tegra30GraphicsProvider::armCompletionPolling() {
#if TEGRA30_GPU_INTERRUPT
    armCompletionInterrupt();
#endif
    // Caller holds graphicsSessionLock. The timer observes the same owned
    // queue as explicit finish/display barriers. A short idle deadline also
    // launches an accepted partial batch when no further draw follows it.
    bool pending=false;
#if TEGRA30_PROGRAM_BATCH
    pending=pendingPrograms.busy();
#endif
    if(!ready || !completionTimer || (!renderQueue.busy() && !pending))return;
    completionPollAttempts=0;
    if(completionTimer->setTimeoutMS(pending?2:1)!=kIOReturnSuccess)
        printf("[tegra-graphics] completion timer unavailable; explicit completion required\n");
}
#if TEGRA30_GPU_INTERRUPT
void Tegra30GraphicsProvider::armCompletionInterrupt() {
    if(!completionIRQ)return;
    uint32_t physical=0,logical=0;
    if(ready && hostChannel.pendingFence(physical,logical))completionIRQ->armFence(physical,logical);
    else completionIRQ->idle();
}
void Tegra30GraphicsProvider::completionInterrupted(OSObject *object) {
    Tegra30GraphicsProvider *p=static_cast<Tegra30GraphicsProvider *>(object);
    if(!p || !p->graphicsSessionLock())return;
    IOLockLock(p->graphicsSessionLock());
    if(p->ready) {
        ++p->completionIRQActions;
        p->pollCompletion(true);
        p->armCompletionPolling();
    }
    IOLockUnlock(p->graphicsSessionLock());
}
#endif
void Tegra30GraphicsProvider::completionTimerFired(OSObject *owner,IOTimerEventSource *timer) {
    Tegra30GraphicsProvider *p=static_cast<Tegra30GraphicsProvider *>(owner);
    if(!p || !p->graphicsSessionLock())return;
    IOLockLock(p->graphicsSessionLock());
    if(p->ready && timer==p->completionTimer) {
        p->pollCompletion(true);
        bool pending=false;
#if TEGRA30_PROGRAM_BATCH
        pending=p->pendingPrograms.busy();
#endif
        if(p->renderQueue.busy() || pending) {
            // Completion/cache/MC failures keep all backing. A bounded set
            // of later observations can recover transient publication errors
            // without busy waiting, cancellation or another GPU submission.
            if(++p->completionPollAttempts<CompletionPollLimit) {
                if(timer->setTimeoutMS(1)!=kIOReturnSuccess)
                    printf("[tegra-graphics] completion timer unavailable; retaining GPU leases\n");
            }else {
                volatile uint32_t *mc=(volatile uint32_t *)p->mcMap->getAddress();
                printf("[tegra-graphics] asynchronous completion not retired; retaining GPU leases fifo=%x get=%x put=%x control=%x sync=%x mc=%x/%x/%x\n",
                    readChannel(p,TegraHost1x::FIFOStatus),readChannel(p,TegraHost1x::DMAGet),
                    readChannel(p,TegraHost1x::DMAPut),readChannel(p,TegraHost1x::DMAControl),
                    readSyncpoint(p,TegraGPU::Syncpoint),mc[0],mc[2],mc[3]);
            }
        }
    }
    IOLockUnlock(p->graphicsSessionLock());
}
void Tegra30GraphicsProvider::stopCompletionPolling() {
    IOLock *lock=graphicsSessionLock();if(lock)IOLockLock(lock);
    ready=false;
    if(completionTimer)completionTimer->cancelTimeout();
    if(lock)IOLockUnlock(lock);
#if TEGRA30_GPU_INTERRUPT
    if(completionIRQ){completionIRQ->stop();completionIRQ->release();completionIRQ=0;}
#endif
    // A timer callback holds its workloop gate before taking the session
    // lock. Remove it only after releasing that lock, avoiding inversion.
    if(completionTimerAttached && completionLoop && completionTimer)
        completionLoop->removeEventSource(completionTimer);
    completionTimerAttached=false;
    if(completionTimer){completionTimer->release();completionTimer=0;}
    if(completionLoop){completionLoop->release();completionLoop=0;}
}
IOReturn Tegra30GraphicsProvider::beginDisplayRead(IOService *service,bool wait) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)service;
    if(!p || !p->graphicsSessionLock())return kIOReturnNotReady;
    IOLockLock(p->graphicsSessionLock());
    IOReturn error=kIOReturnNotReady;
    const unsigned attempts=wait?100U:1U;
    if(p->ready)for(unsigned attempt=0;attempt<attempts;++attempt) {
        uint32_t result=p->pollCompletion(true);
        if(result==TegraRender::Error){error=kIOReturnError;break;}
        if(!p->renderQueue.busy()) {
            // Queue polling retires output caches/mappings even for an
            // orphaned producer. An empty queue still needs proven idle DMA.
            uint32_t observed=0;result=p->hostChannel.finish(&observed);
            if(result==TegraRender::Success){OSSynchronizeIO();return kIOReturnSuccess;}
            if(result!=TegraRender::Pending){error=(IOReturn)result;break;}
        }
        error=kIOReturnBusy;
        if(attempt+1<attempts)IOSleep(1);
    }
    // A bounded observation timeout preserves the queued job and all pins;
    // it never authorizes CPU reads, cancellation or DMA retirement.
    IOLockUnlock(p->graphicsSessionLock());return error;
}
void Tegra30GraphicsProvider::endDisplayRead(IOService *service) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)service;
    IOLockUnlock(p->graphicsSessionLock());
}
#if TEGRA30_LCD_GPU_SNAPSHOT
IOReturn Tegra30GraphicsProvider::copyDisplaySnapshot(IOService *service,uint32_t id,
    IOMemoryDescriptor *expected,IOBufferMemoryDescriptor *target,const TegraDisplay::Geometry &geometry,
    bool &opaque,uint64_t &alphaTicks,bool needOpacity) {
    Tegra30GraphicsProvider *p=(Tegra30GraphicsProvider *)service;
    // Called only inside beginDisplayRead/endDisplayRead, with the submission
    // lock held and the ordinary queue already retired.
    if(!p || !p->ready || p->renderQueue.busy() || p->displaySnapshot.busy())return kIOReturnNotReady;
    IOLockLock(TegraDisplay::surfaceState.lock);
    TegraDisplay::Surface *source=TegraDisplay::surfaceState.find(id);
    const bool valid=source && source->pixels==expected && source->gpuUseCount &&
        !source->cpuWriters && !source->cpuQuarantined && !source->clientMemory &&
        !memcmp(&source->g,&geometry,sizeof(geometry));
    IOReturn refreshed=!valid?kIOReturnUnsupported:
        needOpacity?TegraDisplay::refreshSurfaceBacking(*source):kIOReturnSuccess;
    // The just-refreshed source is still invalid in CPU cache until the
    // reduction below reads it. Avoid repeating its full cache traversal at
    // texture publication, then revoke that state after the CPU read.
    if(refreshed==kIOReturnSuccess && needOpacity)source->gpuCacheInvalid=true;
    const void *address=valid?source->pixels->getBytesNoCopy():0;
    IOLockUnlock(TegraDisplay::surfaceState.lock);
    if(refreshed!=kIOReturnSuccess)return refreshed;
    uint32_t result=p->displaySnapshot.begin(p->imports,p->hostChannel,p->gr3dDomain,p->mcOperations,
        id,expected,target,geometry);
    if(result!=TegraRender::Success) {
        if(p->displaySnapshot.busy())p->ready=false;
        return kIOReturnError;
    }
    uint32_t completed=0;uint64_t spinInterval=0;
    (clock_interval_to_absolutetime_interval)(2,kMillisecondScale,&spinInterval);
    const uint64_t spinDeadline=mach_absolute_time()+spinInterval;
    // GPU copy and CPU opacity reduction both read the completed source.
    // The coordinator/session lock excludes every CPU/GPU writer throughout;
    // no CPU read touches the GPU destination before OP_DONE and retirement.
    bool sourceOpaque=false;uint64_t sourceAlphaTicks=0;
    if(needOpacity) {
        const LCD::Pixels pixels={address,geometry.width,geometry.height,geometry.row,geometry.bytes,geometry.format};
        const uint64_t alphaStart=mach_absolute_time();sourceOpaque=LCD::opaque(pixels);
        sourceAlphaTicks=mach_absolute_time()-alphaStart;
        IOLockLock(TegraDisplay::surfaceState.lock);
        source=TegraDisplay::surfaceState.find(id);
        if(source && source->pixels==expected)source->gpuCacheInvalid=false;
        IOLockUnlock(TegraDisplay::surfaceState.lock);
    }
    for(unsigned attempt=0;attempt<2000;++attempt) {
        result=p->displaySnapshot.poll(p->imports,p->hostChannel,p->mcOperations,completed);
        if(result==TegraRender::Success) {
            p->completion=completed;gpuRenderFence=completed;opaque=sourceOpaque;alphaTicks=sourceAlphaTicks;
            OSSynchronizeIO();return kIOReturnSuccess;
        }
        if(result!=TegraRender::Pending)break;
        // The platform spins only below 12 us. A 20 us IODelay sleeps and
        // can miss an already completed copy. Bound IRQ-enabled polling by
        // elapsed time, then yield normally if the GPU still needs longer.
        if(mach_absolute_time()<spinDeadline)IODelay(5);else IOSleep(1);
    }
    // A failed/unfinished copy keeps every pin. Do not let CPU fallback or a
    // later UI submission reuse the still possible GPU destination.
    p->ready=false;return kIOReturnError;
}
#endif

uint32_t Tegra30GraphicsProvider::completedCounter(task_t owner) {
    (void)owner;
    IOLockLock(graphicsSessionLock());
    if(ready)pollCompletion();
    uint32_t observed=completion;
    IOLockUnlock(graphicsSessionLock());return observed;
}

IOReturn Tegra30GraphicsProvider::deviceConfiguration(task_t owner,uint64_t output[5]) {
    (void)owner;if(!output || !ready)return kIOReturnNotReady;
    output[0]=0x30;output[1]=1;output[2]=0;output[3]=0;output[4]=0;return kIOReturnSuccess;
}

uint32_t Tegra30GraphicsProvider::resourcePrivateBytes(task_t owner) const {
    (void)owner;return 0;
}

IOReturn Tegra30GraphicsProvider::openGraphicsSession(task_t owner,uint32_t type,void **out) {
    if(!out || !owner || !ready || (type!=TegraGraphics::SharedType && type!=TegraGraphics::GLContextType))return kIOReturnNotReady;
    if(nextSessionID==0x7fffffffU)return kIOReturnNoResources;
    Session *s=new Session;if(!s)return kIOReturnNoMemory;
    s->owner=owner;s->type=type;s->id=++nextSessionID;s->lastFence=0;s->submitted=false;
    s->connected=false;s->shared=0;s->images=0;
    if(type==TegraGraphics::SharedType) {
        s->images=new TegraSurfaceResources::Pool((uintptr_t)owner,s->id);
        if(!s->images){delete s;return kIOReturnNoMemory;}
    }
    *out=s;return kIOReturnSuccess;
}

void Tegra30GraphicsProvider::closeGraphicsSession(void *opaque) {
    Session *s=(Session *)opaque;if(!s)return;
#if TEGRA30_PROGRAM_BATCH
    if(pendingPrograms.owns(s->id)) {
        if(!pendingPrograms.error())pendingPrograms.flush(renderQueue);
        pendingPrograms.abandon(s->id,renderQueue,hostChannel);
    }
#endif
    renderQueue.abandon(s->id);pollCompletion();armCompletionPolling();
    if(s->images)s->images->dropReference();delete s;
}

IOReturn Tegra30GraphicsProvider::connectGraphicsSession(void *context,void *shared) {
    Session *c=(Session *)context,*s=(Session *)shared;
    if(!c || !s || c->type!=TegraGraphics::GLContextType || s->type!=TegraGraphics::SharedType || c->owner!=s->owner)return kIOReturnBadArgument;
    if(c->shared && c->shared!=s)return kIOReturnBusy;
    c->shared=s;c->connected=true;return kIOReturnSuccess;
}

IOReturn Tegra30GraphicsProvider::graphicsMemory(void *opaque,uint32_t type,IOOptionBits *options,IOMemoryDescriptor **memory) {
    (void)opaque;(void)type;(void)options;
    if(memory)*memory=0;
    // Returning a newly allocated shared page here would make Apple believe
    // it owns a fence/resource address that is not pinned in the GR3D domain.
    return kIOReturnNotReady;
}

IOReturn Tegra30GraphicsProvider::graphicsMethod(void *opaque,uint32_t selector,IOExternalMethodArguments *arguments) {
    Session *s=(Session *)opaque;
    if(!s || !ready || !arguments)return kIOReturnNotReady;
    uint32_t completionResult=pollCompletion();
    if(s->type==TegraGraphics::GLContextType && selector==TegraRender::SignalGraphicsNotificationSelector) {
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || current_task()!=s->owner)
            return kIOReturnNotPermitted;
        if(arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputDescriptor || arguments->structureOutputDescriptor ||
           arguments->structureInputSize!=sizeof(TegraRender::GraphicsNotification) || !arguments->structureInput ||
           arguments->structureOutputSize)return kIOReturnBadArgument;
        TegraRender::GraphicsNotification request;memcpy(&request,arguments->structureInput,sizeof(request));
        if(!TegraRender::validate(request))return kIOReturnBadArgument;
        // This releases a gate, not a GPU fence. The native client checks the
        // global surface barrier under this same lock before launching copy.
        return tegra30_signal_graphics_notification(this,s->owner,request.identity,request.transaction,request.layer);
    }
    if(s->type==TegraGraphics::SharedType && selector==TegraRender::SurfaceBarrierSelector) {
        if(!s->images || arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputSize || arguments->structureOutputSize)return kIOReturnBadArgument;
        // Readback must also drain an orphaned context's writes. Polling the
        // provider queue retires its output caches and MC mappings, while a
        // per-context last-fence shortcut cannot establish that guarantee.
        completionResult=pollCompletion(true);
        if(renderQueue.busy() || completionResult==TegraRender::Error)return (IOReturn)completionResult;
        uint32_t observed=0;return (IOReturn)hostChannel.finish(&observed);
    }
    if(s->type==TegraGraphics::SharedType && selector==2) {
        if(arguments->scalarInputCount!=1 || !arguments->scalarInput || arguments->scalarOutputCount ||
           arguments->structureInputSize || arguments->structureOutputSize)return kIOReturnBadArgument;
        uint64_t resource=arguments->scalarInput[0];
        return (resource&0x8000000000000000ULL)?(IOReturn)s->images->release(resource):s->buffers.release(resource);
    }
    if(s->type==TegraGraphics::SharedType && selector==TegraAttachment::AllocateSelector) {
        if(!s->images || arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputDescriptor || arguments->structureOutputDescriptor ||
           arguments->structureInputSize!=sizeof(TegraAttachment::Allocate) || !arguments->structureInput ||
           arguments->structureOutputSize!=sizeof(TegraRender::ImageResource) || !arguments->structureOutput)return kIOReturnBadArgument;
        TegraAttachment::Allocate request;memcpy(&request,arguments->structureInput,sizeof(request));
        TegraRender::ImageResource reply={};uint32_t result=s->images->create(request,reply);
        if(result==TegraRender::Success) {
            memcpy(arguments->structureOutput,&reply,sizeof(reply));arguments->structureOutputSize=sizeof(reply);
        }
        return (IOReturn)result;
    }
    if(s->type==TegraGraphics::SharedType && selector==TegraAttachment::ClearSelector) {
        if(!s->images || arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputDescriptor || arguments->structureOutputDescriptor ||
           arguments->structureInputSize!=sizeof(TegraAttachment::Clear) || !arguments->structureInput ||
           arguments->structureOutputSize)return kIOReturnBadArgument;
        // Include orphaned jobs and failed output publication in the barrier.
        // A Pending/Fault result cannot authorize touching attachment pixels.
        completionResult=pollCompletion(true);
        if(renderQueue.busy() || completionResult==TegraRender::Error)return (IOReturn)completionResult;
        uint32_t observed=0;uint32_t idle=hostChannel.finish(&observed);
        if(idle!=TegraRender::Success)return (IOReturn)idle;
        TegraAttachment::Clear request;memcpy(&request,arguments->structureInput,sizeof(request));
        return (IOReturn)s->images->clear(request);
    }
    if(s->type==TegraGraphics::SharedType && selector==TegraRender::ImportSurfaceSelector) {
        if(!s->images || arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputSize!=sizeof(TegraRender::ImportSurface) || !arguments->structureInput ||
           arguments->structureOutputSize!=sizeof(TegraRender::ImageResource) || !arguments->structureOutput)
            return kIOReturnBadArgument;
        TegraRender::ImportSurface request;memcpy(&request,arguments->structureInput,sizeof(request));
        TegraRender::ImageResource reply={};uint32_t result=s->images->create(request,reply);
        if(result==TegraRender::Success) {
            memcpy(arguments->structureOutput,&reply,sizeof(reply));arguments->structureOutputSize=sizeof(reply);
        }
        return (IOReturn)result;
    }
    if(s->type==TegraGraphics::GLContextType && selector==TegraGraphics::FinishSelector) {
        if(!s->connected || !s->shared || s->owner!=s->shared->owner ||
           arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputSize || arguments->structureOutputSize)
            return kIOReturnBadArgument;
        ++finishQueries;
        completionResult=pollCompletion(true);
#if TEGRA30_PROGRAM_BATCH
        if(pendingPrograms.busy())return (IOReturn)completionResult;
#endif
        if(renderQueue.owns(s->id)) {
            if(completionResult==TegraRender::Pending)++finishPending;
            return (IOReturn)completionResult;
        }
        if(s->submitted && (completion-s->lastFence)<0x80000000U)return kIOReturnSuccess;
        // A context with no submissions still verifies the real channel state.
        uint32_t completed=0;
        return (IOReturn)hostChannel.finish(&completed);
    }
#if TEGRA30_PROGRAM_BATCH
#if TEGRA30_PROGRAM_CATALOG
    if(s->type==TegraGraphics::GLContextType && selector==TegraRender::RegisterProgramSelector) {
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || current_task()!=s->owner)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount || arguments->structureOutputDescriptor ||
           arguments->structureOutputSize!=sizeof(TegraRender::ProgramCodeReceipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
        TegraRender::ProgramCodeReceipt code={};
        const uint32_t result=s->programs.insert(s->id,arguments->structureInput,arguments->structureInputSize,
            arguments->structureInputDescriptor,code);
        if(result==TegraRender::Success)memcpy(arguments->structureOutput,&code,sizeof(code));
        return (IOReturn)result;
    }
#endif
    if(s->type==TegraGraphics::GLContextType && selector==TegraRender::EnqueueProgramSelector) {
        const uint64_t begin=renderProfileTime();
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || !s->shared->images)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount || arguments->structureOutputDescriptor ||
           arguments->structureOutputSize!=sizeof(TegraRender::Receipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
        if(pendingPrograms.busy() && !pendingPrograms.owns(s->id))completionResult=pollCompletion(true);
        if(pendingPrograms.error())return kIOReturnError;
        if(completionResult==TegraRender::Error)return kIOReturnError;
        if(renderQueue.busy() && !renderQueue.owns(s->id))return (IOReturn)TegraRender::Busy;
        if(!renderConfigured) {
            if(!renderQueue.configure(hostChannel,imports,gr3dDomain,mcOperations))return kIOReturnNotReady;
            renderConfigured=true;
        }
        programInput.recycle();
        uint32_t result=programInput.acquire(arguments->structureInput,arguments->structureInputSize,arguments->structureInputDescriptor);
        inputTicks+=renderProfileTime()-begin;
        if(result!=TegraRender::Success)return (IOReturn)result;
        if(programInput.reusedUpload())++programCacheHits;else ++programCacheMisses;
        uint32_t mode=0,vertices=0;TegraRender::decodeProgramPrimitive(programInput.get()->flags,mode,vertices);
        TegraRender::Receipt receipt={};
        const bool overlapped=renderQueue.busy();
        result=pendingPrograms.appendProgram(s->id,*s->shared->images,programInput,hostChannel,receipt,&renderQueue);
        if(result==TegraRender::Busy && pendingPrograms.busy()) {
            // No bytes of this draw were accepted. Submit the existing prefix
            // before the caller waits/retries at a counter/resource boundary.
            pollCompletion(true);
        }
        if(result==TegraRender::Success) {
            if(overlapped)++programOverlappedDraws;
            ++programDraws[vertices==3?0:vertices==4?1:vertices==6?2:vertices==9?3:4];
            if(pendingPrograms.size()==TegraRender::ProgramBatchDrawLimit)pollCompletion(true);
            recordSubmission(begin);s->submitted=true;s->lastFence=receipt.fence;
            memcpy(arguments->structureOutput,&receipt,sizeof(receipt));arguments->structureOutputSize=sizeof(receipt);
        }
        armCompletionPolling();return (IOReturn)result;
    }
    if(s->type==TegraGraphics::GLContextType && (selector==TegraRender::EnqueueProgramBatchSelector
#if TEGRA30_PROGRAM_CATALOG
        || selector==TegraRender::EnqueueRegisteredBatchSelector
#endif
        )) {
        const uint64_t begin=renderProfileTime();
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || !s->shared->images)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount || arguments->structureOutputDescriptor ||
           arguments->structureOutputSize!=sizeof(TegraRender::Receipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
        if(pendingPrograms.busy())completionResult=pollCompletion(true);
        if(pendingPrograms.error() || completionResult==TegraRender::Error)return kIOReturnError;
        if(pendingPrograms.busy() || (renderQueue.busy() && !renderQueue.owns(s->id)))return (IOReturn)TegraRender::Busy;
        if(!renderConfigured) {
            if(!renderQueue.configure(hostChannel,imports,gr3dDomain,mcOperations))return kIOReturnNotReady;
            renderConfigured=true;
        }
        programBatchInput.recycle();
        uint32_t result=programBatchInput.acquire(arguments->structureInput,arguments->structureInputSize,arguments->structureInputDescriptor
#if TEGRA30_PROGRAM_CATALOG
            ,selector==TegraRender::EnqueueRegisteredBatchSelector?&s->programs:0
#endif
            );
        inputTicks+=renderProfileTime()-begin;
        if(result!=TegraRender::Success)return (IOReturn)result;
        const uint32_t count=programBatchInput.size();uint32_t draws[5]={};
        for(uint32_t i=0;i<count;++i) {
            const TegraRender::ProgramInput &input=*programBatchInput.items()[i];
            if(input.reusedUpload())++programCacheHits;else ++programCacheMisses;
            uint32_t mode=0,vertices=0;TegraRender::decodeProgramPrimitive(input.get()->flags,mode,vertices);
            ++draws[vertices==3?0:vertices==4?1:vertices==6?2:vertices==9?3:4];
        }
        TegraRender::Receipt receipt={};const bool overlapped=renderQueue.busy();
        result=pendingPrograms.appendBatch(s->id,*s->shared->images,programBatchInput,hostChannel,receipt,&renderQueue);
        if(result==TegraRender::Success) {
#if TEGRA30_PROGRAM_CATALOG
            if(selector==TegraRender::EnqueueRegisteredBatchSelector)registeredDraws+=count;
#endif
            if(overlapped)programOverlappedDraws+=count;
            for(unsigned i=0;i<5;++i)programDraws[i]+=draws[i];
            // Launch if the preceding GPU batch has retired. Otherwise keep
            // these owned inputs/leases until completion polling observes it.
            pollCompletion(true);
            recordSubmission(begin,count);s->submitted=true;s->lastFence=receipt.fence;
            memcpy(arguments->structureOutput,&receipt,sizeof(receipt));arguments->structureOutputSize=sizeof(receipt);
        }
        armCompletionPolling();return (IOReturn)result;
    }
    if(s->type==TegraGraphics::GLContextType && selector==TegraRender::SubmitProgramBatchSelector) {
        const uint64_t begin=renderProfileTime();
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || !s->shared->images)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount || arguments->structureOutputDescriptor ||
           arguments->structureOutputSize!=sizeof(TegraRender::Receipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
        completionResult=pollCompletion(true);
        if(renderQueue.busy() || pendingPrograms.busy())return (IOReturn)(completionResult==TegraRender::Error?TegraRender::Error:TegraRender::Busy);
        programBatchInput.recycle();
        uint32_t result=programBatchInput.acquire(arguments->structureInput,arguments->structureInputSize,arguments->structureInputDescriptor);
        inputTicks+=renderProfileTime()-begin;
        if(result!=TegraRender::Success)return (IOReturn)result;
        if(!renderConfigured) {
            if(!renderQueue.configure(hostChannel,imports,gr3dDomain,mcOperations))return kIOReturnNotReady;
            renderConfigured=true;
        }
        TegraRender::Receipt receipt={};const uint32_t count=programBatchInput.size();
        result=renderQueue.submitProgramBatch(s->id,*s->shared->images,programBatchInput.items(),count,receipt);
        armCompletionPolling();
        if(result==TegraRender::Success) {
            ++programBatchLaunches;programBatchDraws+=count;
            for(uint32_t i=0;i<count;++i) {
                uint32_t mode=0,vertices=0;
                if(TegraRender::decodeProgramPrimitive(programBatchInput.items()[i]->get()->flags,mode,vertices))
                    ++programDraws[vertices==3?0:vertices==4?1:vertices==6?2:vertices==9?3:4];
            }
            recordSubmission(begin,count);s->submitted=true;s->lastFence=receipt.fence;
            memcpy(arguments->structureOutput,&receipt,sizeof(receipt));arguments->structureOutputSize=sizeof(receipt);
        }
        return (IOReturn)result;
    }
#endif
    if(s->type==TegraGraphics::GLContextType && (selector==TegraRender::SubmitProgramSelector
#if !TEGRA30_PROGRAM_BATCH
        // The same GLD remains usable when conf/files excludes batching.
        // Each enqueue then owns one ordinary asynchronous queue entry.
        || selector==TegraRender::EnqueueProgramSelector
#endif
        )) {
        const uint64_t begin=renderProfileTime();
        if(!s->connected || !s->shared || s->owner!=s->shared->owner || !s->shared->images)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount || arguments->structureOutputDescriptor ||
           arguments->structureOutputSize!=sizeof(TegraRender::Receipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
#if TEGRA30_PROGRAM_BATCH
        completionResult=pollCompletion(true);
        if(renderQueue.busy() || pendingPrograms.busy())return (IOReturn)(completionResult==TegraRender::Error?TegraRender::Error:TegraRender::Busy);
#else
        if(renderQueue.busy())return (IOReturn)(completionResult==TegraRender::Error?TegraRender::Error:TegraRender::Busy);
#endif
        TegraRender::ProgramInput &input=programInput;
        input.recycle();
        uint32_t result=input.acquire(arguments->structureInput,arguments->structureInputSize,arguments->structureInputDescriptor);
        inputTicks+=renderProfileTime()-begin;
        if(result!=TegraRender::Success)return (IOReturn)result;
        if(!renderConfigured) {
            if(!renderQueue.configure(hostChannel,imports,gr3dDomain,mcOperations))return kIOReturnNotReady;
            renderConfigured=true;
        }
        TegraRender::Receipt receipt={};
        result=renderQueue.submitProgram(s->id,*s->shared->images,input,receipt);
        armCompletionPolling();
        if(result==TegraRender::Success) {
            uint32_t mode=0,count=0;
            if(TegraRender::decodeProgramPrimitive(input.get()->flags,mode,count))
                ++programDraws[count==3?0:count==4?1:count==6?2:count==9?3:4];
            recordSubmission(begin);
            s->submitted=true;s->lastFence=receipt.fence;
            memcpy(arguments->structureOutput,&receipt,sizeof(receipt));arguments->structureOutputSize=sizeof(receipt);
        }
        return (IOReturn)result;
    }
    if(s->type==TegraGraphics::GLContextType &&
       (selector==TegraRender::SubmitFrameSelector || selector==TegraRender::SubmitResourceFrameSelector ||
        selector==TegraRender::SubmitImageQuadSelector || selector==TegraRender::SubmitImageCompositeSelector)) {
        const uint64_t begin=renderProfileTime();
        if(!s->connected || !s->shared || s->owner!=s->shared->owner)return kIOReturnNotReady;
        size_t inputBytes=selector==TegraRender::SubmitFrameSelector?sizeof(TegraRender::Frame):
            selector==TegraRender::SubmitResourceFrameSelector?sizeof(TegraRender::ResourceFrame):
            selector==TegraRender::SubmitImageQuadSelector?sizeof(TegraRender::ImageQuad):sizeof(TegraRender::ImageComposite);
        if(arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputSize!=inputBytes || !arguments->structureInput ||
           arguments->structureOutputSize!=sizeof(TegraRender::Receipt) || !arguments->structureOutput)
            return kIOReturnBadArgument;
#if TEGRA30_PROGRAM_BATCH
        completionResult=pollCompletion(true);
        if(renderQueue.busy() || pendingPrograms.busy())return (IOReturn)(completionResult==TegraRender::Error?TegraRender::Error:TegraRender::Busy);
#endif
        if(!renderConfigured) {
            if(!renderQueue.configure(hostChannel,imports,gr3dDomain,mcOperations))return kIOReturnNotReady;
            renderConfigured=true;
        }
        TegraRender::Receipt receipt={};
        uint32_t result;
        if(selector==TegraRender::SubmitFrameSelector) {
            TegraRender::Frame frame;memcpy(&frame,arguments->structureInput,sizeof(frame));
            result=renderQueue.submit(s->id,(uintptr_t)s->owner,frame,receipt);
        } else if(selector==TegraRender::SubmitResourceFrameSelector) {
            if(!s->shared->images)return kIOReturnNotReady;
            TegraRender::ResourceFrame frame;memcpy(&frame,arguments->structureInput,sizeof(frame));
            result=renderQueue.submit(s->id,*s->shared->images,frame,receipt);
        } else if(selector==TegraRender::SubmitImageQuadSelector) {
            if(!s->shared->images)return kIOReturnNotReady;
            TegraRender::ImageQuad quad;memcpy(&quad,arguments->structureInput,sizeof(quad));
            result=renderQueue.submit(s->id,*s->shared->images,quad,receipt);
        } else {
            if(!s->shared->images)return kIOReturnNotReady;
            TegraRender::ImageComposite quad;memcpy(&quad,arguments->structureInput,sizeof(quad));
            result=renderQueue.submit(s->id,*s->shared->images,quad,receipt);
        }
        armCompletionPolling();
        if(result==TegraRender::Success) {
            recordSubmission(begin);
            s->submitted=true;s->lastFence=receipt.fence;
            memcpy(arguments->structureOutput,&receipt,sizeof(receipt));
            arguments->structureOutputSize=sizeof(receipt);
        }
        return (IOReturn)result;
    }
    if(s->type==TegraGraphics::GLContextType && selector==TegraGraphics::RequestDataBufferSelector) {
        if(!s->connected || !s->shared || s->owner!=s->shared->owner)return kIOReturnNotReady;
        if(arguments->scalarInputCount || arguments->scalarOutputCount ||
           arguments->structureInputSize!=sizeof(TegraGraphics::RequestDataBuffer) ||
           !arguments->structureInput || !arguments->structureOutput ||
           arguments->structureOutputSize<sizeof(TegraGraphics::DataBufferRecord))return kIOReturnBadArgument;
        TegraGraphics::RequestDataBuffer request;
        memcpy(&request,arguments->structureInput,sizeof(request));
        TegraGraphics::DataBufferRecord record={};
        IOReturn result=s->shared->buffers.create(s->owner,request,record);
        if(result==kIOReturnSuccess) {
            memcpy(arguments->structureOutput,&record,sizeof(record));
            arguments->structureOutputSize=sizeof(record);
        }
        return result;
    }
    // Allocations above are CPU task mappings. No class is interpreted as a
    // GPU command and no submit/fence is acknowledged before real execution.
    return kIOReturnUnsupported;
}

void tegra30_register_graphics(IOService *platform) {
    sysctl_register_oid(&sysctl__debug_tegra_gpu_startup_stage);
    sysctl_register_oid(&sysctl__debug_tegra_gpu_startup_fence);
    sysctl_register_oid(&sysctl__debug_tegra_gpu_render_submissions);
    sysctl_register_oid(&sysctl__debug_tegra_gpu_render_completions);
    sysctl_register_oid(&sysctl__debug_tegra_gpu_render_fence);
    gpuStartupStage=1;
    Tegra30GraphicsProvider *provider=new Tegra30GraphicsProvider;
    if(!provider || !provider->init()) { if(provider)provider->release(); return; }
    gpuStartupStage=2;
    if(!provider->attach(platform)) {
        provider->release();return;
    }
    if(!provider->start(platform)) {
        provider->detach(platform);provider->release();return;
    }
    if(!provider->acceleratorReady()) {
        printf("[tegra-graphics] not publishing before GR3D ownership\n");
        provider->stop(platform);provider->detach(platform);provider->release();return;
    }
    provider->setName("IOAcceleratorES");
    provider->setProperty("IOClass","IOAcceleratorES");
    // Current ARMv7 libGFXShared reads this basename from the accelerator
    // service and constructs Extensions/<name>.bundle/<name> itself.
    provider->setProperty("IOGLESBundleName","Tegra30GLDriver");
    provider->setProperty("Tegra30Backend","host1x01 / GR3D");
    provider->registerService();
    gpuStartupStage=100;
    if(!tegra30_register_surface_accelerator(provider))
        printf("[tegra-graphics] native IOSurfaceAccelerator publication failed\n");
    printf("[tegra-graphics] provider published after GPU handoff and fence probe\n");
    provider->release();
}
