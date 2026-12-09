/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GPU_COMMAND_MEMORY_H
#define TEGRA30_GPU_COMMAND_MEMORY_H
#include <stdint.h>
class IOBufferMemoryDescriptor;
class IOMemoryMap;
namespace TegraGPUCommandMemory {
// Caller owns a private, pinned command allocation; no client may map it.
// Initial full cache publication precedes the first command store. Subsequent
// stores may use a system barrier only while these mappings remain unchanged.
bool initialize(IOBufferMemoryDescriptor *,IOMemoryMap *,uint32_t);
}
#endif
