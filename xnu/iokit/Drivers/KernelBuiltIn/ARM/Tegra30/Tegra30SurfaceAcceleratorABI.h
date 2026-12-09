/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_ACCELERATOR_ABI_H
#define TEGRA30_SURFACE_ACCELERATOR_ABI_H
#include <stdint.h>
#include "../LCD/NativeGraphicsIdentity.h"
namespace TegraSurfaceAccelerator {
// Actual iPad2,5 10B329 ARMv7 IOSurface.framework transport. Create matches
// AppleM2ScalerCSCDriver and opens type0. These are IOSurface IDs and user
// callback tokens, never task pointers to pixels or GPU command addresses.
enum { TransferSelector=0,AbortTransfersSelector=2,BlitSelector=4,GetIDSelector=6,
       ConditionalTransferSelector=7,ConditionalBlitSelector=8,ConditionSignalSelector=11,
       TransferBytes=0x38,BlitBytes=0x68,
       SignalSwap=1,ReflectHorizontal=2,ReflectVertical=4,
       SymmetricTransformMask=0x7e,UseNearestFilter=0x80 };
struct Orientation {uint32_t quarterTurns;bool reflectX,reflectY;};
inline bool orientation(uint32_t flags,Orientation &output) {
    if(flags&~(SignalSwap|SymmetricTransformMask|UseNearestFilter))return false;
    const uint32_t transform=(flags&SymmetricTransformMask)>>1;
    const uint32_t rotation=transform&~3U;
    // Actual native option preparation permits the two reflection bits and
    // at most one rotation bit. Preserve the old4/7 aliases and their5/6
    // behavior from the original kernel's control expansion at804329bc.
    if(rotation && (rotation&(rotation-1)))return false;
    Orientation o={0,false,false};
    if(transform==3)o.quarterTurns=2;
    else if(transform==4)o.quarterTurns=1;
    else if(transform==7)o.quarterTurns=3;
    else {
        const uint32_t reflections=transform&3U;
        o.reflectX=(reflections&1)!=0;o.reflectY=(reflections&2)!=0;
        if(rotation==8) {
            o.quarterTurns=reflections?3U:1U;
            if(reflections==3)o.reflectX=o.reflectY=false;
        }else if(rotation==16)o.quarterTurns=2;
        else if(rotation==32) {
            o.quarterTurns=reflections?1U:3U;
            if(reflections==3)o.reflectX=o.reflectY=false;
        }
    }
    output=o;return true;
}
// Native reflection controls act on destination axes. Select source corners
// by undoing those controls and then the requested quarter turn. Coordinate
// origins remain those of the untransformed IOSurface copy path.
inline void sourceCorner(const Orientation &o,bool right,bool top,bool &sourceRight,bool &sourceTop) {
    const bool x=right!=o.reflectX,y=top!=o.reflectY;
    if(o.quarterTurns==1) {sourceRight=y;sourceTop=!x;}
    else if(o.quarterTurns==2) {sourceRight=!x;sourceTop=!y;}
    else if(o.quarterTurns==3) {sourceRight=!y;sourceTop=x;}
    else {sourceRight=x;sourceTop=y;}
}
struct Transfer {
    uint64_t callback,refcon,callbackArgument;
    uint32_t source,target,framebuffer,swap,layer,flags,forceMaxSpeed,padding;
};
typedef char TransferSize[sizeof(Transfer)==TransferBytes?1:-1];
typedef char TransferSourceOffset[__builtin_offsetof(Transfer,source)==0x18?1:-1];
typedef char TransferFlagsOffset[__builtin_offsetof(Transfer,flags)==0x2c?1:-1];
struct Rect {uint32_t x,y,width,height;};
struct Blit {
    uint64_t callback,refcon,callbackArgument;
    uint32_t source,target,framebuffer,swap,layer,flags;
    Rect sourceRect,targetRect;
    uint32_t forceMaxSpeed,sourceFraction[2],targetFraction[2],padding;
};
typedef char BlitSize[sizeof(Blit)==BlitBytes?1:-1];
typedef char BlitSourceRectOffset[__builtin_offsetof(Blit,sourceRect)==0x30?1:-1];
typedef char BlitTargetRectOffset[__builtin_offsetof(Blit,targetRect)==0x40?1:-1];
typedef char BlitSpeedOffset[__builtin_offsetof(Blit,forceMaxSpeed)==0x50?1:-1];
typedef char BlitSourceFractionOffset[__builtin_offsetof(Blit,sourceFraction)==0x54?1:-1];
typedef char BlitTargetFractionOffset[__builtin_offsetof(Blit,targetFraction)==0x5c?1:-1];
inline Transfer transferRequest(const Blit &b) {
    Transfer t={b.callback,b.refcon,b.callbackArgument,b.source,b.target,b.framebuffer,
        b.swap,b.layer,b.flags,b.forceMaxSpeed,0};return t;
}
// Whole-image copies optionally release a native display layer after actual
// GPU retirement. All native reflection/quarter-turn combinations are decoded
// through the same original control expansion. Custom filter requests still
// need a distinct backend. The uninitialized final padding has no semantics.
inline bool supported(const Transfer &t) {
    Orientation o;
    return !(t.callback>>32) && !(t.refcon>>32) && !(t.callbackArgument>>32) &&
        (t.callback || (!t.refcon && !t.callbackArgument)) && t.source && t.target &&
        t.source!=t.target && orientation(t.flags,o) && t.forceMaxSpeed<=1 &&
        ((t.flags&SignalSwap)?
            ((t.framebuffer&~NativeGraphicsIdentity::InstanceMask)==NativeGraphicsIdentity::Display &&
             (t.framebuffer&NativeGraphicsIdentity::InstanceMask) && t.swap && t.layer<=2):
            (!t.framebuffer && !t.swap && !t.layer));
}
}
#endif
