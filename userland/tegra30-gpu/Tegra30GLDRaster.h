/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_RASTER_H
#define TEGRA30_GLD_RASTER_H
#include <stddef.h>
#include <stdint.h>
#include "Tegra30AttachmentABI.h"
namespace TegraGLDRaster {
// Current 10B329 ARMv7 GLEngine common state begins at engine+0x810.
// This is a borrowed CPU record, never a kernel submission structure.
enum { CommonBytes=0x3d10 };
enum Status { Ready,Empty,InvalidState,UnsupportedState };
enum Blend { Copy,PremultipliedSourceOver,StraightSourceOver,StraightSourceOverSeparateAlpha,
             Additive,SourceAlphaAdditive,SourceAlphaAdditiveSeparateAlpha,Screen,
             DestinationOver,SourceIn,SourceOut,DestinationIn,DestinationOut,
             SourceAtop,DestinationAtop,ExclusiveOr,Clear,KeepDestination,
             Multiply,MultiplySourceAlpha,MultiplyDestinationAlpha,MultiplyOverAlpha,
             MultiplyWithDestinationAlpha,MultiplyWithOverAlpha,
             Minimum,MinimumMaximumAlpha,MinimumSourceAlpha,MinimumDestinationAlpha,MinimumOverAlpha,
             Maximum,MaximumMinimumAlpha,MaximumSourceAlpha,MaximumDestinationAlpha,MaximumOverAlpha,
             Subtract,SubtractOppositeAlpha,SubtractAddAlpha,SubtractSourceAlpha,SubtractDestinationAlpha,SubtractOverAlpha,
             ReverseSubtract,ReverseSubtractOppositeAlpha,ReverseSubtractAddAlpha,ReverseSubtractSourceAlpha,
             ReverseSubtractDestinationAlpha,ReverseSubtractOverAlpha,Generic };
struct BlendState { uint32_t rgbFactors,alphaFactors,equations,color[4]; };
inline bool blendEquation(uint32_t equation) {
    return equation==0x8006 || equation==0x8007 || equation==0x8008 || equation==0x800a || equation==0x800b;
}
inline bool blendFactor(uint32_t factor) {
    return factor<=1 || (factor>=0x300 && factor<=0x308) || (factor>=0x8001 && factor<=0x8004);
}
inline bool blendFactors(uint32_t factors,uint32_t equation) {
    return equation==0x8007 || equation==0x8008 ||
        (blendFactor(factors&0xffffU) && blendFactor(factors>>16) && (factors>>16)!=0x308);
}
// Low four bits select C; high four select1-C. FP20 constant uniforms
// cannot use the ISA's FX10-only minus-one modifier.
inline uint32_t constantComponents(uint32_t factors,uint32_t equation,bool alpha) {
    if(equation==0x8007 || equation==0x8008)return 0;
    uint32_t mask=0;
    for(unsigned shift=0;shift<=16;shift+=16) {
        const uint32_t factor=(factors>>shift)&0xffffU;
        if(factor==0x8001 || factor==0x8002)mask|=(alpha?8U:7U)<<(factor==0x8002?4:0);
        else if(factor==0x8003 || factor==0x8004)mask|=8U<<(factor==0x8004?4:0);
    }
    return mask;
}
enum Facing { CullFront=1U,CullBack=2U,FrontClockwise=4U };
enum { DepthRangeOne=0x100000U };
struct State { uint32_t clip[4];Blend blend;uint32_t dither;int32_t viewport[4];uint32_t colorMask,facing;BlendState generic;uint32_t depthRange[2];TegraAttachment::State depthStencil;uint32_t polygonOffset[2]; };
typedef char StateBytes[sizeof(State)==164?1:-1];
enum AttachmentMask { HasDepth=1,HasStencil=2 };
// Decode color0 of a single-sample RGBA8 target. The current GR3D program
// path accepts bounded signed pixel viewports, face culling and a clamped
// Q20 depth range, polygon offset and single-sample D16/S8 tests. The caller supplies validated
// attachment presence. Test state has no effect when its buffer is absent.
// Source-over is recognized, not
// implemented by this decoder: callers must select a real blending backend.
// Scissor uses signed GL coordinates and intersects target bounds without
// overflow. Empty is a valid no-fragment draw. Failure preserves output;
// output must not overlap the native input record.
Status decode(const void *common,size_t bytes,uint32_t width,uint32_t height,State &,uint32_t attachments=0);
struct AttachmentClear {uint32_t depthValue,depthMask,stencilValue,stencilMask;};
// Actual ARMv7 slot25 record: F32 RGBA[4], F32 depth at10, UInt32 stencil
// at14, ignored tail word18. Only mask-selected values are initialized by
// GLEngine. Keep an owned, normalized snapshot across unlocked completion I/O.
enum { NativeClearBytes=28,NativeClearColor0=1,NativeClearDepth=0x100,NativeClearStencil=0x200 };
struct ExplicitClear {uint32_t color[4],depthValue,stencilValue;};
bool decodeClearValues(const void *values,size_t bytes,uint32_t buffers,ExplicitClear &);
bool decodeAttachmentClear(const void *common,size_t bytes,AttachmentClear &,uint32_t attachments=3,
                           const ExplicitClear *explicitValues=0);
// Blits obey scissor, independently of color/depth write masks, blending,
// viewport and clear color. Return only the current bounded scissor rectangle.
Status decodeScissor(const void *common,size_t bytes,uint32_t width,uint32_t height,uint32_t output[4]);
struct ClearState { uint32_t clip[4],color[4],dither,colorMask; };
typedef char ClearStateBytes[sizeof(ClearState)==40?1:-1];
// Color-only, single-sample RGBA8 clear. Viewport, blend, depth range and
// culling do not control a clear. Partial masks preserve disabled target lanes.
// Color is clamped to [0,1]; scissor is intersected in signed GL coordinates.
Status decodeClear(const void *common,size_t bytes,uint32_t width,uint32_t height,ClearState &,
                   const ExplicitClear *explicitValues=0);
}
#endif
