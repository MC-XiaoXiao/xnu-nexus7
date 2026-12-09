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
}
#endif
