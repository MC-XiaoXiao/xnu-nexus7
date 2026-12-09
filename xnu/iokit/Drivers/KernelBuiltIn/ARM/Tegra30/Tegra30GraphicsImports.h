/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_IMPORTS_H
#define TEGRA30_GRAPHICS_IMPORTS_H
#include "Tegra30SurfaceDMA.h"
#include "Tegra30IOVA.h"
#include "Tegra30GraphicsResources.h"
namespace TegraGraphicsImports {
typedef uint64_t (*TimeSource)();
struct TimeSample {
    TimeSource clock;uint64_t &total,begin;
    TimeSample(TimeSource c,uint64_t &t):clock(c),total(t),begin(c?c():0) {}
    ~TimeSample(){if(clock)total+=clock()-begin;}
};
struct Timings {
    uint64_t map,publish,complete,release,publishTarget,publishTexture,publishPrivate;
#if TEGRA30_PROFILE
    uint64_t available,pin,reserve,removeMap,removePin;
#endif
    Timings():map(0),publish(0),complete(0),release(0),publishTarget(0),publishTexture(0),publishPrivate(0)
#if TEGRA30_PROFILE
        ,available(0),pin(0),reserve(0),removeMap(0),removePin(0)
#endif
    {}
};
// Kernel-private imports. Caller holds provider/domain/consumer locks and
// authorizes the surface ID before importing. No user DMA addresses accepted.
class Imports {
    Tegra30SurfaceDMA::Pinned pins[TegraGraphicsResources::MaxResources];
    uint32_t roles[TegraGraphicsResources::MaxResources];
    uint32_t imageIDs[TegraGraphicsResources::MaxResources];
    struct SurfaceUse {uint32_t id;IOMemoryDescriptor *backing;}
        surfaceUses[TegraGraphicsResources::MaxResources];
    TegraGraphicsResources::Table table;
    bool leased,cacheImages;
    bool cached[TegraGraphicsResources::MaxResources];
    bool displaySnapshots[TegraGraphicsResources::MaxResources];
    uint64_t jobImages;unsigned evictionCursor;
    uint64_t cacheHits,cacheMisses,cacheEvictions;
    unsigned leasedTarget;
    bool outputCompleted;
    uint64_t leasedOutputs,completedOutputs;
    TegraIOVA::Space space;
    TimeSource timeSource;Timings timings;
    Imports(const Imports &);Imports &operator=(const Imports &);
    int empty() const;
    bool evict(const Tegra30MC::Operations *);
    int available(const Tegra30MC::Operations *);
    bool reserve(unsigned,uint32_t &,const Tegra30MC::Operations *);
    int image(const TegraGR3D::Image &,uint32_t) const;
    int attachment(const TegraGR3D::Image &,uint32_t) const;
    int vertex(const TegraGR3D::Buffer &) const;
    bool map(Tegra30SMMU::Domain &,unsigned,uint32_t,uint32_t,const Tegra30MC::Operations *);
    bool publish(unsigned,bool output,bool prepare=true);
    bool hasSurfaceUses() const;
    bool takeSurfaceUse(unsigned,bool output);
    bool releaseSurfaceUses(bool retainedImages=false);
    bool surface(Tegra30SMMU::Domain &,uintptr_t,uint32_t,uint32_t &,uint32_t,const Tegra30MC::Operations *);
public:
    Imports();
    // Idle mappings own independent registry pins, bounded by the 64 MiB
    // IOVA space. Every use still requires a fresh authorized pool lease.
    void enableImageCache(){cacheImages=true;}
    bool keepsIdleMappings() const{return cacheImages;}
    uint64_t imageCacheHits() const{return cacheHits;}
    uint64_t imageCacheMisses() const{return cacheMisses;}
    uint64_t imageCacheEvictions() const{return cacheEvictions;}
    void setTimeSource(TimeSource source){timeSource=source;}
    const Timings &getTimings() const {return timings;}
    // iova is an output only, preserved on failure; allocation is kernel-owned.
    bool importSurface(Tegra30SMMU::Domain &,uint32_t id,uint32_t &iova,uint32_t roles,
                       const Tegra30MC::Operations *live=0);
    bool importOwnedSurface(Tegra30SMMU::Domain &,uintptr_t owner,uint32_t id,uint32_t &iova,
                            uint32_t roles,const Tegra30MC::Operations *live);
    // Kernel-only leased pool backing; caller retains the pool lease until
    // this independently pinned/mapped resource has been removed.
    bool importLeasedImage(Tegra30SMMU::Domain &,const Tegra30SurfaceDMA::Pinned &,
                           uint32_t &iova,uint32_t roles,const Tegra30MC::Operations *);
    bool describeImage(uint32_t iova,TegraGR3D::Image &) const;
    // Kernel-owned LCD snapshots only; these never enter a client resource pool.
    bool importDisplaySnapshot(Tegra30SMMU::Domain &,IOMemoryDescriptor *,
        const TegraDisplay::Geometry &,uint32_t &,const Tegra30MC::Operations *);
    bool importDisplaySource(Tegra30SMMU::Domain &,uint32_t,IOMemoryDescriptor *,
        uint32_t &,const Tegra30MC::Operations *);
    bool importLeasedAttachment(Tegra30SMMU::Domain &,const Tegra30SurfaceDMA::Pinned &,
                               uint32_t &iova,uint32_t role,const Tegra30MC::Operations *);
    bool describeAttachment(uint32_t iova,uint32_t role,TegraGR3D::Image &) const;
    bool importVertices(Tegra30SMMU::Domain &,IOMemoryDescriptor *,uint32_t bytes,uint32_t &iova,
                        const Tegra30MC::Operations *live=0);
    bool remove(uint32_t iova,const Tegra30MC::Operations *live=0);
    // Global IOSurfaceIsInUse votes clear only once every pin/mapping is
    // retired. Partial MC cleanup keeps them busy; repeated cleanup retries
    // only still-owned votes and never changes root clients' local counts.
    bool releaseAll(const Tegra30MC::Operations *live=0);
    // After proven drain: release per-job pins and use votes, retaining only
    // independently owned healthy image and private vertex mappings.
    bool releaseJob(const Tegra30MC::Operations *);
    bool prepareCopy(const TegraGR3D::CopyQuad &);
    bool prepareSourceOver(const TegraGR3D::SourceOverQuad &);
    bool prepareProgram(const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &,
                        const TegraGPUProgram::PreparedUpload *compiled=0);
    static bool prepareProgramCallback(void *,const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &,
                                       const TegraGPUProgram::PreparedUpload *);
    bool prepareProgramBatch(const TegraGR3D::ProgramBatchItem *,uint32_t,const TegraGR3D::ProgramBatchInfo &);
    static bool prepareProgramBatchCallback(void *,const TegraGR3D::ProgramBatchItem *,uint32_t,
                                            const TegraGR3D::ProgramBatchInfo &);
    // Only after actual OP_DONE + channel drain or a proven reset. Failed
    // publication/launch and timeout preserve the lease and all backing.
    void retire();
    // Call only after OP_DONE AND channel drain. Synchronize the leased target
    // plus selected depth/stencil attachments; publish the color IOSurface
    // modification seed once, before exposing a
    // completion counter or releasing the lease. Repeating after success is
    // idempotent; failed cache/metadata publication preserves the lease.
    bool completeOutput();
    bool hasLease() const { return leased; }
};
}
#endif
