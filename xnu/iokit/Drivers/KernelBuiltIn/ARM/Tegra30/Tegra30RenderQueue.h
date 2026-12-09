/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_RENDER_QUEUE_H
#define TEGRA30_RENDER_QUEUE_H
#include "Tegra30RenderABI.h"
#include "Tegra30GraphicsImports.h"
#include "Tegra30SurfaceResources.h"
#include "Tegra30Host1x.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
namespace TegraGPUProgram {struct Layout;class PreparedUpload;}
namespace TegraRender {
struct ProgramFrame;
class ProgramInput;
class ProgramPending;
// One surface/quad job on the provider's exclusive GR3D channel. All calls
// hold graphicsSessionLock AND MC ownership through MC Operations. Task IDs
// authorize surfaces; nonreused session IDs authorize completion/abandonment.
// This object and its domain/imports MUST outlive outstanding/quarantined DMA.
class Queue {
    TegraHost1x::Channel *channel;
    TegraGraphicsImports::Imports *imports;
    Tegra30SMMU::Domain *domain;
    Tegra30MC::Operations mc;
    IOBufferMemoryDescriptor *vertices,*batchVertices;
    void *batchWorkspace;
    size_t batchWorkspaceBytes;
    uint32_t owner,fence;
    bool active,submitted,drained,retireIdleCache;
    TegraSurfaceResources::Pool *resources;
    uint64_t resourceIDs[64];uint32_t resourceCount,jobDraws;
    TegraGraphicsImports::TimeSource timeSource;uint64_t cleanupTicks;
#if TEGRA30_PROFILE
    uint64_t batchTicks[6],batchAttempts;
#endif
    Queue(const Queue &);Queue &operator=(const Queue &);
    bool hardwareReady() const;
    bool cleanup();
    uint32_t collect(uint32_t *completed);
    uint32_t submitImages(uintptr_t task,const Frame &,const Tegra30SurfaceDMA::Pinned *const *,const ImageQuad *,const uint32_t *,Receipt &);
    uint32_t submitResources(uint32_t,TegraSurfaceResources::Pool &,const ResourceFrame &,const ImageQuad *,const uint32_t *,Receipt &);
    uint32_t submitProgramChecked(uint32_t,TegraSurfaceResources::Pool &,const ProgramFrame &,
                                  const TegraGPUProgram::Layout &,Receipt &,
                                  const TegraGPUProgram::PreparedUpload *compiled=0);
    friend class ProgramPending;
    uint32_t submitProgramBatchChecked(uint32_t,TegraSurfaceResources::Pool &,
        const ProgramInput *const *,uint32_t,Receipt &,bool retained);
public:
    Queue();
    ~Queue();
    void setTimeSource(TegraGraphicsImports::TimeSource source){timeSource=source;}
    uint64_t getCleanupTicks() const {return cleanupTicks;}
    uint64_t getBatchTicks(unsigned part) const {
#if TEGRA30_PROFILE
        return part<6?batchTicks[part]:0;
#else
        (void)part;return 0;
#endif
    }
    uint64_t getBatchAttempts() const {
#if TEGRA30_PROFILE
        return batchAttempts;
#else
        return 0;
#endif
    }
    // Does not bind a host channel, establish MC ownership or enable hardware.
    bool configure(TegraHost1x::Channel &,TegraGraphicsImports::Imports &,
                   Tegra30SMMU::Domain &,const Tegra30MC::Operations &);
    uint32_t submit(uint32_t session,uintptr_t task,const Frame &,Receipt &);
    uint32_t submit(uint32_t session,TegraSurfaceResources::Pool &,const ResourceFrame &,Receipt &);
    uint32_t submit(uint32_t session,TegraSurfaceResources::Pool &,const ImageQuad &,Receipt &);
    uint32_t submit(uint32_t session,TegraSurfaceResources::Pool &,const ImageComposite &,Receipt &);
    // Raw kernel snapshots are validated here. The ProgramInput overload
    // reuses its private validation of the same immutable owned bytes; callers
    // hold graphicsSessionLock through acquire, submit and recycle.
    uint32_t submitProgram(uint32_t session,TegraSurfaceResources::Pool &,const ProgramFrame &,Receipt &);
    uint32_t submitProgram(uint32_t session,TegraSurfaceResources::Pool &,const ProgramInput &,Receipt &);
    uint32_t submitProgramBatch(uint32_t session,TegraSurfaceResources::Pool &,
                               const ProgramInput *const *,uint32_t count,Receipt &);
    uint32_t drawCount() const {return jobDraws;}
    uint32_t finish(uint32_t session,uint32_t *completed);
    // Closing a client retires idle imports, including their IOSurface pins.
    // A live job defers that retirement until completion/cache publication.
    // An orphan cannot be mistaken for another session at a reused address.
    void abandon(uint32_t session);
    uint32_t reap(uint32_t *completed);
    // Provider-only polling for read-only Apple event counters. Publication
    // still occurs only after output cache synchronization and MC unmapping.
    uint32_t poll(uint32_t *completed);
    bool shutdown();
    bool busy() const { return active; }
    bool owns(uint32_t session) const { return active && owner==session && session; }
};
}
#endif
