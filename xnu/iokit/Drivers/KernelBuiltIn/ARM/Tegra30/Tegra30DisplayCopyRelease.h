/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DISPLAY_COPY_RELEASE_H
#define TEGRA30_DISPLAY_COPY_RELEASE_H
#include <IOKit/IOReturn.h>
#include <stdint.h>
class IOMemoryDescriptor;
namespace TegraDisplay {
// Caller has completed its immutable snapshots and dropped the read
// coordinator. Clear each retired vote even if a later retirement fails.
IOReturn releaseCopiedProducerUses(uint32_t ids[3],IOMemoryDescriptor *backings[3]);
}
#endif
