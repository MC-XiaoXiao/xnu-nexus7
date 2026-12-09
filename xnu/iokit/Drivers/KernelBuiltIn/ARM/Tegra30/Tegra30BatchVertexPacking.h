/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_BATCH_VERTEX_PACKING_H
#define TEGRA30_BATCH_VERTEX_PACKING_H
#include "Tegra30ProgramBatch.h"
namespace TegraBatchVertices {
struct Draw {uint32_t flags,attributeMask;};
struct Layout {uint32_t offsets[TegraGR3D::MaxProgramBatchDraws],bytes;};
// Immutable kernel input values only. Pack disjoint active attribute prefixes,
// keeping every original1KiB binding view and its validation unchanged.
// The zero/publication extent covers all such views; failure preserves output.
bool compact(const Draw *,uint32_t count,Layout &);
}
#endif
