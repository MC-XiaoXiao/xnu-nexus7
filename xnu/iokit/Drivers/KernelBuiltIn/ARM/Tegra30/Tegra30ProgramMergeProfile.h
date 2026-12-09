/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_MERGE_PROFILE_H
#define TEGRA30_PROGRAM_MERGE_PROFILE_H
#include "Tegra30RenderProgram.h"
namespace TegraMergeProfile {
struct Counts { unsigned draws,pairs,code,state,uniforms,eligible; };
// Read-only estimate within one validated catalog input batch. No rendering,
// packet, primitive, fence or resource lifetime is changed by this observer.
Counts inspect(const TegraRender::ProgramFrame *const *,const uint64_t *,const uint32_t *,unsigned);
void record(const Counts &);
}
#endif
