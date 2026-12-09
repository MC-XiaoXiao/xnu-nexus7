/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LCD_MOBILE_FRAMEBUFFER_ABI_H
#define LCD_MOBILE_FRAMEBUFFER_ABI_H
#include <stdint.h>
namespace MobileFB {
enum { SwapBytes=0xd8,LayerMask=7U,BackgroundChanged=0x80000000U };
// Original swap_wait_gated: mode0 waits for release from the current display,
// mode1 for presentation, mode2 for all queued swaps. Modes3/4 query completed
// display power on/off, independently of the frame ID. Bit31 queries immediately.
enum SwapWait { WaitReleased=0,WaitPresented=1,WaitIdle=2,
    WaitPoweredOn=3,WaitPoweredOff=4,WaitNonBlocking=0x80000000U };
struct DisplayArea {uint32_t first,second;}; // native two Float32 bit patterns
typedef char DisplayAreaBytes[sizeof(DisplayArea)==8?1:-1];
// Positive bounded integer ratio -> IEEE Float32, round-to-nearest/even.
// Display metadata must not require kernel VFP or an ARM division runtime.
// Failure preserves the output word.
inline bool ratioFloatBits(uint32_t numerator,uint32_t denominator,uint32_t &bits) {
    if(!numerator || numerator>4096 || !denominator || denominator>4096)return false;
    int exponent=0;
    while(numerator>=denominator*2) {denominator<<=1;++exponent;}
    while(numerator<denominator) {numerator<<=1;--exponent;}
    uint32_t significand=1,remainder=numerator-denominator;
    for(unsigned bit=0;bit<23;++bit) {
        remainder<<=1;significand<<=1;
        if(remainder>=denominator) {remainder-=denominator;significand|=1;}
    }
    const uint32_t twice=remainder<<1;
    if(twice>denominator || (twice==denominator && (significand&1)))++significand;
    if(significand==0x1000000U) {significand>>=1;++exponent;}
    bits=(uint32_t(exponent+127)<<23)|(significand&0x7fffffU);return true;
}
struct Rect {uint32_t x,y,w,h;};
// Native plane rotations emitted by kern_SwapSetLayer. Its symmetric
// transform4 becomes3, and7 becomes1; other values emit unrotated0.
enum PlaneRotation { Unrotated=0,Rotation1=1,Rotation3=3 };
inline bool validRotation(uint32_t rotation) {
    return rotation==Unrotated || rotation==Rotation1 || rotation==Rotation3;
}
struct Layer {uint32_t surface;Rect source,dest;uint32_t rotation;};
// Internal decoded metadata, not an extension of the native0xd8 wire packet.
// An absent surface only removes a plane when its changed bit is set.
struct Frame {Layer layers[3];uint32_t background,changed;};
// A full native plane detach releases the producer's buffers before a power
// request. The copying adapter keeps its last owned scanout during that handoff.
// A background-only swap is still an explicit pixel update, including black.
inline bool paintsFrame(const Frame &merged,uint32_t changed) {
    for(unsigned l=0;l<3;++l)if(merged.layers[l].surface)return true;
    return (changed&BackgroundChanged) &&
        ((changed&LayerMask)!=LayerMask || (merged.background&0xffffffU));
}
inline bool rectangle(const Rect &r,uint32_t w,uint32_t h) {
    return r.w && r.h && r.x<=w && r.y<=h && r.w<=w-r.x && r.h<=h-r.y;
}
/* iOS6 ARM32 SwapSetLayer: bounded, optionally quarter-turned LCD planes. */
inline bool decode(const uint32_t *p,uint32_t transaction,uint32_t w,uint32_t h,Frame &f) {
    if(!p || !transaction || p[0]!=transaction)return false;
    uint32_t expected[SwapBytes/4]={0};expected[0]=transaction;
    uint32_t layers=p[46]&0x7fffffffU;
    // SwapSetLayer flag bit0 omits this plane from the ready mask until
    // SwapSignal. Background is immediate and must be ready when changed.
    if((!layers && !(p[46]&0x80000000U)) || (layers&~7U) ||
       (p[47]&~p[46]) || ((p[46]^p[47])&0x80000000U))return false;
    expected[46]=p[46];expected[47]=p[47];expected[48]=p[48];
    f.changed=p[46];f.background=(p[46]&BackgroundChanged)?p[48]:0xff000000U;
    for(unsigned l=0;l<3;++l) {
        Layer &v=f.layers[l];v.surface=p[1+l];
        const uint32_t *s=p+4+4*l,*d=p+34+4*l;
        v.source.x=s[0];v.source.y=s[1];v.source.w=s[2];v.source.h=s[3];
        v.dest.x=d[0];v.dest.y=d[1];v.dest.w=d[2];v.dest.h=d[3];
        v.rotation=p[50+l];
        if(!v.surface) {
            // SwapBegin clears IDs and masks, but leaves cached per-plane
            // geometry intact. These words are irrelevant both to unchanged
            // planes and explicit removals; never turn them into input pixels.
            for(unsigned i=0;i<4;++i) {
                expected[4+4*l+i]=p[4+4*l+i];
                expected[34+4*l+i]=p[34+4*l+i];
                if(l<2)expected[16+4*l+i]=p[16+4*l+i];
            }
            expected[50+l]=p[50+l];
            if(l<2){expected[28+l]=p[28+l];expected[31+l]=p[31+l];}
            else expected[53]=p[53];
            v.source.x=v.source.y=v.source.w=v.source.h=0;
            v.dest.x=v.dest.y=v.dest.w=v.dest.h=0;
            v.rotation=Unrotated;
            continue;
        }
        // Native SwapSetLayer stores independent source/destination extents.
        // Scaling does not change the packet layout or its transform words.
        if(!(layers&(1U<<l)) || !validRotation(v.rotation) || !rectangle(v.dest,w,h) || !v.source.w || !v.source.h ||
           v.source.w>4096 || v.source.h>4096)return false;
        expected[1+l]=v.surface;
        expected[50+l]=v.rotation;
        for(unsigned i=0;i<4;++i) {expected[4+4*l+i]=p[4+4*l+i];expected[34+4*l+i]=p[34+4*l+i];}
        if(l<2) {
            /* Framework repeats source geometry for its two primary planes. */
            for(unsigned i=0;i<4;++i)expected[16+4*l+i]=p[4+4*l+i];
            expected[28+l]=1;
        } else expected[53]=0xffffffffU;
    }
    for(unsigned i=0;i<SwapBytes/4;++i)if(p[i]!=expected[i])return false;
    return true;
}
inline bool swap(const uint32_t *p,uint32_t t,uint32_t w,uint32_t h) {Frame f;return decode(p,t,w,h,f);}
}
#endif
