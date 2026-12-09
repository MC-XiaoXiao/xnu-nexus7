/* SPDX-License-Identifier: BSD-2-Clause
 * IOSurfaceClient selector23 over pinned linear backing. Native state values
 * are independent of IOMemoryDescriptor's differently numbered VM options.
 */
#include "Tegra30Surface.h"
#include "Tegra30SurfacePurge.h"
namespace TegraDisplay {
IOReturn setSurfacePurgeability(uintptr_t owner,uint32_t id,uint32_t state,uint32_t &previous) {
    if(!owner || !id || state>PurgeKeepCurrent)return kIOReturnBadArgument;
    Surface *surface=surfaceState.find(id);
    if(!surface)return kIOReturnNotFound;
    if(!surfaceState.access.allows(owner,id))return kIOReturnNotPermitted;
    if(surface->purgeability>PurgeEmpty)return kIOReturnError;
    const uint32_t old=surface->purgeability;
    if(state==PurgeKeepCurrent) {previous=old;return kIOReturnSuccess;}
    if(surface->cpuQuarantined)return kIOReturnNotReady;
    if(state==PurgeEmpty) {
        if(surface->clientMemory && surface->clientDirection!=kIODirectionInOut)return kIOReturnNotPermitted;
        // A VM reclaim would invalidate pages retained by pool/SMMU pins.
        // Discard contents in-place instead; ownership, geometry and physical
        // backing remain stable. Volatile is advisory, with no automatic
        // reclaim while the registry owns these nonpageable allocations.
        if(surface->useCount || surface->gpuUseCount || surface->cpuReaders || surface->cpuWriters)
            return kIOReturnBusy;
        void *pixels=surface->pixels->getBytesNoCopy();
        if(!pixels)return kIOReturnNotReady;
        bzero(pixels,surface->g.bytes);
        if(surface->clientMemory)bzero((void *)surface->clientMap->getAddress(),surface->clientGeometry.bytes);
        // The allocation uses IOBufferMemoryDescriptor's nonpageable,
        // auto-prepared kernel/user-shared path, also used by CPU unlock.
        IOReturn result=publishSurfaceCPUStores(*surface);
        if(result==kIOReturnSuccess && surface->clientMemory)
            result=surface->pixels->performOperation(kIOMemoryIncoherentIOStore,0,surface->g.bytes);
        surface->purgeability=PurgeEmpty;
        if(result!=kIOReturnSuccess) {
            // Contents were changed, but cannot be published as GPU-readable.
            // Keep the backing quarantined rather than report intact pixels.
            surface->cpuQuarantined=true;return result;
        }
        ++((uint32_t *)surface->control->getBytesNoCopy())[2];
        OSSynchronizeIO();
    }else surface->purgeability=state;
    previous=old;return kIOReturnSuccess;
}
}
