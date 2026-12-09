/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_VALUES_H
#define TEGRA30_SURFACE_VALUES_H
#include <stdint.h>
#include <IOKit/IOReturn.h>
struct IOExternalMethodArguments;
namespace TegraDisplay {
enum { SetValuesSelector=11,CopyValuesSelector=12,RemoveValuesSelector=13,
       MaxSurfaceValuesBytes=16384,MaxSurfaceValuesKeys=64,SurfaceValuesHeapBytes=1024*1024 };
// Native IOSurfaceClient transport: UInt32 surface ID followed by an IOCF
// serialized array (set) or a nul-terminated UTF-8 key (copy/remove).
// An empty key copies/removes all values. Caller holds surfaceState.lock.
IOReturn surfaceValuesMethod(uintptr_t,uint32_t,IOExternalMethodArguments *);
}
#endif
