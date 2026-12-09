/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_MC_SHARED_OWNERSHIP_H
#define TEGRA30_MC_SHARED_OWNERSHIP_H
#include "Tegra30GPUControl.h"
#include "Tegra30Host1x.h"
namespace TegraGPU {
// Only the provider's exclusively reserved, shared NV/NV2 address space.
bool ownsGraphicsPair(const Control &,TegraHost1x::Channel *,Tegra30DMA::Domain,uint32_t);
}
#endif
