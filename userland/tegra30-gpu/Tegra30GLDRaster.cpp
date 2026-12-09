/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GLDRaster.h"
#include <string.h>
namespace TegraGLDRaster {
namespace {
uint32_t word(const uint8_t *p,unsigned engineOffset) {
    uint32_t value;memcpy(&value,p+engineOffset-0x810,4);return value;
}
uint64_t wide(const uint8_t *p,unsigned engineOffset) {
    uint64_t value;memcpy(&value,p+engineOffset-0x810,8);return value;
}
uint8_t byte(const uint8_t *p,unsigned engineOffset){return p[engineOffset-0x810];}
uint16_t half(const uint8_t *p,unsigned engineOffset) {
    uint16_t value;memcpy(&value,p+engineOffset-0x810,2);return value;
}
bool zero(uint32_t bits){return !(bits&0x7fffffffU);}
bool finite(uint32_t bits){return (bits&0x7f800000U)!=0x7f800000U;}
bool depthRange(uint64_t bits,uint32_t &value) {
    // Native glDepthRangef/Rangex_Exec share the double-valued clamped
    // state at engine+2340/2348. Convert its bits without touching VFP.
    const unsigned exponent=(unsigned)((bits>>52)&0x7ffU);
    if(exponent==0x7ffU)return false;
    if(bits&0x8000000000000000ULL){value=0;return true;}
    if(bits>=0x3ff0000000000000ULL){value=DepthRangeOne;return true;}
    if(exponent<1002U){value=0;return true;}
    const unsigned shift=1055U-exponent;
    const uint64_t mantissa=(bits&0xfffffffffffffULL)|0x10000000000000ULL;
    value=(uint32_t)((mantissa+(1ULL<<(shift-1)))>>shift);
    return true;
}
bool colorMask(uint32_t bytes,uint32_t &output) {
    uint32_t mask=0;
    // Original glColorMask_Exec writes 00/ff in RGBA order at 3ba0..3ba3.
    for(unsigned lane=0;lane<4;++lane) {
        uint32_t value=(bytes>>(8*lane))&255U;
        if(value && value!=255)return false;
        if(value)mask|=1U<<lane;
    }
    output=mask;return true;
}
bool viewportPixel(uint32_t bits,uint32_t limit,int32_t &value) {
    if(zero(bits)){value=0;return true;}
    uint32_t exponent=(bits>>23)&255U;
    if(exponent<127U || exponent>142U)return false;
    unsigned shift=150U-exponent;
    uint32_t mantissa=(bits&0x7fffffU)|0x800000U;
    if(mantissa&((1U<<shift)-1U))return false;
    uint32_t magnitude=mantissa>>shift;
    if(magnitude>limit)return false;
    value=(bits&0x80000000U)?-(int32_t)magnitude:(int32_t)magnitude;
    return true;
}
int64_t signedWord(uint32_t n){return n&0x80000000U?(int64_t)n-0x100000000LL:(int64_t)n;}
bool stencilOperation(uint32_t gl,uint32_t &out) {
    if(!gl)out=0;
    else if(gl>=0x1e00 && gl<=0x1e03)out=gl-0x1e00+1;
    else if(gl==0x150a)out=5;
    else if(gl==0x8507 || gl==0x8508)out=gl-0x8507+6;
    else return false;
    return true;
}
bool stencilFace(const uint8_t *p,unsigned offset,unsigned maskOffset,TegraAttachment::StencilFace &f) {
    const uint32_t function=half(p,offset+8),reference=word(p,offset+4);
    if(function<0x200 || function>0x207)return false;
    f.function=function-0x200;f.reference=(reference&0x80000000U)?0U:reference>255U?255U:reference;
    f.compareMask=word(p,offset)&255U;f.writeMask=word(p,maskOffset)&255U;
    return stencilOperation(half(p,offset+10),f.fail) && stencilOperation(half(p,offset+12),f.depthFail) &&
        stencilOperation(half(p,offset+14),f.pass) && TegraAttachment::validate(f);
}
bool attachmentState(const uint8_t *p,uint32_t attachments,TegraAttachment::State &s) {
    if(attachments&~3U)return false;
    if((attachments&HasDepth) && byte(p,0x3b24)) {
        const uint32_t function=half(p,0x3b20),write=byte(p,0x3ba4);
        if(byte(p,0x3b24)!=1 || write>1 || function<0x200 || function>0x207)return false;
        s.depthTest=1;s.depthFunction=function-0x200;s.depthWrite=write;
    }
    if((attachments&HasStencil) && (word(p,0x3cd8)&1U)) {
        s.stencilTest=1;
        if(!stencilFace(p,0x3ca8,0x3b94,s.front) || !stencilFace(p,0x3cc8,0x3b9c,s.back))return false;
    }
    return true;
}
Status clip(const uint8_t *p,uint32_t width,uint32_t height,uint32_t out[4]) {
    out[0]=out[1]=0;out[2]=width;out[3]=height;
    uint32_t enabled=word(p,0x3c94);if(enabled&~1U)return UnsupportedState;
    if(!enabled)return Ready;
    int64_t x=signedWord(word(p,0x3c84)),y=signedWord(word(p,0x3c88)),
            w=signedWord(word(p,0x3c8c)),h=signedWord(word(p,0x3c90));
    if(w<0 || h<0)return InvalidState;
    int64_t right=x+w,top=y+h;
    if(x<0)x=0;if(y<0)y=0;
    if(right>(int64_t)width)right=width;if(top>(int64_t)height)top=height;
    if(x>=right || y>=top){memset(out,0,4*sizeof(uint32_t));return Empty;}
    out[0]=(uint32_t)x;out[1]=(uint32_t)y;out[2]=(uint32_t)(right-x);out[3]=(uint32_t)(top-y);
    return Ready;
}
}
Status decodeScissor(const void *common,size_t bytes,uint32_t width,uint32_t height,uint32_t output[4]) {
    uintptr_t start=(uintptr_t)common,end=(uintptr_t)output,maximum=~uintptr_t(0);
    if(!common || !output || bytes<CommonBytes || !width || !height || width>2048 || height>2048 ||
       start>maximum-CommonBytes || end>maximum-4*sizeof(uint32_t) ||
       (start<end+4*sizeof(uint32_t) && end<start+CommonBytes))return InvalidState;
    uint32_t rectangle[4];Status status=clip((const uint8_t *)common,width,height,rectangle);
    if(status==Ready || status==Empty)memcpy(output,rectangle,sizeof(rectangle));
    return status;
}
Status decodeClear(const void *common,size_t bytes,uint32_t width,uint32_t height,ClearState &output,
                   const ExplicitClear *explicitValues) {
    uintptr_t start=(uintptr_t)common,end=(uintptr_t)&output,maximum=~uintptr_t(0);
    if(!common || bytes<CommonBytes || !width || !height || width>2048 || height>2048 ||
       start>maximum-CommonBytes || end>maximum-sizeof(output) ||
       (start<end+sizeof(output) && end<start+CommonBytes))return InvalidState;
    const uint8_t *p=(const uint8_t *)common;ClearState state={};
    if(!colorMask(word(p,0x3ba0),state.colorMask))return InvalidState;
    if(!state.colorMask){output=state;return Empty;}
    for(unsigned lane=0;lane<4;++lane) {
        uint32_t bits=explicitValues?explicitValues->color[lane]:word(p,0x3af0+4*lane);
        if(!finite(bits))return InvalidState;
        state.color[lane]=(bits&0x80000000U)?0:(bits>0x3f800000U?0x3f800000U:bits);
    }
    Status status=clip(p,width,height,state.clip);
    // A preserved lane is read and written again; choose nondithered RGBA8
    // conversion for partial masks so it does not receive a second dither.
    state.dither=byte(p,0x3b38) && state.colorMask==15?1U:0U;
    if(status==Ready || status==Empty)output=state;
    return status;
}
bool decodeClearValues(const void *values,size_t bytes,uint32_t buffers,ExplicitClear &out) {
    if(buffers&~(NativeClearColor0|NativeClearDepth|NativeClearStencil))return false;
    ExplicitClear pending={};
    if(!buffers){out=pending;return true;}
    const uintptr_t first=(uintptr_t)values,last=(uintptr_t)&out,maximum=~uintptr_t(0);
    if(!values || bytes<NativeClearBytes || first>maximum-NativeClearBytes || last>maximum-sizeof(out) ||
       (first<last+sizeof(out) && last<first+NativeClearBytes))return false;
    const uint8_t *p=(const uint8_t *)values;
    if(buffers&NativeClearColor0)for(unsigned lane=0;lane<4;++lane) {
        uint32_t bits;memcpy(&bits,p+4*lane,4);if(!finite(bits))return false;
        pending.color[lane]=(bits&0x80000000U)?0U:bits>0x3f800000U?0x3f800000U:bits;
    }
    if(buffers&NativeClearDepth) {
        uint32_t bits;memcpy(&bits,p+0x10,4);if(!finite(bits))return false;
        if(!(bits&0x80000000U)) {
            if(bits>=0x3f800000U)pending.depthValue=65535;
            else {
                const uint32_t exponent=(bits>>23)&255U;
                if(exponent>=110U) {
                    const uint64_t product=(uint64_t)((bits&0x7fffffU)|0x800000U)*65535U;
                    const unsigned shift=150U-exponent;
                    uint32_t value=(uint32_t)(product>>shift);
                    const uint64_t remainder=product&((1ULL<<shift)-1),halfway=1ULL<<(shift-1);
                    if(remainder>halfway || (remainder==halfway && (value&1U)))++value;
                    pending.depthValue=value;
                }
            }
        }
    }
    if(buffers&NativeClearStencil) {
        uint32_t value;memcpy(&value,p+0x14,4);pending.stencilValue=value&255U;
    }
    out=pending;return true;
}
bool decodeAttachmentClear(const void *common,size_t bytes,AttachmentClear &out,uint32_t attachments,
                           const ExplicitClear *explicitValues) {
    if(!common || bytes<CommonBytes || (attachments&~3U))return false;
    if(explicitValues && (((attachments&HasDepth) && explicitValues->depthValue>65535U) ||
       ((attachments&HasStencil) && explicitValues->stencilValue>255U)))return false;
    const uint8_t *p=(const uint8_t *)common;
    const uint64_t depth=(attachments&HasDepth) && !explicitValues?wide(p,0x3ad8):0;
    const unsigned exponent=(unsigned)((depth>>52)&0x7ffU);
    if(exponent==0x7ffU || ((attachments&HasDepth) && byte(p,0x3ba4)>1))return false;
    AttachmentClear values={0,(attachments&HasDepth) && byte(p,0x3ba4)?65535U:0U,
        (attachments&HasStencil)?word(p,0x3b04)&255U:0U,(attachments&HasStencil)?word(p,0x3b94)&255U:0U};
    if(explicitValues) {
        values.depthValue=(attachments&HasDepth)?explicitValues->depthValue:0;
        values.stencilValue=(attachments&HasStencil)?explicitValues->stencilValue:0;
        out=values;return true;
    }
    if(!(depth&0x8000000000000000ULL)) {
        if(depth>=0x3ff0000000000000ULL)values.depthValue=65535;
        else if(exponent>=1006U) {
            // Exact 53-bit mantissa *65535 in two limbs; round to the nearest
            // D16 value without overflowing uint64 or first reducing to Q20.
            const uint64_t mantissa=(depth&0xfffffffffffffULL)|0x10000000000000ULL;
            const uint64_t low=(mantissa&0xffffffffULL)*65535U;
            const uint64_t high=(mantissa>>32)*65535U+(low>>32);
            const unsigned shift=1043U-exponent;
            uint32_t value=(uint32_t)(high>>shift);
            const uint64_t rest=high&((1ULL<<shift)-1),halfway=1ULL<<(shift-1);
            if(rest>halfway || (rest==halfway && ((uint32_t)low || (value&1U))))++value;
            values.depthValue=value;
        }
    }
    out=values;return true;
}
Status decode(const void *common,size_t bytes,uint32_t width,uint32_t height,State &output,uint32_t attachments) {
    uintptr_t start=(uintptr_t)common,end=(uintptr_t)&output,maximum=~uintptr_t(0);
    if(!common || bytes<CommonBytes || !width || !height || width>2048 || height>2048 ||
       start>maximum-CommonBytes || end>maximum-sizeof(output) ||
       (start<end+sizeof(output) && end<start+CommonBytes))return InvalidState;
    const uint8_t *p=(const uint8_t *)common;
    uint32_t vx=word(p,0x2360),vy=word(p,0x2364),vw=word(p,0x2368),vh=word(p,0x236c);
    if(!finite(vx) || !finite(vy) || !finite(vw) || !finite(vh) ||
       ((vw&0x80000000U) && !zero(vw)) || ((vh&0x80000000U) && !zero(vh)))return InvalidState;
    State state={{0,0,width,height},Copy,byte(p,0x3b38)?1U:0U,{0,0,0,0},0,0,{0,0,0,{0,0,0,0}},{0,DepthRangeOne},{},{0,0}};
    if(!attachmentState(p,attachments,state.depthStencil))return UnsupportedState;
    if(!colorMask(word(p,0x3ba0),state.colorMask))return InvalidState;
    if(state.colorMask!=15)state.dither=0;
    if(!viewportPixel(vx,32768,state.viewport[0]) || !viewportPixel(vy,32768,state.viewport[1]) ||
       !viewportPixel(vw,4096,state.viewport[2]) || !viewportPixel(vh,4096,state.viewport[3]))return InvalidState;
    if(zero(vw) || zero(vh)){memset(state.clip,0,sizeof(state.clip));output=state;return Empty;}
    if(!state.colorMask && !state.depthStencil.depthTest && !state.depthStencil.stencilTest) {
        memset(state.clip,0,sizeof(state.clip));output=state;return Empty;
    }
    if(!depthRange(wide(p,0x2340),state.depthRange[0]) ||
       !depthRange(wide(p,0x2348),state.depthRange[1]))return InvalidState;
    // Native glPolygonOffset_Exec stores factor/units at3c58/3c5c;
    // glIsEnabled queries POLYGON_OFFSET_FILL at3c6d. All submitted geometry
    // is triangles, so enabled offset applies to every supported primitive.
    const uint32_t offset=byte(p,0x3c6d);
    if(offset>1)return InvalidState;
    if(offset)for(unsigned lane=0;lane<2;++lane) {
        const uint32_t bits=word(p,0x3c58+4*lane);
        if(!finite(bits))return InvalidState;
        state.polygonOffset[lane]=zero(bits)?0U:bits;
    }
    if(byte(p,0x3c98))return UnsupportedState;
    // Native glIsEnabled reads CULL_FACE at 3c6a. glFrontFace/glCullFace
    // store their GLenum values as halfwords at 3c64/3c66, respectively.
    const uint32_t cull=byte(p,0x3c6a);
    if(cull>1)return InvalidState;
    if(cull || state.depthStencil.stencilTest) {
        const uint32_t front=half(p,0x3c64),face=half(p,0x3c66);
        if(front!=0x900 && front!=0x901)return InvalidState;
        if(cull) {
            if(face==0x404)state.facing=CullFront;
            else if(face==0x405)state.facing=CullBack;
            else if(face==0x408)state.facing=CullFront|CullBack;
            else return InvalidState;
        }
        if(front==0x900)state.facing|=FrontClockwise;
    }
    // Actual GLES enable/query stores. MULTISAMPLE alone has no effect on
    // this single-sample target. Missing depth/stencil buffers have always-pass
    // tests per GLES2 sections4.1.4/4.1.5; present buffers use decoded state.
    // Coverage, logic op and raster discard still need support.
    if(byte(p,0x3b8f) || byte(p,0x450d) || byte(p,0x450e) ||
       byte(p,0x450f) || byte(p,0x451f))return UnsupportedState;
    if(byte(p,0x3ac8)&1) {
        uint32_t equations=word(p,0x3a40),rgbEquation=equations&0xffffU,alphaEquation=equations>>16;
        uint32_t rgb=word(p,0x3a38),alpha=word(p,0x3a3c);
        if(rgbEquation==0x8007 || rgbEquation==0x8008) {
            bool maximum=rgbEquation==0x8008;
            if(alphaEquation==rgbEquation)state.blend=maximum?Maximum:Minimum;
            else if(alphaEquation==0x8007 || alphaEquation==0x8008)
                state.blend=maximum?MaximumMinimumAlpha:MinimumMaximumAlpha;
            else if(alphaEquation==0x8006 && alpha==1)
                state.blend=maximum?MaximumSourceAlpha:MinimumSourceAlpha;
            else if(alphaEquation==0x8006 && alpha==0x00010000)
                state.blend=maximum?MaximumDestinationAlpha:MinimumDestinationAlpha;
            else if(alphaEquation==0x8006 && alpha==0x03030001)
                state.blend=maximum?MaximumOverAlpha:MinimumOverAlpha;
            else state.blend=Generic;
        }
        else if(rgbEquation==0x800a || rgbEquation==0x800b) {
            if(rgb!=0x00010001)state.blend=Generic;
            else {
                const bool reverse=rgbEquation==0x800b;
                if(alphaEquation==rgbEquation && alpha==0x00010001)
                    state.blend=reverse?ReverseSubtract:Subtract;
                else if((alphaEquation==0x800a || alphaEquation==0x800b) && alpha==0x00010001)
                    state.blend=reverse?ReverseSubtractOppositeAlpha:SubtractOppositeAlpha;
                else if(alphaEquation==0x8006 && alpha==0x00010001)
                    state.blend=reverse?ReverseSubtractAddAlpha:SubtractAddAlpha;
                else if(alphaEquation==0x8006 && alpha==1)
                    state.blend=reverse?ReverseSubtractSourceAlpha:SubtractSourceAlpha;
                else if(alphaEquation==0x8006 && alpha==0x00010000)
                    state.blend=reverse?ReverseSubtractDestinationAlpha:SubtractDestinationAlpha;
                else if(alphaEquation==0x8006 && alpha==0x03030001)
                    state.blend=reverse?ReverseSubtractOverAlpha:SubtractOverAlpha;
                else state.blend=Generic;
            }
        }
        else if(equations!=0x80068006)state.blend=Generic;
        else if(!rgb && !alpha)state.blend=Clear;
        else if(rgb==0x00010000 && alpha==rgb)state.blend=KeepDestination;
        else if(rgb==0x03030306 && alpha==rgb)state.blend=MultiplyWithDestinationAlpha;
        else if(rgb==0x03030306 && alpha==0x03030001)state.blend=MultiplyWithOverAlpha;
        else if(rgb==0x00000306 || rgb==0x03000000) {
            if(alpha==0x00000306 || alpha==0x03000000 || alpha==0x00000304 || alpha==0x03020000)state.blend=Multiply;
            else if(alpha==1)state.blend=MultiplySourceAlpha;
            else if(alpha==0x00010000)state.blend=MultiplyDestinationAlpha;
            else if(alpha==0x03030001)state.blend=MultiplyOverAlpha;
            else state.blend=Generic;
        }
        else if(rgb==0x03030001 && alpha==0x03030001)state.blend=PremultipliedSourceOver;
        else if(rgb==0x03030302 && alpha==0x03030302)state.blend=StraightSourceOver;
        else if(rgb==0x03030302 && alpha==0x03030001)state.blend=StraightSourceOverSeparateAlpha;
        else if(rgb==0x00010001 && alpha==0x00010001)state.blend=Additive;
        else if(rgb==0x00010302 && alpha==0x00010302)state.blend=SourceAlphaAdditive;
        else if(rgb==0x00010302 && alpha==0x00010001)state.blend=SourceAlphaAdditiveSeparateAlpha;
        else if(rgb==0x03010001 && (alpha==0x03010001 || alpha==0x03030001))state.blend=Screen;
        else if(rgb==0x00010305 && alpha==rgb)state.blend=DestinationOver;
        else if(rgb==0x00000304 && alpha==rgb)state.blend=SourceIn;
        else if(rgb==0x00000305 && alpha==rgb)state.blend=SourceOut;
        else if(rgb==0x03020000 && alpha==rgb)state.blend=DestinationIn;
        else if(rgb==0x03030000 && alpha==rgb)state.blend=DestinationOut;
        else if(rgb==0x03030304 && (alpha==rgb || alpha==0x00010000))state.blend=SourceAtop;
        else if(rgb==0x03020305 && (alpha==rgb || alpha==1))state.blend=DestinationAtop;
        else if(rgb==0x03030305 && alpha==rgb)state.blend=ExclusiveOr;
        else if(rgb!=1 || alpha!=1)state.blend=Generic;
        if(state.blend==Generic) {
            if(!blendEquation(rgbEquation) || !blendEquation(alphaEquation) ||
               !blendFactors(rgb,rgbEquation) || !blendFactors(alpha,alphaEquation))return UnsupportedState;
            state.generic.rgbFactors=rgb;state.generic.alphaFactors=alpha;state.generic.equations=equations;
            const uint32_t colorComponents=constantComponents(rgb,rgbEquation,false)|constantComponents(alpha,alphaEquation,true);
            for(unsigned lane=0;lane<4;++lane)if(colorComponents&((1U<<lane)|(1U<<(4+lane)))) {
                // Actual glBlendColor_Exec copies/clamps effective color
                // into3ab8..3ac4, separately from raw82f8..8304 storage.
                uint32_t bits=word(p,0x3ab8+4*lane);
                if(!finite(bits))return InvalidState;
                state.generic.color[lane]=(bits&0x80000000U)?0:(bits>0x3f800000U?0x3f800000U:bits);
            }
        }
    }
    // A destination-only draw must not redither pixels it preserves.
    if(state.blend==KeepDestination)state.dither=0;
    Status status=clip(p,width,height,state.clip);
    if(status==Ready || status==Empty)output=state;
    return status;
}
}
