/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_BATCH_H
#define TEGRA30_PROGRAM_BATCH_H
#include "Tegra30GR3DProgram.h"
#include "Tegra30RenderABI.h"
namespace TegraGR3D {
enum { MaxProgramBatchDraws=TegraRender::ProgramBatchDrawLimit };
// Kernel-owned immutable views, never a userspace packet or command stream.
// All image, vertex and command storage must remain pinned for the whole batch.
struct ProgramBatchItem {
    const ProgramQuad *quad;
    const TegraGPUProgram::PreparedUpload *compiled;
};
struct ProgramBatchInfo {uint32_t drawCount,wordCount;};
// Client fences use the full32-bit logical counter, including wrap. Channel
// rebases an idle owned hardware counter when absolute24-bit waits would not
// fit; the emitter still rejects unrepresentable hardware dependencies.
bool programBatchCounterRange(uint32_t completed,uint32_t draws);
ProgramResult measureProgramBatch(const ProgramBatchItem *,uint32_t draws,
    uint32_t completed,uint32_t syncpoint,ProgramBatchInfo &);
// Every draw uses the existing validator/emitter. Between draws, a Host1x
// wait on this channel's OP_DONE precedes the next GR3D state/texture update.
// Failure never publishes commands and preserves info. Scratch may change.
ProgramResult buildProgramBatch(const ProgramBatchItem *,uint32_t draws,
    uint32_t completed,uint32_t syncpoint,uint32_t *scratch,size_t capacityWords,
    ProgramBatchInfo &);
}
namespace TegraHost1x {
struct ProgramBatchPreparation {
    void *context;
    // Validate the union of all bindings and publish/lease it once. Even a
    // failed publication may hold pins; only proven channel drain retires them.
    bool (*prepare)(void *,const TegraGR3D::ProgramBatchItem *,uint32_t,
                    const TegraGR3D::ProgramBatchInfo &);
};
}
#endif
