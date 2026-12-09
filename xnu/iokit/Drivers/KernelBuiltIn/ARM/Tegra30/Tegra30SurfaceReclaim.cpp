/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceReclaim.h"
#include "Tegra30Surface.h"
#include <kern/thread_call.h>
#if KERNEL
#include <sys/sysctl.h>
SYSCTL_DECL(_debug);
#endif
namespace TegraDisplay {
enum { ReclaimJobs=64,ReclaimBytes=8*1024*1024 };
struct SurfaceReleaseJob {
    SurfaceState *owner;Surface payload;thread_call_t call;
    unsigned charge;SurfaceReleaseJob *next;
};
// Serialized by the one platform registry; each 32-bit diagnostic read is
// atomic, but these independent sysctls are not a compound snapshot.
static unsigned reclaimPending,reclaimBytes,reclaimCompleted,reclaimFallback,reclaimFailed;
static bool reclaimStopping;
static SurfaceReleaseJob *reclaimQuarantine;
#if KERNEL
SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_reclaim_pending,CTLFLAG_RD,&reclaimPending,0,"");
SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_reclaim_bytes,CTLFLAG_RD,&reclaimBytes,0,"");
SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_reclaim_completed,CTLFLAG_RD,&reclaimCompleted,0,"");
SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_reclaim_fallback,CTLFLAG_RD,&reclaimFallback,0,"");
SYSCTL_UINT(_debug,OID_AUTO,tegra_surface_reclaim_failed,CTLFLAG_RD,&reclaimFailed,0,"");
#endif
static void releaseSurfaceJob(thread_call_param_t opaque,thread_call_param_t) {
    SurfaceReleaseJob *job=(SurfaceReleaseJob *)opaque;SurfaceState &state=*job->owner;
    // The payload is inaccessible to future lookups and owns every reference.
    // VM unwire/free runs outside the registry and producer submission locks.
    const bool released=releaseSurfacePayload(job->payload);
    IOLockLock(state.lock);
    if(released) {--reclaimPending;reclaimBytes-=job->charge;++reclaimCompleted;}
    else {
        ++reclaimFailed;job->next=reclaimQuarantine;reclaimQuarantine=job;
        // Keep failed backing and its complete byte/count charge. Registry
        // teardown is refused, as for the existing synchronous quarantine.
    }
    IOLockUnlock(state.lock);
    thread_call_t call=job->call;job->call=0;
    thread_call_free(call); // Safe from its own callback (thread_call.h).
    if(released)IOFree(job,sizeof(*job));
}
void initializeSurfaceReclaim(SurfaceState &state) {
    if(&state==&surfaceState && !reclaimPending)reclaimStopping=false;
}
bool prepareSurfaceReclaimCleanup(SurfaceState &state) {
    if(&state!=&surfaceState)return true;
    IOLockLock(state.lock);reclaimStopping=true;
    const bool idle=!reclaimPending;IOLockUnlock(state.lock);return idle;
}
bool deferSurfaceRelease(SurfaceState &state,Surface &surface) {
    if(&state!=&surfaceState || !state.lock || reclaimStopping || surface.id<=1 ||
       surface.references || surface.useCount || surface.gpuUseCount || surface.displayReaders ||
       surface.cpuReaders || surface.cpuWriters || surface.cpuQuarantined ||
       !surface.pixels || !surface.control)return false;
    const uint64_t heapCharge=(uint64_t)surface.g.bytes+surface.clientCharge+surface.mirrorCharge;
    const uint64_t charge=heapCharge+surface.valuesBytes;
    if(!charge || charge>ReclaimBytes || reclaimPending>=ReclaimJobs || reclaimBytes>ReclaimBytes ||
       charge>ReclaimBytes-reclaimBytes || heapCharge>state.heap || surface.valuesBytes>state.valuesHeap) {
        ++reclaimFallback;return false;
    }
    SurfaceReleaseJob *job=(SurfaceReleaseJob *)IOMalloc(sizeof(*job));
    if(!job){++reclaimFallback;return false;}
    bzero(job,sizeof(*job));job->owner=&state;job->payload=surface;job->charge=(unsigned)charge;
    job->call=thread_call_allocate_with_priority(releaseSurfaceJob,job,THREAD_CALL_PRIORITY_LOW);
    if(!job->call){IOFree(job,sizeof(*job));++reclaimFallback;return false;}
    ++reclaimPending;reclaimBytes+=(unsigned)charge;
    // Live IOSurface accounting ends here; physical backing remains bounded
    // by the separate 8MiB retirement budget until the worker releases it.
    state.heap-=(unsigned)heapCharge;state.valuesHeap-=surface.valuesBytes;
    bzero(&surface,sizeof(surface));thread_call_enter(job->call);return true;
}
}
