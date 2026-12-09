/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DISPLAY_LEASE_H
#define TEGRA30_DISPLAY_LEASE_H
#include "Tegra30Surface.h"
namespace TegraDisplay {
// Registry lock held; dimensions come from the attached LCD, not a task VA.
IOOptionBits scanoutAllocationOptions(const Geometry &);
// A display vote is independent of the queued producer's vote. It blocks
// writers until a confirmed scanout replacement or an owned-image handoff.
IOReturn retainSurfaceScanoutReadLocked(uint32_t,IOMemoryDescriptor *);
bool releaseSurfaceScanoutRead(uint32_t,IOMemoryDescriptor *);
// CPU reads of an already retained GPU image need no new producer barrier:
// the exact display vote excludes writers and predates the completed flip.
IOReturn refreshSurfaceScanoutCPU(uint32_t,IOMemoryDescriptor *);
}
#endif
