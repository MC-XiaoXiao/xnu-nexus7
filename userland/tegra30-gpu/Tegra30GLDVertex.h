/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_VERTEX_H
#define TEGRA30_GLD_VERTEX_H
#include "Tegra30ShaderABI.h"
namespace TegraGLDVertex {
enum Status { Compiled=0, InvalidPP=1, UnsupportedPP=2, ResourceLimit=3 };
// Apple linear GLES2 PP -> Tegra30 vector instructions and binding maps.
// Floating precision qualifiers are minimums: this backend selects FP32 for
// every vertex float, including float-to-float MTC. This is NOT an exact
// emulator of Apple's F16/F12 storage or a generic non-GLES PP compiler.
// Output preserves original minimum precision and external uniform/varying
// indices for later GLD upload/linking. No borrowed pointers or command packets.
// Straight-line float comparisons produce private typed boolean temporaries
// as exact numeric0/1. Boolean MOV and float/boolean MTC preserve that
// representation; boolean attributes/outputs and integer operations are rejected.
// Boolean constants normalize once into owned numeric0/1 constant rows;
// NOT/ANL/ORL/XRL operate only on typed boolean temporaries/parameters.
// Boolean uniform words normalize to owned numeric0/1 values each submission.
// ANY/ALL reduce the declared source operand width, then splat the result to
// the destination mask. Wider reductions stage in private r29; scalar ones
// retain the direct MOV path and native temporary capacity.
// Generic DOT reduces source0 widths2..4; its native width1 form multiplies
// componentwise. DPH stages dot(a.xyz,b.xyz) then adds modified/swizzled b.w.
// XPD writes XYZ cross products through private r29; its fourth result is
// rejected. All three preserve original input rows and clamp only writeback.
// Bounded nested source-form Boolean IF/ELSE/ENDIF uses shared copy-on-write
// versions and typed result joins. Each join tests a captured Boolean with
// CC0, stages both predicated MOV alternatives in r29, then publishes once.
// Branch temporaries/outputs must be defined on every surviving path. Loops,
// early returns and condition-register IF forms remain unsupported.
// Failure preserves the entire output. Input range must be readable.
Status compileGLES2(const void *bytes,size_t length,Program &output);
}
#endif
