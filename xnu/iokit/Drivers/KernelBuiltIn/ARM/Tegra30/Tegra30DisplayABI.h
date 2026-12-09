/* SPDX-License-Identifier: BSD-2-Clause
 * ARM32 wire layouts verified against iPad3,4 10B329's dyld shared cache.
 * This is the bounded CPU/linear-surface subset, not a GPU ABI.
 */
#ifndef TEGRA30_DISPLAY_ABI_H
#define TEGRA30_DISPLAY_ABI_H
#include <stdint.h>
#include "Tegra30ColorLayout.h"
namespace TegraDisplay {
enum { Width=800, Height=1280, BGRA=TegraColor::BGRA, RGBA=TegraColor::RGBA, RGB565=TegraColor::RGB565,
       RGBA4444=TegraColor::RGBA4444,RGBA5551=TegraColor::RGBA5551,
       Alpha8=TegraColor::Alpha8,Luminance8=TegraColor::Luminance8,
       RGB555=TegraColor::RGB555,
       MaxSurfaces=256, MaxBytes=16*1024*1024, HeapBytes=128*1024*1024,
       SurfaceInfoBytes=0x548, SwapBytes=0xd8 };
struct Geometry {
    uint32_t addressLow, addressHigh, width, height, format, elementBytes, row, bytes;
};
typedef char GeometrySize[sizeof(Geometry)==32 ? 1 : -1];
inline uint32_t colorElement(uint32_t format) {
    return TegraColor::element(format);
}
inline uint32_t clientElement(uint32_t format) {
    return format==Alpha8 || format==Luminance8?1U:format==RGB555?2U:colorElement(format);
}
inline uint32_t gpuBackingFormat(uint32_t format) {
    return format==Alpha8 || format==Luminance8 || format==RGB555?RGBA:format;
}
// Public client images may have an exact byte length and only logical pixels
// in the final row. GPU/private allocations keep their stronger page contract.
inline bool surfaceLayout(const Geometry &g) {
    return !g.addressLow && !g.addressHigh && g.width && g.height &&
        g.width<=2048 && g.height<=2048 && clientElement(g.format) &&
        g.elementBytes==clientElement(g.format) && g.row>=g.width*g.elementBytes &&
        !(g.row&(g.elementBytes-1)) && g.row<=16384 &&
        g.bytes && g.bytes<=MaxBytes &&
        (uint64_t)(g.height-1)*g.row+g.width*g.elementBytes<=g.bytes;
}
inline bool geometry(const Geometry &g) {
    return surfaceLayout(g) && colorElement(g.format) && !(g.bytes&4095) && (uint64_t)g.row*g.height<=g.bytes;
}
inline bool framebuffer(uint32_t base,uint32_t row,uint32_t w,uint32_t h,uint32_t depth,
                        uint32_t ramBase,uint32_t ramBytes) {
    uint64_t end=(uint64_t)base+(uint64_t)row*h;
    return ramBase==0x80000000U && ramBytes && ramBytes<=0x40000000U &&
        base>=0x80000000U && !(base&4095) && w==Width && h==Height && depth==16 &&
        row>=w*2 && !(row&3) && row<=16384 && end<=0xc0000000ULL &&
        ((uint64_t)base>=(uint64_t)ramBase+ramBytes || end<=ramBase);
}
// U-Boot Grouper uses reversed X/Y scanning to compensate panel mounting.
inline bool window(uint32_t options,uint32_t hOffset,uint32_t vOffset,uint32_t dda) {
    const uint32_t enable=1U<<30, expand=1U<<6, reverse=5;
    if(!(options&enable) || (options&~(enable|expand|reverse)))return false;
    const uint32_t ubootDDA=(Height*0x1000U/(Height-1))<<16|Width*0x1000U/(Width-1);
    if(dda!=0x10001000U && dda!=ubootDDA)return false;
    if((options&reverse)==reverse)return hOffset==Width*2-1 && vOffset==Height-1;
    return !(options&reverse) && !hOffset && !vOffset;
}
/* SwapSetLayer (34fbbc68): offsets relative to object+0x10, not iOS7's
 * timestamp-prefixed 0x138 structure. Three layer IDs, source/dest rectangles,
 * two damage masks, per-layer transforms and background color. */
inline bool swap(const uint32_t *p,uint32_t transaction) {
    if (!p || !transaction || p[0]!=transaction || !p[1]) return false;
    uint32_t expected[SwapBytes/4]={0};
    expected[0]=transaction; expected[1]=p[1];
    expected[6]=expected[18]=expected[36]=Width;
    expected[7]=expected[19]=expected[37]=Height;
    expected[28]=1; // SwapSetLayer writes the first layer's enabled word.
    // SwapBegin clears masks. First frame may explicitly clear layers1/2.
    // SwapSetBackgroundColor sets bit31 in both masks and stores ARGB at
    // object+0xd0 (word48 relative to the submitted object+0x10).
    uint32_t layers=p[46]&0x7fffffffU;
    if (p[46]!=p[47] || (layers!=1 && layers!=7)) return false;
    expected[46]=p[46]; expected[47]=p[47];
    expected[48]=p[48]; // background is covered by the accepted full-screen layer
    for (unsigned i=0;i<SwapBytes/4;++i) if (p[i]!=expected[i]) return false;
    return true;
}
// Discard pending status after the final store. Two fresh edges bracket a
// complete subsequent scan of the stable image; the copy itself can still tear.
// R supplies sample(), write(word,value), and pause() to the same production path.
template <class R> bool waitNextFrame(R &r) {
    r.write(0x037,1U<<2);
    unsigned edges=0;
    for(unsigned i=0;i<100;++i) { if(r.sample() && ++edges==2)return true; r.pause(); }
    return false;
}
inline uint16_t rgb565(const uint8_t *p,uint32_t format) {
    if(format==RGB565)return (uint16_t)((uint32_t)p[0]|((uint32_t)p[1]<<8));
    unsigned r=TegraColor::component(p,format,0),g=TegraColor::component(p,format,1),
        b=TegraColor::component(p,format,2);
    return (uint16_t)(((r&0xf8)<<8)|((g&0xfc)<<3)|(b>>3));
}
inline void convert(volatile uint8_t *out,uint32_t stride,const uint8_t *in,
                    const Geometry &g) {
    for (unsigned y=0;y<g.height;++y) {
        volatile uint16_t *dst=(volatile uint16_t *)(out+y*stride);
        const uint8_t *src=in+y*g.row;
        for (unsigned x=0;x<g.width;++x) dst[x]=rgb565(src+g.elementBytes*x,g.format);
    }
}
}
#endif
