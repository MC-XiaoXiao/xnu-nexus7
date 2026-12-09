/* SPDX-License-Identifier: BSD-2-Clause
 * Selected by TEGRA30_TOUCH_FAST_GPIO in kernel conf/files. Grouper's ELAN
 * bus supports400kHz. At least2us high and2us low limits GPIO reads to250kHz
 * before MMIO overhead, preserving fast-mode setup/hold and clock stretching.
 */
#include "Tegra30TouchHardware.h"
unsigned NexusTouch::gpioHalfPeriodUS() {return 2;}
