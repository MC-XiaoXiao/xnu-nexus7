/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_USB_DEVICE_TRACE_H
#define NEXUS7_USB_DEVICE_TRACE_H
namespace NexusUSB {
#if TEGRA30_USB_TRACE
void trace(const char *,...) __attribute__((format(printf,1,2)));
#else
inline void trace(const char *,...) __attribute__((format(printf,1,2)));
inline void trace(const char *,...) {}
#endif
}
#endif
