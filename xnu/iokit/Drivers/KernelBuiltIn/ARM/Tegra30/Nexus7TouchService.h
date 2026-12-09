/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NEXUS7_TOUCH_SERVICE_H
#define NEXUS7_TOUCH_SERVICE_H
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
namespace NexusTouch {
inline bool publishDigitizerUsage(IOService &service) {
    // iOS 6 SpringBoard's system-gesture HID client matches Digitizer/TouchPad
    // (13/12), including the built-in display digitizer. TouchScreen (13/4)
    // reaches ordinary touch handling but is excluded from that subscription.
    // Keep PrimaryUsage and DeviceUsagePairs consistent for native discovery.
    OSDictionary *pair=OSDictionary::withCapacity(2);
    OSArray *pairs=OSArray::withCapacity(1);
    OSNumber *page=OSNumber::withNumber(13,32),*usage=OSNumber::withNumber(12,32);
    bool ok=pair && pairs && page && usage;
    if (ok) ok=pair->setObject("DeviceUsagePage",page) && pair->setObject("DeviceUsage",usage) &&
        pairs->setObject(pair) && service.setProperty("DeviceUsagePairs",pairs) &&
        service.setProperty("PrimaryUsagePage",13,32) && service.setProperty("PrimaryUsage",12,32);
    if (page) page->release();if (usage) usage->release();
    if (pair) pair->release();if (pairs) pairs->release();
    return ok;
}
}
#endif
