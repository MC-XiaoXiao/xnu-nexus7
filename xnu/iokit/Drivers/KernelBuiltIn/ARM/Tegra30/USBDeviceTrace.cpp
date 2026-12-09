/* SPDX-License-Identifier: BSD-2-Clause
 * Verbose successful USB transport diagnostics, selected by kernel conf/files.
 */
#include "USBDeviceTrace.h"
#if TEGRA30_USB_TRACE
#include <IOKit/IOLib.h>
#include <stdarg.h>
void NexusUSB::trace(const char *format,...) {
    va_list args;va_start(args,format);IOLogv(format,args);va_end(args);
}
#endif
