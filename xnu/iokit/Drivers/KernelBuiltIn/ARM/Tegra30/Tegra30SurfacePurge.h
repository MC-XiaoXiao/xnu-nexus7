/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_PURGE_H
#define TEGRA30_SURFACE_PURGE_H
#include <stdint.h>
#include <IOKit/IOReturn.h>
namespace TegraDisplay {
enum { SurfacePurgeSelector=23,PurgeNonVolatile=0,PurgeVolatile=1,
       PurgeEmpty=2,PurgeKeepCurrent=3 };
// Caller holds surfaceState.lock. Empty additionally requires the producer
// read barrier, held throughout the discard/cache/seed publication operation.
IOReturn setSurfacePurgeability(uintptr_t owner,uint32_t id,uint32_t state,uint32_t &previous);
}
#endif
