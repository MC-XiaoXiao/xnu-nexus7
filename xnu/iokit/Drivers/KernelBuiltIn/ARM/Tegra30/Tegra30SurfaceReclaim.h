/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_RECLAIM_H
#define TEGRA30_SURFACE_RECLAIM_H
namespace TegraDisplay {
struct Surface;class SurfaceState;
// Caller holds the registry. A true return transfers every dead backing
// reference; no client, GPU, CPU or display owner may remain.
bool deferSurfaceRelease(SurfaceState &,Surface &);
void initializeSurfaceReclaim(SurfaceState &);
// Marks stopping and refuses teardown while any job or quarantine owns state.
bool prepareSurfaceReclaimCleanup(SurfaceState &);
// Owned detached payload only; no registry lookup or accounting is performed.
bool releaseSurfacePayload(Surface &);
}
#endif
