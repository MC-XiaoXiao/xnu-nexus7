/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_CLOCK_POLICY_H
#define TEGRA30_GRAPHICS_CLOCK_POLICY_H
#include <stdint.h>
namespace TegraGPU {
// Board/supply/fuse gate for the 408 MHz PLLP leaf. NVIDIA's Tegra3 DVFS
// tables allow at least 416 MHz on both SKU83 package families at 1.2 V.
// The larger 195 core-speedo floor covers both packages. Raw LP speedo
// excludes fractional fuse bits. Unknown boards/supplies keep 102 MHz.
inline uint32_t graphicsClockPolicy(uint32_t coreUV,uint32_t sku,uint32_t speedo) {
    return coreUV>=1200000 && coreUV<=1350000 && sku==0x83 &&
        (speedo&0xffffU)*4U>=195U?408000000U:102000000U;
}
uint32_t verifiedGraphicsClock();
}
#endif
