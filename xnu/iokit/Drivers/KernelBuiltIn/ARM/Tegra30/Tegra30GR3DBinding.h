/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GR3D_BINDING_H
#define TEGRA30_GR3D_BINDING_H
#include "Tegra30GR3D.h"
#include "Tegra30TextureLayout.h"
namespace TegraGR3D { namespace Binding {
// Shared fixed/programmable backend rules. These check kernel-owned GPU
// ranges and geometry, not pin/lease authority or task-visible addresses.
inline bool range(const Buffer &b,uint32_t used) {
    return b.dma && !(b.dma&63) && used && used<=b.bytes && b.bytes<=0xffffffffU-b.dma;
}
inline bool overlaps(const Buffer &a,const Buffer &b) {
    return a.dma<b.dma+b.bytes && b.dma<a.dma+a.bytes;
}
inline bool image(const Image &i,bool texture) {
    const uint32_t element=colorElement(i.format);
    if(!i.width || !i.height || i.width>4096 || i.height>4096 ||
       !element || i.pitch<i.width*element ||
       i.pitch>0x1ffffU || (i.pitch&15))return false;
    if(texture && i.pitch!=TegraTexture::colorRow(i.width,element))return false;
    return range(i.buffer,i.pitch*i.height);
}
inline bool logarithmicTexture(const Image &i) {
    // The logarithmic encoding implies a tightly packed small POT row.
    // Owned linear textures retain64-byte rows, so use explicit dimensions
    // whenever that inferred pitch would differ from the actual backing.
    return !(i.width&(i.width-1)) && !(i.height&(i.height-1)) &&
        i.width*colorElement(i.format)>=64;
}
inline bool textureDimensions(const Image &i) {
    return logarithmicTexture(i) || (i.width<4096 && i.height<4096);
}
inline uint32_t descriptor(const Image &i) {
    uint32_t w=i.width,h=i.height,wl=0,hl=0;
    if(logarithmicTexture(i)) {
        while(w>>=1)++wl;while(h>>=1)++hl;
        // Single-level linear layout, with mipmapping disabled.
        return (wl<<28)|(hl<<24)|0x80;
    }
    return (i.width<<20)|(i.height<<8)|0xc0;
}
inline uint32_t extendedDescriptor(const Image &i) {
    if(logarithmicTexture(i))return 0;
    // Grouper JZO54K glar20texture (ARM4d548..4d588) builds this
    // third descriptor for linear NPOT images. NvArdSetTexExt (Thumb300e)
    // emits it at750+slot after720/721.23d34 computes ceil(log2(size)).
    uint32_t w=i.width-1,h=i.height-1,wl=0,hl=0;
    while(w){++wl;w>>=1;}while(h){++hl;h>>=1;}
    return 0x01000001U|(wl<<20)|(hl<<16);
}
template <class Writer> inline void invalidateTextures(Writer &w) {
    w.emit(0x4b000001U);w.emit(0x4e410001U);w.emit(0x4b000002U);
    w.emit(0x4e410003U);w.emit(0x4b000003U);
}
// Emit after the final b00 maintenance command. Tegra30 reset documents
// this ordering for 75x; shader uploads must not leave a later b00 after it.
// NvArdSetTexExt Thumb3000..302e emits 720/721 as a pair, followed by 750.
// slot is the shader sampler slot, independently of its GL texture unit.
template <class Writer> inline void emitTexture(Writer &w,unsigned slot,
                                               const Image &i,uint32_t parameters) {
    w.reg(0x710+slot,i.buffer.dma);
    w.emit(0x10000002U|((0x720+2*slot)<<16));
    w.emit((i.format<<8)|parameters);w.emit(descriptor(i));
    w.reg(0x750+slot,extendedDescriptor(i));
}
inline bool clip(const Image &target,const Clip &c) {
    return c.width && c.height && c.x<=target.width && c.y<=target.height &&
        c.width<=target.width-c.x && c.height<=target.height-c.y;
}
// Exact small-integer viewport conversion without kernel FP instructions.
inline uint32_t floatBits(uint32_t v) {
    if(!v)return 0;
    unsigned exponent=0;for(uint32_t n=v;n>>=1;)++exponent;
    return ((127U+exponent)<<23)|((v<<(23-exponent))&0x7fffffU);
}
inline uint32_t signedFloatBits(int32_t v) {
    return v<0?(floatBits((uint32_t)(-(int64_t)v))|0x80000000U):floatBits((uint32_t)v);
}
} }
#endif
