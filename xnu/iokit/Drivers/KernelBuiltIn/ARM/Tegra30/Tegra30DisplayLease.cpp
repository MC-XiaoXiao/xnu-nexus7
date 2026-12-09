/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30DisplayLease.h"
namespace TegraDisplay {
IOOptionBits scanoutAllocationOptions(const Geometry &g) {
    return surfaceState.scanoutWidth && surfaceState.scanoutHeight &&
        g.width==surfaceState.scanoutWidth && g.height==surfaceState.scanoutHeight &&
        g.format==BGRA && g.elementBytes==4 && (uint64_t)g.width*4==g.row &&
        (((uint64_t)g.row*g.height+4095)&~4095ULL)==g.bytes?
        kIOMemoryPhysicallyContiguous|kIOMemoryMapperNone|kIOMapCopybackCache:0;
}
IOReturn retainSurfaceScanoutReadLocked(uint32_t id,IOMemoryDescriptor *expected) {
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    if(!s || s->pixels!=expected)return kIOReturnNotFound;
    if(!s->scanoutCapable || s->clientMemory)return kIOReturnUnsupported;
    if(s->cpuQuarantined)return kIOReturnNotReady;
    if(s->cpuWriters)return kIOReturnBusy;
    if(!s->gpuUseCount)return kIOReturnNotReady;
    if(s->references==0xffffffffU || s->displayReaders==0xffffffffU ||
        s->gpuUseCount>=0xffffffffU-s->useCount)return kIOReturnNoResources;
    ++s->references;++s->gpuUseCount;++s->displayReaders;
    ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
    OSSynchronizeIO();return kIOReturnSuccess;
}
bool releaseSurfaceScanoutRead(uint32_t id,IOMemoryDescriptor *expected) {
    if(!surfaceState.lock)return false;
    IOLockLock(surfaceState.lock);Surface *s=surfaceState.find(id);
    const bool valid=s && s->pixels==expected && s->displayReaders &&
        s->gpuUseCount>=s->displayReaders && s->references>=s->gpuUseCount;
    if(valid) {
        --s->displayReaders;--s->gpuUseCount;
        ((uint32_t *)s->control->getBytesNoCopy())[3]=s->useCount+s->gpuUseCount;
        OSSynchronizeIO();surfaceState.drop(id);
    }
    IOLockUnlock(surfaceState.lock);return valid;
}
}
