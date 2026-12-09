/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30I2C5.h"
#include <libkern/OSAtomic.h>
namespace NexusI2C5 {
static IOLock *busLock;
static bool quiesced;
const void *gpioOwner() {return &busLock;}
bool acquire() {
    if (!busLock) {
        IOLock *candidate=IOLockAlloc();if (!candidate) return false;
        if (!OSCompareAndSwapPtr(0,candidate,(void * volatile *)&busLock)) IOLockFree(candidate);
    }
    IOLockLock(busLock);
    if(quiesced) {IOLockUnlock(busLock);return false;}
    return true;
}
void release() {IOLockUnlock(busLock);}
bool quiesce() {
    if(!acquire())return false;
    quiesced=true;release();return true;
}
}
