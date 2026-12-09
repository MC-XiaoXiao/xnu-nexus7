/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceProfile.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
extern "C" {
#include <kern/clock.h>
}
SYSCTL_DECL(_debug);
namespace TegraSurfaceProfile {
namespace {
enum { Capacity=512 };
struct Event {uint64_t began,ended;uint32_t operation,id,bytes,flags;};
struct Snapshot {
    uint32_t version,count,dropped,capacity;
    uint64_t calls[Operations],ticks[Operations];
    Event events[Capacity];
};
typedef char EventSize[sizeof(Event)==32?1:-1];
Snapshot history={};
IOSimpleLock *guard;
unsigned enabled;
static int readHistory SYSCTL_HANDLER_ARGS {
    (void)oidp;(void)arg1;(void)arg2;
    if(!guard)return ENXIO;
    Snapshot *copy=(Snapshot *)IOMalloc(sizeof(Snapshot));if(!copy)return ENOMEM;
    IOInterruptState irq=IOSimpleLockLockDisableInterrupt(guard);
    memcpy(copy,&history,sizeof(Snapshot));
    IOSimpleLockUnlockEnableInterrupt(guard,irq);
    const int result=SYSCTL_OUT(req,copy,sizeof(Snapshot));IOFree(copy,sizeof(Snapshot));return result;
}
static SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_profile,
    CTLFLAG_RW|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&enabled,0,"Enable bounded surface latency observations");
static SYSCTL_PROC(_debug,OID_AUTO,tegra_surface_events,
    CTLTYPE_OPAQUE|CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,
    0,0,readHistory,"S,nexus7_surface_events","Version1; 8 call/tick totals; up to512 events at least500us; raw mach ticks");
}
void initialize() {
    if(guard)return;
    guard=IOSimpleLockAlloc();if(!guard)return;
    history.version=1;history.capacity=Capacity;
    sysctl_register_oid(&sysctl__debug_tegra_surface_profile);
    sysctl_register_oid(&sysctl__debug_tegra_surface_events);
}
Scope::Scope(Operation op,uint32_t identity,uint32_t length,uint32_t attributes):
    began(guard && enabled?mach_absolute_time():0),operation(op),id(identity),bytes(length),flags(attributes){}
Scope::~Scope() {
    if(!began || operation>=Operations)return;
    const uint64_t ended=mach_absolute_time(),delta=ended-began;uint64_t ns=0;
    (absolutetime_to_nanoseconds)(delta,&ns);
    IOInterruptState irq=IOSimpleLockLockDisableInterrupt(guard);
    ++history.calls[operation];history.ticks[operation]+=delta;
    if(ns>=500000) {
        if(history.count<Capacity) {
            Event event={began,ended,operation,id,bytes,flags};history.events[history.count++]=event;
        }else ++history.dropped;
    }
    IOSimpleLockUnlockEnableInterrupt(guard,irq);
}
}
