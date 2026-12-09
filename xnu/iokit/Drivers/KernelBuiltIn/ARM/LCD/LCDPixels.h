/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LCD_PIXELS_H
#define LCD_PIXELS_H
#include "LCDMode.h"
#include "../Tegra30/Tegra30ColorLayout.h"
#include <string.h>
#if LCD_SNAPSHOT_SIMD && LCD_SNAPSHOT_ARM
#error Select only one LCD snapshot implementation in kernel conf/files
#endif
#if LCD_SNAPSHOT_SIMD || LCD_SNAPSHOT_ARM
extern "C" uint32_t lcd_snapshot_bgra(void *,const void *,uint32_t);
#endif
namespace LCD {
enum { BGRA=TegraColor::BGRA,RGBA=TegraColor::RGBA,RGB565=TegraColor::RGB565 };
inline uint32_t colorElement(uint32_t format) {
    return TegraColor::element(format);
}
// Return a BGRA lane; RGB565 is little-endian, with implied opaque alpha.
inline uint32_t colorLane(const uint8_t *pixel,uint32_t format,unsigned lane) {
    return TegraColor::component(pixel,format,lane==0?2:lane==2?0:lane);
}
/* Kernel mapping of a retained surface; no user-supplied physical address. */
struct Pixels { const void *address; uint32_t width,height,rowBytes,bytes,format; };
inline bool validPixels(const Pixels &p,const Mode &m) {
    return p.address && p.width==m.width && p.height==m.height &&
        colorElement(p.format) && p.rowBytes>=p.width*colorElement(p.format) &&
        !(p.rowBytes&(colorElement(p.format)-1)) && (uint64_t)p.rowBytes*p.height<=p.bytes;
}
inline void copy565(volatile void *out,uint32_t row,const Pixels &p) {
    for(unsigned y=0;y<p.height;++y) {
        volatile uint16_t *d=(volatile uint16_t *)((volatile uint8_t *)out+y*row);
        const uint8_t *s=(const uint8_t *)p.address+y*p.rowBytes;
        for(unsigned x=0;x<p.width;++x,s+=colorElement(p.format))
            d[x]=p.format==RGB565?((uint32_t)s[0]|((uint32_t)s[1]<<8)):
                ((colorLane(s,p.format,2)&0xf8)<<8)|((colorLane(s,p.format,1)&0xfc)<<3)|(colorLane(s,p.format,0)>>3);
    }
}
// Owned, cacheable DC storage. A BGRA drawable can be copied as bytes and
// scanned in hardware without the per-pixel RGB565 conversion.
inline void copyBGRA(void *out,uint32_t row,const Pixels &p) {
    if(p.format==BGRA && row==p.width*4 && p.rowBytes==row) {
        memcpy(out,p.address,row*p.height);return;
    }
    for(unsigned y=0;y<p.height;++y) {
        uint8_t *d=(uint8_t *)out+y*row;
        const uint8_t *s=(const uint8_t *)p.address+y*p.rowBytes;
        if(p.format==BGRA) {memcpy(d,s,p.width*4);continue;}
        for(unsigned x=0;x<p.width;++x,s+=colorElement(p.format),d+=4)
            for(unsigned c=0;c<4;++c)d[c]=(uint8_t)colorLane(s,p.format,c);
    }
}
inline bool opaque(const Pixels &p) {
    if(p.format==RGB565)return true;
    if(p.format==BGRA && !(((uintptr_t)p.address|p.rowBytes)&3U)) {
        uint32_t width=p.width,height=p.height;
        const uint64_t pixels=(uint64_t)width*height;
        if((uint64_t)width*4==p.rowBytes && pixels<=0xffffffffU) {
            width=(uint32_t)pixels;height=1;
        }
        for(unsigned y=0;y<height;++y) {
            const uint32_t *s=(const uint32_t *)((const uint8_t *)p.address+y*p.rowBytes);
            unsigned left=width;
            // Reduce a cache line at a time. Alpha is still checked in every
            // pixel, including padded rows and the final scalar tail.
            for(;left>=8;left-=8,s+=8) {
                if(left>=72)__builtin_prefetch(s+64,0,3);
                const uint32_t alpha=(s[0]&s[1])&(s[2]&s[3])&(s[4]&s[5])&(s[6]&s[7]);
                if((alpha>>24)!=255)return false;
            }
            for(;left;--left,++s)if((*s>>24)!=255)return false;
        }
    } else for(unsigned y=0;y<p.height;++y) {
        const uint8_t *s=(const uint8_t *)p.address+y*p.rowBytes;
        for(unsigned x=0;x<p.width;++x,s+=colorElement(p.format))if(colorLane(s,p.format,3)!=255)return false;
    }
    return true;
}
// Snapshot and opacity eligibility share the same source traversal. The
// scalar packed/unaligned path preserves byte layout, row padding and alpha.
// Keep this streaming loop out of the larger producer/retention function so
// ARM has registers for sequential source/destination pointers and pixels.
inline __attribute__((noinline)) bool snapshot(void *out,uint32_t row,const Pixels &p) {
    if(p.format==BGRA && !(((uintptr_t)out|(uintptr_t)p.address|row|p.rowBytes)&3U)) {
        uint32_t alpha=0xffffffffU;
        uint32_t width=p.width,height=p.height;
        const uint64_t pixels=(uint64_t)width*height;
        // Packed rows can share bounded copy intervals. Keep padded rows
        // separate; the SIMD variant's interrupt exclusion stays below 8KiB.
        if((uint64_t)width*4==row && p.rowBytes==row && pixels<=0xffffffffU) {
            width=(uint32_t)pixels;height=1;
        }
        for(unsigned y=0;y<height;++y) {
            const uint32_t *s=(const uint32_t *)((const uint8_t *)p.address+y*p.rowBytes);
            uint32_t *d=(uint32_t *)((uint8_t *)out+y*row);unsigned left=width;
#if LCD_SNAPSHOT_SIMD || LCD_SNAPSHOT_ARM
            // Wired descriptors only. Bound each copy independently of image
            // dimensions, including SIMD interrupt exclusion, if selected.
            while(left) {
                const unsigned pixels=left>2048?2048:left;
                alpha&=lcd_snapshot_bgra(d,s,pixels*4);
                left-=pixels;s+=pixels;d+=pixels;
            }
#else
            for(;left>=8;left-=8,s+=8,d+=8) {
                if(left>=72)__builtin_prefetch(s+64,0,3);
                const uint32_t a=s[0],b=s[1],c=s[2],e=s[3],f=s[4],g=s[5],h=s[6],i=s[7];
                d[0]=a;d[1]=b;d[2]=c;d[3]=e;d[4]=f;d[5]=g;d[6]=h;d[7]=i;
                alpha&=(a&b)&(c&e)&(f&g)&(h&i);
            }
            for(;left;--left){const uint32_t value=*s++;*d++=value;alpha&=value;}
#endif
        }
        return (alpha>>24)==255;
    }
    for(unsigned y=0;y<p.height;++y)
        memcpy((uint8_t *)out+y*row,(const uint8_t *)p.address+y*p.rowBytes,p.width*colorElement(p.format));
    return opaque(p);
}
}
#endif
