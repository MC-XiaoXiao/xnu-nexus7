/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_RESOURCES_H
#define TEGRA30_SURFACE_RESOURCES_H
#include "Tegra30SurfaceDMA.h"
#include "Tegra30RenderABI.h"
namespace TegraRender {class Queue;}
namespace TegraSurfaceResources {
// A UI may retain many small image/glyph backings while each draw leases
// only its active textures. Slot count is independent of the byte budget.
enum { Capacity=TegraDisplay::MaxSurfaces,BudgetBytes=TegraDisplay::HeapBytes };
// Provider-lock serialized share-group images. Pins here are never mapped.
// The queue independently pins/maps leased backing and retains this pool
// through drain/quarantine, including after the last user endpoint closes.
class Pool {
    struct Entry {
        Tegra30SurfaceDMA::Pinned pin;
        uint64_t id;uint32_t roles,leases;bool released,poisoned;
        Entry():id(0),roles(0),leases(0),released(false),poisoned(false){}
    } entries[Capacity];
    uintptr_t task;uint32_t identity,nextID,allocated,references;
    // All pools share the provider lock. Private attachment pages also have
    // a global bound, so opening more share groups cannot bypass the budget.
    static uint32_t attachmentAllocated;
    Pool(const Pool &);Pool &operator=(const Pool &);
    ~Pool();
    Entry *find(uint64_t);
    bool hasBackingAlias(const Entry &) const;
    void dispose(Entry &);
    friend class TegraRender::Queue;
    // Only the queue may duplicate a lease already held by its accepted
    // pending inputs. Released client IDs remain unavailable to new requests.
    uint32_t leaseRetained(uint64_t,uint32_t,const Tegra30SurfaceDMA::Pinned *&);
public:
    Pool(uintptr_t owner,uint32_t shareID);
    bool retain();
    void dropReference();
    // Distinct IDs retain separate roles/leases. Charge each underlying
    // kernel backing once, including aliases awaiting their last GPU lease.
    uint32_t create(const TegraRender::ImportSurface &,TegraRender::ImageResource &);
    uint32_t create(const TegraAttachment::Allocate &,TegraRender::ImageResource &);
    // Provider has drained its channel. A live GPU lease still rejects clear.
    // Cache failures quarantine this allocation; they cannot trigger replay.
    uint32_t clear(const TegraAttachment::Clear &);
    uint32_t release(uint64_t);
    // Output is a borrowed kernel pin, valid until retire. User metadata and
    // resource finalizers cannot change its identity, roles or geometry.
    // CPU writers block every lease; CPU readers block target/write leases.
    // Provider lock serializes this check through eventual GPU launch.
    uint32_t lease(uint64_t,uint32_t roles,const Tegra30SurfaceDMA::Pinned *&);
    uint32_t retire(uint64_t);
};
}
#endif
