/* SPDX-License-Identifier: BSD-2-Clause
 * Kernel networking target selection when building without an Apple SDK.
 */
#ifndef IO_NETWORK_TARGET_H
#define IO_NETWORK_TARGET_H
#if defined(KERNEL_PRIVATE) && !defined(__PRIVATE_SPI__)
#define __PRIVATE_SPI__ 1
#endif
#ifndef TARGET_OS_EMBEDDED
#if CONFIG_EMBEDDED
#define TARGET_OS_EMBEDDED 1
#else
#define TARGET_OS_EMBEDDED 0
#endif
#endif
#endif
