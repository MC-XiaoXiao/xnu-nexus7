/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_I2C5_H
#define TEGRA30_I2C5_H
#include <IOKit/IOLocks.h>
namespace NexusI2C5 {
// Both clients hold this lock over preparation and the entire packet transaction.
bool acquire();
void release();
// Wait for the active transaction, then refuse future scheduler-context users.
// The shutdown owner can subsequently use its bounded, lock-free polled bus.
bool quiesce();
// GPIO leases for the shared physical bus use the same owner in both clients.
const void *gpioOwner();
}
#endif
