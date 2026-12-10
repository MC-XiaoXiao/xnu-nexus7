/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_MERGE_PROFILE_H
#define TEGRA30_PROGRAM_MERGE_PROFILE_H
#include "Tegra30RenderProgram.h"
#include <string.h>
namespace TegraMergeProfile {
enum { GeometryFlags=TegraRender::ProgramTriangleList|TegraRender::ProgramTriangleFan|
    TegraRender::ProgramThreeVertices|TegraRender::ProgramPackedList|TegraRender::ProgramVertexCountMask };
inline bool sameState(const TegraRender::ProgramFrame &a,const TegraRender::ProgramFrame &b) {
    typedef TegraRender::ProgramFrame Frame;
    const size_t head=__builtin_offsetof(Frame,vertex)-__builtin_offsetof(Frame,target);
    const size_t tail=sizeof(Frame)-__builtin_offsetof(Frame,viewport);
    return a.version==b.version && (a.flags&~GeometryFlags)==(b.flags&~GeometryFlags) &&
        !memcmp(&a.target,&b.target,head) && !memcmp(a.viewport,b.viewport,tail);
}
inline bool sameUniforms(const TegraGLDShader::UniformBindings &a,const TegraGLDShader::UniformBindings &b) {
    return a.stage==b.stage && a.vertexCount==b.vertexCount && a.fragmentCount==b.fragmentCount &&
        a.samplerCount==b.samplerCount && a.vertexCount<=TegraGLDVertex::MaxParameters &&
        a.fragmentCount<=TegraGLDFragment::MaxUniforms && a.samplerCount<=TegraGLDFragment::MaxSamplers &&
        !memcmp(a.vertex,b.vertex,a.vertexCount*sizeof(a.vertex[0])) &&
        !memcmp(a.fragment,b.fragment,a.fragmentCount*sizeof(a.fragment[0])) &&
        !memcmp(a.samplerUnits,b.samplerUnits,sizeof(a.samplerUnits));
}
struct Counts { unsigned draws,pairs,code,state,uniforms,eligible; };
// Read-only estimate within one validated catalog input batch. No rendering,
// packet, primitive, fence or resource lifetime is changed by this observer.
Counts inspect(const TegraRender::ProgramFrame *const *,const uint64_t *,const uint32_t *,unsigned);
void record(const Counts &);
}
#endif
