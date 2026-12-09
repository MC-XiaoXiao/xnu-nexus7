/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30DisplayLease.h"
namespace TegraDisplay {
IOReturn refreshSurfaceScanoutCPU(uint32_t id,IOMemoryDescriptor *expected) {
    if(!id || !expected || !surfaceState.lock)return kIOReturnBadArgument;
    IOLockLock(surfaceState.lock);
    Surface *s=surfaceState.ready?surfaceState.find(id):0;
    IOReturn result=!s || s->pixels!=expected?kIOReturnNotFound:
        !s->scanoutCapable || s->clientMemory?kIOReturnUnsupported:
        s->cpuQuarantined?kIOReturnNotReady:s->cpuWriters?kIOReturnBusy:
        !s->displayReaders || s->gpuUseCount<s->displayReaders?kIOReturnNotReady:
        refreshSurfaceBacking(*s);
    IOLockUnlock(surfaceState.lock);return result;
}
}
