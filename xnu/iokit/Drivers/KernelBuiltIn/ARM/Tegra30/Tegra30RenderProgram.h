/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_RENDER_PROGRAM_H
#define TEGRA30_RENDER_PROGRAM_H
#include "Tegra30RenderABI.h"
#include "Tegra30GPUProgram.h"
namespace TegraRender {
// Fixed private backend submission ABI (selector0x105). The Queue caller
// owns immutable kernel storage throughout submitProgram; ProgramInput copies
// inline/OOL user input first. Never put this large object on a kernel stack.
// Programs contain bounded encoded stages, not host1x commands or addresses.
// Zero flags retain the original four-vertex strip. Geometry flags select
// bounded triangle windows; dither enables only the owned render target.
// Facing flags select front winding and front/back culling in the existing
// flags word. They introduce no new pointers, command words or appended data.
// Unknown/invalid combinations are rejected. Extended raster flags require
// the complete appended tail; ordinary draws retain the legacy packet size.
enum ProgramFlags { ProgramDither=1U,ProgramTriangleList=2U,ProgramTriangleFan=4U,
                    ProgramThreeVertices=8U,ProgramViewport=16U,ProgramSamplerWrap=32U,
                    ProgramSeparateFilters=64U,ProgramCullFront=128U,ProgramCullBack=256U,
                    ProgramFrontClockwise=512U,ProgramDepthRange=1024U,
                    ProgramDepthStencil=2048U,ProgramPolygonOffset=4096U,
                    ProgramPackedList=8192U,ProgramMipmaps=16384U,ProgramVertexCountMask=63U<<16,
                    ProgramFlagMask=32767U|ProgramVertexCountMask };
enum { LegacyProgramFrameBytes=34792,RasterProgramFrameBytes=34824,
       DepthRangeProgramFrameBytes=34832,DepthStencilProgramFrameBytes=34920,
       ProgramDepthRangeOne=0x100000U };
enum { ProgramRasterExtensionFlags=ProgramViewport|ProgramSamplerWrap|ProgramSeparateFilters|ProgramMipmaps,
       ProgramExtensionFlags=ProgramRasterExtensionFlags|ProgramDepthRange|ProgramDepthStencil|ProgramPolygonOffset };
// Semantic F32 factor/units, not preencoded register words. Both signs and
// all finite magnitudes are accepted; the kernel saturates the units encoding.
inline bool validProgramPolygonOffset(const uint32_t offset[2]) {
    return (offset[0]&0x7f800000U)!=0x7f800000U && (offset[1]&0x7f800000U)!=0x7f800000U;
}
inline bool validProgramDepthRange(const uint32_t range[2]) {
    return range[0]<=ProgramDepthRangeOne && range[1]<=ProgramDepthRangeOne;
}
enum SamplerWrap { ClampToEdge=0,Repeat=1,MirroredRepeat=2 };
// Low 16 bits enable mip selection. High 16 bits blend adjacent levels.
inline bool validProgramMipmaps(uint32_t flags,uint32_t textures,uint32_t mips) {
    const uint32_t enabled=mips&0xffffU;
    return ((flags&ProgramMipmaps)!=0)==(enabled!=0) &&
        !(enabled&~textures) && !((mips>>16)&~enabled);
}
inline bool validProgramViewport(const int32_t viewport[4]) {
    return viewport[0]>=-32768 && viewport[0]<=32768 &&
        viewport[1]>=-32768 && viewport[1]<=32768 &&
        viewport[2]>0 && viewport[2]<=4096 && viewport[3]>0 && viewport[3]<=4096;
}
// Legacy zero flags are a four-vertex strip. Original list windows have three
// vertices; packed lists add a bounded count without changing packet size.
// No indices or user pointers cross this owned wire boundary. Failure keeps
// outputs unchanged. The explicit mode values match Grate's GR3D definitions.
inline bool decodeProgramPrimitive(uint32_t flags,uint32_t &mode,uint32_t &count) {
    if((flags&~ProgramFlagMask) || ((flags&ProgramTriangleList) && (flags&ProgramTriangleFan)))return false;
    if(flags&ProgramPackedList) {
        const unsigned n=(flags&ProgramVertexCountMask)>>16;
        if(!(flags&ProgramTriangleList) || (flags&ProgramThreeVertices) || n<6 || n>60 || n%3)return false;
        mode=4;count=n;return true;
    }
    if(flags&ProgramVertexCountMask)return false;
    uint32_t m=(flags&ProgramTriangleList)?4U:(flags&ProgramTriangleFan)?6U:5U;
    uint32_t n=(flags&ProgramThreeVertices)?3U:4U;
    if(m==4 && n!=3)return false;
    mode=m;count=n;return true;
}
inline bool encodeProgramPrimitive(uint32_t mode,uint32_t count,uint32_t &flags) {
    if(mode==4 && count>=6 && count<=60 && !(count%3)) {
        flags=ProgramTriangleList|ProgramPackedList|(count<<16);return true;
    }
    if((mode!=4 && mode!=5 && mode!=6) || (count!=3 && count!=4) || (mode==4 && count!=3))return false;
    flags=(mode==4?ProgramTriangleList:mode==6?ProgramTriangleFan:0U)|(count==3?ProgramThreeVertices:0U);
    return true;
}
// A list packs only active attributes, in ascending slot order, into the
// existing 1 KiB owned vertex payload. Each attribute remains a tightly packed
// sequence of F32 vec4s. Legacy strip/fan packets retain their original offsets.
inline unsigned programListCapacity(uint32_t mask) {
    if(mask&~0xffffU)return 0;
    if(!mask)return 60;
    unsigned slots=0;for(unsigned i=0;i<16;++i)slots+=(mask>>i)&1U;
    // floor(64 / slots / 3) * 3, capped at 60. This hot native ARM path
    // must not introduce a compiler-runtime unsigned division call.
    static const uint8_t capacity[]={60,60,30,21,15,12,9,9,6,6,6,3,3,3,3,3,3};
    return capacity[slots];
}
inline unsigned programAttributeWordOffset(uint32_t flags,uint32_t mask,unsigned slot) {
    if(!(flags&ProgramPackedList))return slot*16;
    unsigned preceding=0;for(unsigned i=0;i<slot;++i)preceding+=(mask>>i)&1U;
    return preceding*((flags&ProgramVertexCountMask)>>16)*4;
}
struct ProgramFrame {
    uint32_t version,flags;
    uint64_t target,textures[16];
    uint32_t textureMask,linearMask,x,y,width,height;
    TegraGLDShader::Program vertex,fragment;
    TegraGLDShader::UniformBindings vertexUniforms,fragmentUniforms;
    uint32_t attributes[16][4][4]; // ProgramPackedList uses the bounded packed layout above.
    // Optional signed pixel viewport. Legacy packets end before this tail;
    // without ProgramViewport the transform covers the whole render target.
    int32_t viewport[4];
    // Two bits per GL texture unit, one word for S and one for T.
    uint32_t samplerWrap[2];
    // linearMask selects minification. Without ProgramSeparateFilters it
    // also selects magnification, preserving the legacy sampler encoding.
    uint32_t magLinearMask,samplerMips;
    // Clamped Q20 endpoints, independently ordered (reversed ranges allowed).
    // Present only with ProgramDepthRange. Default packets omit this tail.
    uint32_t depthRange[2];
    // Kernel-owned single-sample attachments, independent of color IOSurface.
    // These IDs have depth/stencil roles in the same share group. The semantic
    // state is validated again before hardware register construction.
    uint64_t depth,stencil;
    TegraAttachment::State depthStencil;
    uint32_t polygonOffset[2]; // F32 factor, units; absent flag requires zero.
};
typedef char ProgramFrameBytes[sizeof(ProgramFrame)==34928?1:-1];
typedef char ProgramFramePolygonOffset[__builtin_offsetof(ProgramFrame,polygonOffset)==DepthStencilProgramFrameBytes?1:-1];
typedef char ProgramFrameAttachmentOffset[__builtin_offsetof(ProgramFrame,depth)==DepthRangeProgramFrameBytes?1:-1];
typedef char ProgramFrameDepthRangeOffset[__builtin_offsetof(ProgramFrame,depthRange)==RasterProgramFrameBytes?1:-1];
typedef char ProgramFrameViewportOffset[__builtin_offsetof(ProgramFrame,viewport)==LegacyProgramFrameBytes?1:-1];
typedef char ProgramFrameVertexOffset[__builtin_offsetof(ProgramFrame,vertex)==168?1:-1];
// Validates active attributes only. Unused bytes are never copied to DMA.
// Layout is preserved on failure; actual image geometry is checked by Queue.
// Optional owned upload is constructed by the same shader validator. It is
// usable only if the entire frame succeeds; callers must retain the snapshot
// until all bindings and vertex bytes have been consumed.
uint32_t validateProgramFrame(const ProgramFrame &,TegraGPUProgram::Layout &,
                              TegraGPUProgram::PreparedUpload *compiled=0);
// Recheck raster state, resource IDs and active vertices after resolving image
// imports. The layout MUST come from validation of this exact frame's shaders
// and uniforms, which must remain unchanged. This is not a shader validator
// or a kernel admission path: untrusted snapshots use validateProgramFrame.
uint32_t validateProgramFrameState(const ProgramFrame &,const TegraGPUProgram::Layout &);
}
#endif
