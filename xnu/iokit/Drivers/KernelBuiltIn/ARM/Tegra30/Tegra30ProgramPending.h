/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_PENDING_H
#define TEGRA30_PROGRAM_PENDING_H
#include "Tegra30ProgramInput.h"
#include "Tegra30RenderQueue.h"
namespace TegraRender {
class ProgramBatchInput;
// Provider-lock serialized, bounded CPU inputs awaiting one hardware batch.
// Acceptance transfers every shader/vertex byte and takes resource/use leases;
// client release or another native Begin cannot invalidate an accepted draw.
class ProgramPending {
    enum {LeaseLimit=ProgramBatchDrawLimit*19};
    struct Lease {uint64_t id;const Tegra30SurfaceDMA::Pinned *image;uint32_t roles;bool vote;};
    ProgramInput inputs[ProgramBatchDrawLimit];
    Lease leases[LeaseLimit];
    TegraSurfaceResources::Pool *pool;
    TegraHost1x::Channel *acceptedChannel;
    uint32_t owner,count,leaseCount,base;
    bool failed,launched;
    bool clear();
    ProgramPending(const ProgramPending &);ProgramPending &operator=(const ProgramPending &);
public:
    ProgramPending();
    uint32_t appendProgram(uint32_t,TegraSurfaceResources::Pool &,ProgramInput &,TegraHost1x::Channel &,Receipt &,
                           const Queue *predecessor=0);
    // Atomic CPU admission: no receipt or GPU launch on a rejected batch.
    uint32_t appendBatch(uint32_t,TegraSurfaceResources::Pool &,ProgramBatchInput &,TegraHost1x::Channel &,Receipt &,
                         const Queue *predecessor=0);
    uint32_t flush(Queue &);
    // Never cancel work visible to a live endpoint. A closed endpoint's CPU
    // inputs may be discarded only after actual channel/mapping retirement.
    bool abandon(uint32_t,Queue &,TegraHost1x::Channel &);
    bool busy() const{return count!=0;}
    bool owns(uint32_t session) const{return count && owner==session && session;}
    bool error() const{return failed;}
    uint32_t size() const{return count;}
};
}
#endif
