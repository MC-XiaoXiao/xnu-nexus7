/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_TEXTURE_LAYOUT_H
#define TEGRA30_TEXTURE_LAYOUT_H
#include <stdint.h>
namespace TegraTexture {
// Ordinary linear 2/4-byte color, one level, with mipmapping disabled.
// Grate ce8c4d2's format alignment and allocator use 64-byte rows; sampler
// descriptors retain logical dimensions and have no explicit pitch field.
// Mip chains use a different layout and must not enter this contract.
inline uint32_t colorRow(uint32_t width,uint32_t element) {
    return width && width<=4096 && (element==2 || element==4)?(width*element+63)&~63U:0;
}
inline uint32_t rgbaRow(uint32_t width) {return colorRow(width,4);}
// GR3D logarithmic textures store consecutive levels with 16-byte rows.
// The driver carries this payload in a private RGBA/BGRA IOSurface of width
// w and height 2*h+1. That gives room for the mip tail, including 1D chains,
// while the shader binding can recover the original dimensions.
inline uint32_t mipRow(uint32_t width) {return (4*width+15)&~15U;}
struct MipLayout {uint32_t widthLog2,heightLog2,maxLevel,bytes;};
inline bool mipLayout(uint32_t width,uint32_t height,MipLayout &out) {
    if(!width || width>2048 || (width&(width-1)) ||
       !height || height>512 || (height&(height-1)))return false;
    MipLayout layout={};
    for(uint32_t w=width;w>>=1;)++layout.widthLog2;
    for(uint32_t h=height;h>>=1;)++layout.heightLog2;
    layout.maxLevel=layout.widthLog2>layout.heightLog2?layout.widthLog2:layout.heightLog2;
    if(!layout.maxLevel)return false;
    for(unsigned i=0;i<=layout.maxLevel;++i) {
        const uint32_t w=i>layout.widthLog2?1:width>>i;
        const uint32_t h=i>layout.heightLog2?1:height>>i;
        layout.bytes+=mipRow(w)*h;
    }
    out=layout;return true;
}
inline uint32_t mipSurfaceHeight(uint32_t height) {return 2*height+1;}
}
#endif
