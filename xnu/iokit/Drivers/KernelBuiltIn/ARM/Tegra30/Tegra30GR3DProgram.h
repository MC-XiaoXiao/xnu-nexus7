/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GR3D_PROGRAM_H
#define TEGRA30_GR3D_PROGRAM_H
#include "Tegra30GR3D.h"
#include "Tegra30GPUProgram.h"
#include "Tegra30AttachmentABI.h"
namespace TegraGR3D {
enum ProgramResult { ProgramReady=0,InvalidShader=1,InvalidBindings=2,ProgramNoSpace=3,InvalidProgramStorage=4 };
enum { ProgramVertexBytes=16*4*4*4,MaxProgramWords=TegraGPUProgram::MaxUploadWords+MaxWords };
// Kernel-private immutable snapshot views. Legacy vertices have 16 slots of
// four F32 vec4s. Packed lists densely store active attributes within the same
// 1 KiB, with their bounded vertex count encoded in the validated flags.
// Textures are indexed by GL unit; native packed vertices are NOT this layout.
// Only active hardware samplers/attributes are bound. Framebuffer feedback is
// rejected; all ranges must subsequently acquire provider-owned DMA leases.
struct ProgramQuad {
    Image target,textures[16];Buffer vertices;Clip clip;
    uint32_t textureMask,linearMask,flags;
    const TegraGLDShader::Program *vertex,*fragment;
    const TegraGLDShader::UniformBindings *vertexUniforms,*fragmentUniforms;
    int32_t viewport[4];
    uint32_t samplerWrap[2];
    uint32_t magLinearMask;
    uint32_t depthRange[2];
    Image depth,stencil;
    TegraAttachment::State depthStencil;
    uint32_t polygonOffset[2];
    uint32_t samplerMips;
};
struct ProgramCommandInfo {TegraGPUProgram::Layout program;uint32_t textureMask,wordCount;};
typedef char ProgramCommandInfoBytes[sizeof(ProgramCommandInfo)==32?1:-1];
#ifdef __arm__
typedef char ProgramQuadARMBytes[sizeof(ProgramQuad)==628?1:-1];
typedef char ProgramQuadARMVertexOffset[__builtin_offsetof(ProgramQuad,vertex)==444?1:-1];
#endif
ProgramResult measureProgramQuad(const ProgramQuad &,uint32_t ownedSyncpoint,ProgramCommandInfo &,
                                const TegraGPUProgram::PreparedUpload *prepared=0);
// Retain the checked command shape for one immutable draw. This is CPU-only
// scratch for the current build; the quad and compiled upload must stay valid
// and unchanged until emission.
class ProgramQuadEncoding {
    const ProgramQuad *quad;
    const TegraGPUProgram::PreparedUpload *upload;
    ProgramCommandInfo info;
    uint32_t prefix,syncpoint;
public:
    ProgramQuadEncoding():quad(0),upload(0),prefix(0),syncpoint(0){}
    ProgramResult prepare(const ProgramQuad &,uint32_t ownedSyncpoint,const TegraGPUProgram::PreparedUpload *);
    uint32_t wordCount() const {return quad?info.wordCount:0;}
    ProgramResult emit(uint32_t *scratch,size_t capacityWords,ProgramCommandInfo &) const;
};
// No arbitrary commands enter. Both outputs are preserved on failure. Scratch
// must be caller-owned and separate from all immutable inputs and info. Class,
// Tegra30 reset, viewport/scissor, owned RT1/texture/attribute bindings, validated
// program upload, validated primitive draw and one OP_DONE are emitted internally.
ProgramResult buildProgramQuad(const ProgramQuad &,uint32_t *scratch,size_t capacityWords,
                               uint32_t ownedSyncpoint,ProgramCommandInfo &,
                               const TegraGPUProgram::PreparedUpload *prepared=0);
}
#endif
