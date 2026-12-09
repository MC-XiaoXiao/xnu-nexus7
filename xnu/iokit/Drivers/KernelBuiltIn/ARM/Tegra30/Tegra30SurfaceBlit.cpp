/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceBlit.h"
namespace TegraSurfaceAccelerator {
namespace {
bool rectangle(const Rect &r,const uint32_t fraction[2],const TegraDisplay::Geometry &g) {
    // Test differences rather than sums supplied by the caller. Fractional
    // endpoints also need backing, including the last partially covered texel.
    return fraction[0]<=3 && fraction[1]<=3 && r.width && r.height &&
        r.x<g.width && r.y<g.height && r.width<=g.width-r.x && r.height<=g.height-r.y &&
        (!fraction[0] || r.width<g.width-r.x) && (!fraction[1] || r.height<g.height-r.y);
}
uint32_t ratioBits(int32_t value,uint32_t denominator) {
    if(!value)return 0;
    const bool negative=value<0;
    uint32_t numerator=negative?(uint32_t)-value:(uint32_t)value;
    int exponent=0;
    // All ratios are in [-1,1], with bounded quarter-pixel numerators. Use
    // integer long division to round IEEE Float32 without kernel VFP or an
    // ARM division runtime. Signed zero is canonicalized above.
    while(numerator<denominator) {numerator<<=1;--exponent;}
    uint32_t significand=1,remainder=numerator-denominator;
    for(unsigned bit=0;bit<23;++bit) {
        remainder<<=1;significand<<=1;
        if(remainder>=denominator) {remainder-=denominator;significand|=1;}
    }
    const uint32_t twice=remainder<<1;
    if(twice>denominator || (twice==denominator && (significand&1)))++significand;
    if(significand==0x1000000U) {significand>>=1;++exponent;}
    return (negative?0x80000000U:0U)|((uint32_t)(exponent+127)<<23)|(significand&0x7fffffU);
}
}
bool buildBlitQuad(const Blit &request,const TegraDisplay::Geometry &target,
    const TegraDisplay::Geometry &source,uint64_t targetResource,uint64_t sourceResource,
    TegraRender::ImageQuad &out) {
    if(!supported(transferRequest(request)) || !TegraDisplay::geometry(target) || !TegraDisplay::geometry(source) ||
       !rectangle(request.sourceRect,request.sourceFraction,source) ||
       !rectangle(request.targetRect,request.targetFraction,target))return false;
    Orientation o;if(!orientation(request.flags,o))return false;
    TegraRender::ImageQuad q={};q.version=TegraRender::Version;
    q.flags=(request.flags&UseNearestFilter)?0U:(uint32_t)TegraRender::LinearFilter;
    q.target=targetResource;q.source=sourceResource;
    q.x=request.targetRect.x;q.y=request.targetRect.y;
    q.width=request.targetRect.width+(request.targetFraction[0]?1U:0U);
    q.height=request.targetRect.height+(request.targetFraction[1]?1U:0U);
    const uint32_t sourceX=request.sourceRect.x*4+request.sourceFraction[0];
    const uint32_t sourceY=request.sourceRect.y*4+request.sourceFraction[1];
    const uint32_t targetX=request.targetRect.x*4+request.targetFraction[0];
    const uint32_t targetY=request.targetRect.y*4+request.targetFraction[1];
    for(unsigned vertex=0;vertex<4;++vertex) {
        const bool right=(vertex&1)!=0,top=(vertex&2)!=0;
        const uint32_t x=targetX+(right?request.targetRect.width*4:0U);
        const uint32_t y=targetY+(top?request.targetRect.height*4:0U);
        q.positions[4*vertex]=ratioBits((int32_t)(2*x)-(int32_t)(target.width*4),target.width*4);
        q.positions[4*vertex+1]=ratioBits((int32_t)(2*y)-(int32_t)(target.height*4),target.height*4);
        q.positions[4*vertex+3]=0x3f800000U;
        bool sourceRight,sourceTop;sourceCorner(o,right,top,sourceRight,sourceTop);
        const uint32_t u=sourceX+(sourceRight?request.sourceRect.width*4:0U);
        const uint32_t v=sourceY+(sourceTop?request.sourceRect.height*4:0U);
        q.uv[4*vertex]=ratioBits((int32_t)u,source.width*4);
        q.uv[4*vertex+1]=ratioBits((int32_t)v,source.height*4);
        q.uv[4*vertex+3]=0x3f800000U;
    }
    if(!TegraRender::validate(q))return false;
    out=q;return true;
}
}
