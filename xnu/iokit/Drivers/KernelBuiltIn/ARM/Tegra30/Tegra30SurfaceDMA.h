/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_DMA_H
#define TEGRA30_SURFACE_DMA_H
#include <stdint.h>
#include "Tegra30DisplayABI.h"
#include "Tegra30MC.h"
namespace Tegra30SMMU { struct Domain; }
class IOMemoryDescriptor;
namespace Tegra30SurfaceDMA {
enum { PageBytes=4096, MaxPages=4096 };
struct Pinned {
    IOMemoryDescriptor *descriptor;
    uint64_t *pages;
    uint32_t count,bytes,surfaceID;
    TegraDisplay::Geometry geometry;
    Tegra30SMMU::Domain *domain;
    uint32_t iova,permissions;
    bool prepared;
    const Pinned *origin;
    mutable uint32_t borrowers;
    Pinned():descriptor(0),pages(0),count(0),bytes(0),surfaceID(0),domain(0),
        iova(0),permissions(0),prepared(false),origin(0),borrowers(0) {}
private:
    Pinned(const Pinned &);
    Pinned &operator=(const Pinned &);
};
// Pins a kernel-owned IOSurface descriptor and records every physical page.
// No user VA or unverified DMA address escapes this layer.
bool pin(IOMemoryDescriptor *,uint32_t,Pinned &);
// The queue retains the pool lease through unmapping. Reuse its validated
// physical page list rather than preparing/querying every page for every
// primitive. An origin cannot unpin while any such child remains mapped.
bool borrow(const Pinned &,Pinned &);
// Pins a global IOSurface ID and retains its registry reference and geometry.
// Caller holds provider/session lock; this function acquires surface lock.
bool pinSurface(uint32_t,Pinned &);
// Authorization and registry reference acquisition are atomic under the
// surface lock. owner is the task identity, never taken from user input.
bool pinOwnedSurface(uintptr_t owner,uint32_t,Pinned &);
// Maps a pinned resource into an already initialized, not-yet-installed
// domain. The whole resource is validated before the page table is changed.
bool mapPinned(Tegra30SMMU::Domain &,Pinned &,uint32_t,uint32_t);
// Live updates require the provider's MC/domain/consumer locks and proven idle
// engines. A quarantined mapping still retains the resource.domain relation.
Tegra30SMMU::UpdateResult mapInstalled(Tegra30SMMU::Domain &,const Tegra30MC::Operations &,
                                    Pinned &,uint32_t,uint32_t);
// Only Applied clears the relation and permits unpin. Rejected/Quarantined
// preserve pins even if the CPU PTEs were cleared.
Tegra30SMMU::UpdateResult unmapInstalled(Pinned &,const Tegra30MC::Operations &);
// Only after SMMU mappings were removed and DMA drained (or before mapping).
// Caller serializes against other prepare/complete operations on this backing.
// Unpin revokes its exact PTEs only before installation. False preserves all
// references and prepare ownership; the domain must outlive mapped resources.
bool unpin(Pinned &);
}
#endif
