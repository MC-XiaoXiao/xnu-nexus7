/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_COLOR_LAYOUT_H
#define TEGRA30_COLOR_LAYOUT_H
#include <stdint.h>
namespace TegraColor {
enum { BGRA=0x42475241U,RGBA=0x52474241U,RGB565=0x4c353635U,
       Alpha8=0x41303038U,Luminance8=0x4c303038U,
       RGB555=0x4c353535U, // native little-endian RGB555; high bit is padding
       // Driver-private IOSurface tags for owned offscreen GL renderbuffers.
       // These are not Apple drawable/CV format codes. Native IOSurface
       // serializes explicit format/element/row metadata to our surface root.
       RGBA4444=0x4e343434U,RGBA5551=0x4e353531U };
inline uint32_t element(uint32_t format) {
    return format==RGB565 || format==RGBA4444 || format==RGBA5551?2U:
        (format==BGRA || format==RGBA)?4U:0U;
}
// Read one normalized RGBA byte from validated linear storage. Packed words
// are little-endian: RGB565 R15:11/G10:5/B4:0; RGBA4444 R15:12/G11:8/B7:4/A3:0;
// RGBA5551 R15:11/G10:6/B5:1/A0. Constant divisors require no kernel FP.
inline uint32_t component(const uint8_t *pixel,uint32_t format,unsigned lane) {
    if(lane>3)return 0;
    if(format==Alpha8)return lane==3?pixel[0]:0U;
    if(format==Luminance8)return lane==3?255U:pixel[0];
    if(format==RGBA || format==BGRA)
        return pixel[format==BGRA && lane!=1 && lane!=3?2-lane:lane];
    const uint32_t packed=(uint32_t)pixel[0]|((uint32_t)pixel[1]<<8);
    if(format==RGB555) {
        if(lane==3)return 255;
        return (((packed>>(10-5*lane))&31U)*255U+15U)/31U;
    }
    if(format==RGBA4444)return ((packed>>(4*(3-lane)))&15U)*17U;
    if(format==RGBA5551) {
        if(lane==3)return (packed&1U)?255U:0U;
        return (((packed>>(11-5*lane))&31U)*255U+15U)/31U;
    }
    if(format==RGB565) {
        if(lane==3)return 255;
        if(lane==1)return (((packed>>5)&63U)*255U+31U)/63U;
        return (((packed>>(lane==0?11:0))&31U)*255U+15U)/31U;
    }
    return 0;
}
}
#endif
