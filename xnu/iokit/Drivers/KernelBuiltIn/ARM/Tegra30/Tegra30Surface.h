/* SPDX-License-Identifier: BSD-2-Clause
 * IOSurface backing is shared by scanout and accelerator services.
 * Caller holds surfaceState.lock across lookup/use/drop; pointers never escape it.
 */
#ifndef TEGRA30_SURFACE_H
#define TEGRA30_SURFACE_H
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include "Tegra30DisplayABI.h"
#include "Tegra30SurfaceAccess.h"
class OSDictionary;
namespace TegraDisplay {
struct Surface {
    uint32_t id, references, useCount,gpuUseCount;
    uint32_t cpuReaders,cpuWriters,displayReaders;
    bool scanoutCapable;
    bool cpuQuarantined;
    // GPU-only draws may share an already published, invalidated CPU view.
    // Every CPU access revokes it and invalidates again after GPU completion.
    bool gpuCacheInvalid;
    Geometry g;
    IOBufferMemoryDescriptor *pixels,*control;
    // Imported CPU alias remains distinct from the canonical GPU allocation.
    IOMemoryDescriptor *clientMemory;
    IOMemoryMap *clientMap;
    IOBufferMemoryDescriptor *clientMirror;
    task_t clientTask;
    uint32_t clientAddress,clientCharge,mirrorCharge;
    bool clientPrepared,clientSnapshotValid;
    IODirection clientDirection;
    Geometry clientGeometry;
    OSDictionary *values;
    uint32_t valuesBytes,purgeability;
};
class SurfaceState {
    Surface *allocateStorage(const Geometry &,bool initializePixels);
public:
    IOLock *lock;
    uint32_t nextID,heap,valuesHeap,scanoutWidth,scanoutHeight;
    bool ready;
    Surface surfaces[MaxSurfaces];
    SurfaceAccess access;
    bool initialize();
    void cleanup();
    Surface *find(uint32_t id);
    void drop(uint32_t id);
    Surface *allocate(const Geometry &g);
    Surface *wrap(task_t,const Geometry &);
};
extern SurfaceState surfaceState;
// Caller holds the registry and has established producer idleness before
// reading pixels. GPU acquisition calls this before launching any commands.
IOReturn refreshSurfaceBacking(Surface &);
IOReturn publishSurfaceCPUStores(Surface &,bool fromMirror=false);
// Actual queue publication only; deferred M2 retention must not read pixels.
IOReturn prepareSurfaceGPUBacking(uint32_t,IOMemoryDescriptor *);
IOReturn completeSurfaceGPUBacking(uint32_t,IOMemoryDescriptor *);
// Kernel-only display notification router. Callback must enqueue without
// acquiring the display workloop or producer/session lock; caller may own it.
bool installDisplayNotifications(IOService *,uint32_t,IOReturn (*)(IOService *,uintptr_t,uint32_t,uint32_t,bool));
void uninstallDisplayNotifications(IOService *,uint32_t);
IOReturn validateDisplayNotification(uintptr_t owner,uint32_t display,uint32_t transaction,uint32_t layer);
IOReturn postDisplayNotification(uintptr_t owner,uint32_t display,uint32_t transaction,uint32_t layer);
// Accept and retain exact task-authorized backing for deferred display reads.
// Outputs are preserved on failure. Release with releaseSurfaceGPUUse.
IOReturn retainOwnedSurfaceUse(uintptr_t,uint32_t,IOMemoryDescriptor *&,Geometry &);
// Optional producer barrier, installed before publishing a GPU provider.
// Successful begin keeps the producer submission lock held until end. Both
// callbacks execute without surfaceState.lock; begin must unlock on failure.
// Registration retains its provider for the lifetime of live DMA ownership.
// No GPU compilation-unit dependency is introduced into the display bridge.
typedef IOReturn (*SnapshotCopy)(IOService *,uint32_t,IOMemoryDescriptor *,IOBufferMemoryDescriptor *,const Geometry &,bool &,uint64_t &,bool);
bool installSurfaceReadBarrier(IOService *,IOReturn (*begin)(IOService *,bool wait),void (*end)(IOService *),SnapshotCopy=0);
// Called with the GPU provider/session lock held. CPU acquisition takes that
// same lock before adding cache-access votes. These votes do not exclude GPU
// access: a CPU caller may synchronously delegate rendering while locked.
// The caller orders pixel access against its GPU work. Write=false is sampling.
IOReturn surfaceGPUAccess(uint32_t id,bool write);
// GPU jobs own separate global use votes, not a root client's local count.
// A vote also owns one registry reference to the exact backing. Keep it until
// drain/cache publication and mapping retirement, including failed launches
// whose idle state is still unproven. Calls follow provider -> registry order.
IOReturn retainSurfaceGPUUse(uint32_t id,IOMemoryDescriptor *expected,bool write);
bool releaseSurfaceGPUUse(uint32_t id,IOMemoryDescriptor *expected);
// Only after proven GPU completion and successful output cache publication.
// The expected descriptor binds the update to the exact kernel-owned backing.
// Caller serializes completion retries and must publish each job only once.
bool publishSurfaceGPUWrite(uint32_t id,IOMemoryDescriptor *expected);
// Order: registration/read coordinator -> producer/session -> surface registry.
// Success holds the surface registry plus any producer lock until destruction,
// covering the actual CPU pixel read, not just a completion snapshot. With no
// GPU provider it still serializes reads against future barrier registration.
class SurfaceReadLock {
    IOLock *coordination;
    IOService *producer;
    void (*finish)(IOService *);
    bool surfaceLocked;
    SurfaceReadLock(const SurfaceReadLock &);
    SurfaceReadLock &operator=(const SurfaceReadLock &);
public:
    SurfaceReadLock():coordination(0),producer(0),finish(0),surfaceLocked(false){}
    ~SurfaceReadLock();
    IOReturn acquire(bool wait=true);
    // Keeps the coordinator/producer lock; temporarily releases the registry
    // while the producer copies an already retained source to owned storage.
    IOReturn copySnapshot(uint32_t,IOMemoryDescriptor *,IOBufferMemoryDescriptor *,const Geometry &,bool &,uint64_t &,bool needOpacity=true);
};
}
IOService *tegra30_create_surface_service();
#endif
