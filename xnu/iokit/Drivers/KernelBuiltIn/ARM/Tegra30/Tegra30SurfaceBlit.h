/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_BLIT_H
#define TEGRA30_SURFACE_BLIT_H
#include "Tegra30SurfaceAcceleratorABI.h"
#include "Tegra30RenderABI.h"
namespace TegraSurfaceAccelerator {
// Decode native integer rectangles and quarter-pixel source/destination
// offsets into an owned ImageQuad. Geometries/resources come from authorized
// pinned surfaces; callers never supply GPU/CPU addresses. Failure keeps out.
bool buildBlitQuad(const Blit &,const TegraDisplay::Geometry &target,
    const TegraDisplay::Geometry &source,uint64_t targetResource,uint64_t sourceResource,
    TegraRender::ImageQuad &out);
}
#endif
