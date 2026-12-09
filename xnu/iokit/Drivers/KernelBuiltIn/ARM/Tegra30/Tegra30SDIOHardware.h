/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SDIO_HARDWARE_H
#define TEGRA30_SDIO_HARDWARE_H
#include <stdint.h>
namespace Tegra30SDIOHardware {
inline uint32_t signalPad(uint32_t previous,bool clock) {
    // Tegra30 SDMMC3 CLK/CMD/DAT0..3 select SDMMC3 at mux index 2.
    // Index 0 on CLK/CMD selects UARTA and steals its receive input.
    return (previous&~0x7fU)|2U|0x20U|(clock?0U:8U);
}
}
#endif
