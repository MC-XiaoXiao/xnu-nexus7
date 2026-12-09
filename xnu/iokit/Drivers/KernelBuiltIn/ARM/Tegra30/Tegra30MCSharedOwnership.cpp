/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30MCSharedOwnership.h"
namespace TegraGPU {
bool ownsGraphicsPair(const Control &control,TegraHost1x::Channel *channel,
                      Tegra30DMA::Domain kind,uint32_t asid) {
    if(kind!=Tegra30DMA::GR3DNV || asid!=GraphicsASID)return false;
    // Control::owns distinguishes NV and NV2 only when checking the ASID;
    // both select GraphicsASID. Its complete hardware pass checks all groups,
    // including both NV clients, all channels, clocks, resets and reservation.
    // The provider lock and exclusive platform ownership span this call and
    // PTE publication. A second identical pass adds no distinct predicate.
    if(!control.owns(kind,asid))return false;
    if(!channel)return true; // Cold installation has no bound channel yet.
    uint32_t completed=0;
    return channel->poll(&completed)==TegraHost1x::Success;
}
}
