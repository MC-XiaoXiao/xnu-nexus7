/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_HOST1X_H
#define TEGRA30_HOST1X_H
#include <stdint.h>
namespace TegraGR3D { struct CopyQuad; struct SourceOverQuad;struct ClippedCopyQuad;struct CompositeQuad; }
namespace TegraGR3D {struct ProgramQuad;struct ProgramCommandInfo;}
namespace TegraGR3D {struct ProgramBatchItem;}
namespace TegraGPUProgram {class PreparedUpload;}
namespace TegraHost1x {
struct ProgramBatchPreparation;
// Tegra20/30 channel offsets, relative to an exclusively owned channel.
// host1x01 (the Tegra30 implementation) has eight channels with a 0x4000
// register stride.  The 0x100 stride used by newer host1x generations must
// not be used when deriving a Tegra30 channel address.
enum { FIFOStatus=0x00, DMAStart=0x14, DMAPut=0x18, DMAGet=0x1c,
       DMAEnd=0x20, DMAControl=0x24, Stop=1, ResetGet=2, InitGet=4,
       FIFOEmpty=1<<10, GR3DClass=0x60, DisplaySyncpoint=26,
       ChannelCount=8, ChannelStride=0x4000, SyncpointOffset=0x3000 };
inline bool channelRegisterBase(uint32_t index,uint32_t *offset) {
    if(!offset || index>=ChannelCount)return false;
    *offset=index*ChannelStride;return true;
}
inline bool syncpointRegisterOffset(uint32_t id,uint32_t *offset) {
    if(!offset || id>=32)return false;
    *offset=SyncpointOffset+0x400+id*4;return true;
}
// Register callbacks used by Channel after the provider has established
// exclusive ownership.  Keeping the Tegra30 address calculation here avoids
// accidentally applying the newer 0x100 channel stride in a provider.
// The mapping must cover Host1x's 0x24000-byte aperture and be naturally
// aligned. Writes require the provider's existing Operations::barrier;
// these accessors do not establish ownership or publish command memory.
struct RegisterWindow {
    volatile uint8_t *base;
    uint32_t bytes;
    uint32_t channel;
    static uint32_t readChannel(void *opaque,uint32_t reg) {
        RegisterWindow *w=(RegisterWindow *)opaque;uint32_t offset=0;
        if(!w || !w->base || ((uintptr_t)w->base&3) || w->bytes<ChannelStride*ChannelCount ||
           !channelRegisterBase(w->channel,&offset) || reg>0x3ffc || (reg&3))return 0;
        return *(volatile uint32_t *)(w->base+offset+reg);
    }
    static void writeChannel(void *opaque,uint32_t reg,uint32_t value) {
        RegisterWindow *w=(RegisterWindow *)opaque;uint32_t offset=0;
        if(!w || !w->base || ((uintptr_t)w->base&3) || w->bytes<ChannelStride*ChannelCount ||
           !channelRegisterBase(w->channel,&offset) || reg>0x3ffc || (reg&3))return;
        *(volatile uint32_t *)(w->base+offset+reg)=value;
    }
    static uint32_t readSyncpoint(void *opaque,uint32_t id) {
        RegisterWindow *w=(RegisterWindow *)opaque;uint32_t offset=0;
        if(!w || !w->base || ((uintptr_t)w->base&3) || w->bytes<SyncpointOffset+0x400+32*4 ||
           !syncpointRegisterOffset(id,&offset))return 0;
        return *(volatile uint32_t *)(w->base+offset);
    }
    // Only an exclusively owned, stopped/drained channel may reset its own
    // counter. Logical client fences remain continuous in Channel.
    static bool writeSyncpoint(void *opaque,uint32_t id,uint32_t value) {
        RegisterWindow *w=(RegisterWindow *)opaque;uint32_t offset=0;
        if(!w || !w->base || ((uintptr_t)w->base&3) || id==DisplaySyncpoint ||
           !syncpointRegisterOffset(id,&offset) || w->bytes<offset+4)return false;
        *(volatile uint32_t *)(w->base+offset)=value;return true;
    }
};
enum Result { Success, Invalid, Busy, Pending, Fault };
struct Operations {
    void *context;
    uint32_t (*readChannel)(void *,uint32_t);
    void (*writeChannel)(void *,uint32_t,uint32_t);
    uint32_t (*readSyncpoint)(void *,uint32_t);
    // Flush pinned command storage to the GPU-visible DMA domain. Returning
    // false must leave DMA stopped. This is NOT merely a compiler barrier.
    bool (*publishCommands)(void *,uint32_t *,uint32_t);
    void (*barrier)(void *);
    // Provider verifies owned bindings, pins them through drain/reset and
    // publishes input data in the GR3D MC domain. Failure must leave no new
    // resource ownership. Successful pins remain provider-owned until drain.
    bool (*prepareCopyQuad)(void *,const TegraGR3D::CopyQuad &);
    // Optional composition operation: must pin/publish both sampled images
    // and the independent output, with the same drain/reset lifetime.
    bool (*prepareSourceOverQuad)(void *,const TegraGR3D::SourceOverQuad &);
    // Optional: prove global GPU idle/ownership, then reset this owned
    // hardware counter to zero. No GPU operation or client fence completes.
    bool (*rebaseSyncpoint)(void *,uint32_t id,uint32_t hardwareCompleted);
};
// Kernel-private storage. It must be pinned, contiguous in the host1x DMA
// domain and inaccessible for user writes until release() succeeds. dma is
// an MC/IOMMU-visible address, never a user virtual address or an unverified PA.
struct CommandStorage { uint32_t *words; uint32_t dma,bytes; };
struct ProgramPreparation {
    void *context;
    bool (*prepare)(void *,const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &,
                    const TegraGPUProgram::PreparedUpload *);
    const TegraGPUProgram::PreparedUpload *compiled;
};
// One in-flight job. The future concrete provider supplies owned resources,
// powered GR3D/host1x and configured channel FIFO before bind(). All calls are
// serialized by its lock. No method accepts user-provided host1x commands.
class Channel {
    Channel(const Channel &);
    Channel &operator=(const Channel &);
    Operations io;
    CommandStorage storage;
    uint32_t syncpoint,lastCompleted,target,put,counterBias;
    bool bound,inFlight,poisoned;
#if TEGRA30_PROFILE
    uint64_t (*profileClock)();
    uint64_t batchPhaseTicks[3];
#endif
    bool drained() const;
    Result fail();
    Result launch(uint32_t bytes,uint32_t *fence,uint32_t increments=1);
    uint32_t observedCounter() const {return io.readSyncpoint(io.context,syncpoint)+counterBias;}
public:
    Channel();
#if TEGRA30_PROFILE
    void setProfileClock(uint64_t (*clock)()){profileClock=clock;}
    uint64_t batchPhaseTime(unsigned i) const{return i<3?batchPhaseTicks[i]:0;}
#endif
    Result bind(const Operations &,const CommandStorage &,uint32_t ownedSyncpoint);
    // Bring-up probe only: GR3D OP_DONE syncpoint increment, no rendering.
    Result submitFenceProbe(uint32_t *fence);
    Result submitCopyQuad(const TegraGR3D::CopyQuad &,uint32_t *fence);
    Result submitCompositeQuad(const TegraGR3D::CompositeQuad &,uint32_t *fence);
    Result submitClippedCopyQuad(const TegraGR3D::ClippedCopyQuad &,uint32_t *fence);
    Result submitSourceOverQuad(const TegraGR3D::SourceOverQuad &,uint32_t *fence);
    // Private programmable path. The callback validates provider-owned pins
    // against the immutable bindings, publishes inputs and acquires a lease.
    // It must not mutate/reenter; success retains resources through drain.
    // Failed cache publication can retain its lease too; no launch follows,
    // and the caller must prove drain before output sync/retirement.
    Result submitProgramQuad(const TegraGR3D::ProgramQuad &,const ProgramPreparation &,uint32_t *fence);
    Result submitProgramBatch(const TegraGR3D::ProgramBatchItem *,uint32_t,
                              const ProgramBatchPreparation &,uint32_t *fence);
    Result poll(uint32_t *completed);
    bool pendingFence(uint32_t &physical,uint32_t &logical) const {
        if(!bound || !inFlight || poisoned)return false;
        logical=target;physical=target-counterBias;return true;
    }
    // Apple context selector0 result. Single query; output changes only when
    // both OP_DONE and channel drain have been proven. No resource retirement.
    uint32_t finish(uint32_t *completed);
    // Timeout stops fetching but cannot revoke DMA already dispatched to GR3D.
    // A faulted channel/storage stays quarantined for device reset by provider.
    Result timeout();
    Result release();
};
}
#endif
