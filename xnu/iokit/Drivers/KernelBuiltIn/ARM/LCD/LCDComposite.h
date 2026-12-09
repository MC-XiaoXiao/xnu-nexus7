/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LCD_COMPOSITE_H
#define LCD_COMPOSITE_H
#include "LCDPixels.h"
#include "MobileFramebufferABI.h"
#if LCD_COMPOSITE_SIMD
extern "C" void lcd_composite_bgra(void *,const void *,uint32_t);
#endif
namespace LCD {
// Physical scanout ignores alpha. Over a black background the existing
// premultiplied equation Csrc + Cdst*(1-Asrc) leaves every source RGB byte
// unchanged, independently of alpha. This does not prove source opacity.
inline bool blackBackground(uint32_t argb) {return !(argb&0x00ffffffU);}
inline bool validLayer(const Pixels &p,const MobileFB::Layer &l) {
    return p.address && MobileFB::validRotation(l.rotation) && colorElement(p.format) &&
        p.width<=0x3fffffffU && p.rowBytes>=p.width*colorElement(p.format) &&
        !(p.rowBytes&(colorElement(p.format)-1)) &&
        (uint64_t)p.rowBytes*p.height<=p.bytes &&
        MobileFB::rectangle(l.source,p.width,p.height) &&
        l.source.w<=4096 && l.source.h<=4096 &&
        l.dest.w && l.dest.h && l.dest.w<=4096 && l.dest.h<=4096;
}
inline void background(uint8_t *d,uint32_t count,uint32_t argb) {
    if(!((uintptr_t)d&3U)) {
        uint32_t *words=(uint32_t *)d;
        for(uint32_t i=0;i<count;++i)words[i]=argb;
        return;
    }
    for(uint32_t i=0;i<count;++i,d+=4) {d[0]=argb;d[1]=argb>>8;d[2]=argb>>16;d[3]=argb>>24;}
}
// Exact rational pixel-center stepping in 8.8 coordinates. Divide only at
// axis setup, with integer shifts: no kernel VFP or ARM division helper.
// Bounds in validLayer keep all numerator/position arithmetic within Int32.
struct SampleAxis {
    int32_t position;
    uint32_t remainder,step,stepRemainder,denominator;
    static uint32_t divide(uint32_t value,uint32_t divisor,uint32_t &rest) {
        uint32_t quotient=0;rest=0;
        for(unsigned bit=32;bit;--bit) {
            rest=(rest<<1)|((value>>(bit-1))&1U);
            if(rest>=divisor) {rest-=divisor;quotient|=1U<<(bit-1);}
        }
        return quotient;
    }
    SampleAxis(uint32_t source,uint32_t destination):denominator(destination) {
        step=divide(source<<8,denominator,stepRemainder);
        const bool negative=source<destination;
        const uint32_t distance=negative?destination-source:source-destination;
        uint32_t initial=divide(distance<<7,denominator,remainder);
        // floor(-n/d), retaining a nonnegative rational remainder.
        if(negative) {
            position=-(int32_t)initial;
            if(remainder) {--position;remainder=denominator-remainder;}
        }else position=(int32_t)initial;
    }
    void advance() {
        position+=(int32_t)step;remainder+=stepRemainder;
        if(remainder>=denominator) {remainder-=denominator;++position;}
    }
    void sample(uint32_t span,uint32_t &first,uint32_t &second,uint32_t &fraction) const {
        if(position<=0) {first=second=fraction=0;return;}
        if((uint32_t)position>=((span-1)<<8)) {first=second=span-1;fraction=0;return;}
        first=(uint32_t)position>>8;second=first+1;fraction=(uint32_t)position&255U;
    }
};
// Map a pixel in the rotated crop back into its unrotated source rectangle.
// Original SwapSetLayer's clipping equations give inverse(1-v,u) for1 and
// inverse(v,1-u) for3. Source origins are applied after this local transform.
inline const uint8_t *layerPixel(const Pixels &p,const MobileFB::Layer &l,uint32_t x,uint32_t y) {
    uint32_t sourceX=x,sourceY=y;
    if(l.rotation==MobileFB::Rotation1) {sourceX=l.source.w-1-y;sourceY=x;}
    else if(l.rotation==MobileFB::Rotation3) {sourceX=y;sourceY=l.source.h-1-x;}
    return (const uint8_t *)p.address+(l.source.y+sourceY)*p.rowBytes+(l.source.x+sourceX)*colorElement(p.format);
}
/* CoreGraphics/QuartzCore linear surfaces carry premultiplied alpha. Sample
 * within the selected source rectangle, then blend into BGRA scanout. This
 * also preserves exact one-to-one copies and single-pixel source extents. */
inline void blend(uint8_t *out,uint32_t row,const Pixels &p,const MobileFB::Layer &l) {
    const uint32_t rotatedWidth=l.rotation?l.source.h:l.source.w;
    const uint32_t rotatedHeight=l.rotation?l.source.w:l.source.h;
    // Native CA normally supplies a panel-sized BGRA drawable. Read/write
    // whole pixels here; an opaque texel needs only one load and one store.
    // Other formats, unaligned buffers, transforms and filtering use the
    // general path below with the same premultiplied-alpha rounding.
    if(!l.rotation && p.format==BGRA && l.source.w==l.dest.w && l.source.h==l.dest.h &&
       !(((uintptr_t)out|(uintptr_t)p.address|row|p.rowBytes)&3U)) {
        for(uint32_t y=0;y<l.dest.h;++y) {
            const uint32_t *s=(const uint32_t *)((const uint8_t *)p.address+(l.source.y+y)*p.rowBytes)+l.source.x;
            uint32_t *d=(uint32_t *)(out+(l.dest.y+y)*row)+l.dest.x;
            uint32_t x=0;
#if LCD_COMPOSITE_SIMD
            // These are wired immutable layer snapshots and private scanout
            // composition storage. Keep interrupt exclusion bounded even for
            // wide rows; the scalar tail uses the same exact byte equation.
            for(;l.dest.w-x>=8;) {
                const uint32_t pixels=l.dest.w-x>=512?512:(l.dest.w-x)&~7U;
                lcd_composite_bgra(d+x,s+x,pixels);x+=pixels;
            }
#endif
            for(;x<l.dest.w;++x) {
                const uint32_t pixel=s[x],inverse=255U-(pixel>>24);
                if(!inverse) {d[x]=pixel;continue;}
                const uint32_t previous=d[x];uint32_t result=0;
                for(unsigned c=0;c<4;++c) {
                    const unsigned shift=c*8;
                    const unsigned value=((pixel>>shift)&255U)+((((previous>>shift)&255U)*inverse+127)/255);
                    result|=(value>255?255:value)<<shift;
                }
                d[x]=result;
            }
        }
        return;
    }
    if(rotatedWidth==l.dest.w && rotatedHeight==l.dest.h) {
        // Full-screen UI swaps usually need no filtering. Keep that path
        // linear rather than paying for four samples of the same texel.
        const uint32_t element=colorElement(p.format);
        for(uint32_t y=0;y<l.dest.h;++y) {
            const uint8_t *s=layerPixel(p,l,0,y);
            uint8_t *d=out+(l.dest.y+y)*row+l.dest.x*4;
            for(uint32_t x=0;x<l.dest.w;++x,d+=4) {
                const uint8_t *pixel=l.rotation?layerPixel(p,l,x,y):s+x*element;
                const unsigned inverse=255-colorLane(pixel,p.format,3);
                for(unsigned c=0;c<4;++c) {
                    const unsigned value=colorLane(pixel,p.format,c)+(d[c]*inverse+127)/255;
                    d[c]=value>255?255:value;
                }
            }
        }
        return;
    }
    SampleAxis vertical(rotatedHeight,l.dest.h);
    for(uint32_t y=0;y<l.dest.h;++y,vertical.advance()) {
        uint32_t y0,y1,fy;vertical.sample(rotatedHeight,y0,y1,fy);
        uint8_t *d=out+(l.dest.y+y)*row+l.dest.x*4;
        SampleAxis horizontal(rotatedWidth,l.dest.w);
        for(uint32_t x=0;x<l.dest.w;++x,d+=4,horizontal.advance()) {
            uint32_t x0,x1,fx;horizontal.sample(rotatedWidth,x0,x1,fx);
            const uint8_t *samples[4]={layerPixel(p,l,x0,y0),layerPixel(p,l,x1,y0),
                layerPixel(p,l,x0,y1),layerPixel(p,l,x1,y1)};
            unsigned sample[4];
            const unsigned weights[4]={(256-fx)*(256-fy),fx*(256-fy),(256-fx)*fy,fx*fy};
            for(unsigned c=0;c<4;++c) {
                sample[c]=(colorLane(samples[0],p.format,c)*weights[0]+colorLane(samples[1],p.format,c)*weights[1]+
                    colorLane(samples[2],p.format,c)*weights[2]+colorLane(samples[3],p.format,c)*weights[3]+32768)>>16;
            }
            unsigned inverse=255-sample[3];
            for(unsigned c=0;c<4;++c) {
                unsigned value=sample[c]+(d[c]*inverse+127)/255;
                d[c]=value>255?255:value;
            }
        }
    }
}
}
#endif
