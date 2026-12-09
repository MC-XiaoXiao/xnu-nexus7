/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BRCM_FIRMWARE_H
#define BRCM_FIRMWARE_H
#include <stdint.h>
namespace BrcmWLAN {
struct Firmware {const uint8_t *bytes,*nvram;unsigned size,nvramSize;};
#if defined(BRCM_WLAN_FIRMWARE) && BRCM_WLAN_FIRMWARE
extern const Firmware firmware;
#else
static const Firmware firmware={0,0,0,0};
#endif
}
#endif
