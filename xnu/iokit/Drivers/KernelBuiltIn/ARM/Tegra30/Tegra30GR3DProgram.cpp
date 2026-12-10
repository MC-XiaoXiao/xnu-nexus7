/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 setup/reset/draw register facts: Grate
 * ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d. Reset retains upstream license.
 */
#include "Tegra30GR3DProgram.h"
#include "Tegra30RenderProgram.h"
#include "Tegra30GR3DBinding.h"
namespace TegraGR3D {
static uint32_t immediate(uint32_t r,uint32_t v){return 0x40000000U|(r<<16)|v;}
static uint32_t increment(uint32_t r,uint32_t n){return 0x10000000U|(r<<16)|n;}
static uint32_t mask(uint32_t r,uint32_t m){return 0x30000000U|(r<<16)|m;}
static uint32_t depthFloatBits(int32_t q21) {
    // |q21| <= 2^21+1, so every integer is exactly representable as F32.
    // Adjust the exponent of the integer encoding to divide by 2^21.
    return q21?Binding::signedFloatBits(q21)-(21U<<23):0U;
}
static uint32_t polygonOffsetUnits(uint32_t bits) {
    // Nexus7 JZO54K NvArdPolygonOffset (Thumb1cd4): linear depth uses
    // trunc(units*16), saturated to [-2^21,2^21-1], in a signed22-bit field.
    // The vendor's *128 branch requires nonlinear format12; we bind linear11.
    // Decode finite F32 bits directly: no VFP or float-to-int runtime in XNU.
    const uint32_t exponent=(bits>>23)&255U;
    if(exponent<123U)return 0;
    const bool negative=(bits&0x80000000U)!=0;
    uint32_t magnitude;
    if(exponent>=144U)magnitude=negative?0x200000U:0x1fffffU;
    else {
        const uint32_t mantissa=(bits&0x7fffffU)|0x800000U;
        magnitude=mantissa>>(146U-exponent);
    }
    return (negative?0U-magnitude:magnitude)&0x3fffffU;
}
template <bool Store> class ProgramWriter {
    uint32_t *words;
public:
    uint32_t count;
    ProgramWriter(uint32_t *p):words(p),count(0){}
    void emit(uint32_t word){if(Store)words[count]=word;++count;}
    void reg(uint32_t r,uint32_t v){emit(increment(r,1));emit(v);}
    void reset(){unsigned i;
#include "Tegra30GR3DReset.inc"
    }
};
static uint32_t stencilOps(const TegraAttachment::StencilFace &f) {
    // Original Nexus7 NVIDIA NvArdSetStencilMask (JZO54K, Thumb2c28)
    // inserts the write-mask byte at9; its shared emitter sends these cached
    // words to e28/e29. Ref remains at17, operations at0/3/6. Keep the zero
    // mask's explicit KEEP operations as well as its disabled write bits.
    return (f.writeMask<<9)|(f.reference<<17)|(f.writeMask?(f.fail|(f.depthFail<<3)|(f.pass<<6)):0x49U);
}
template <bool Store> static void header(const ProgramQuad &q,const ProgramCommandInfo &info,ProgramWriter<Store> &w) {
    w.emit(0x60U<<6);w.reset();
    w.emit(immediate(0x503,0));w.emit(immediate(0x545,0));
    w.emit(immediate(0x740,0x35));w.emit(immediate(0xe27,1));
    static const uint32_t startup[]={0x1a020006,0x1ff,0x1ff,0x1ff,0x30,0x20,0x30,
                                    0x4a000e01,0x4a080100,0x440c0006};
    for(unsigned i=0;i<sizeof(startup)/4;++i)w.emit(startup[i]);
    w.reg(0x350,(q.clip.x<<16)|(q.clip.x+q.clip.width));
    w.reg(0x351,(q.clip.y<<16)|(q.clip.y+q.clip.height));
    uint32_t near=0,far=TegraRender::ProgramDepthRangeOne;
    if(q.flags&TegraRender::ProgramDepthRange){near=q.depthRange[0];far=q.depthRange[1];}
    const TegraAttachment::State &s=q.depthStencil;
    // reset() writes zero to344/345 on every job, including shader clears.
    if(q.flags&TegraRender::ProgramPolygonOffset) {
        w.emit(increment(0x344,2));w.emit(polygonOffsetUnits(q.polygonOffset[1]));w.emit(q.polygonOffset[0]);
    }
    w.reg(0x403,0x200U|(s.depthTest?((s.depthFunction<<4)|8U|(s.depthWrite?0x100U:0U)):0U));
    w.reg(0x404,(uint32_t)(((uint64_t)near*0xfffffU)>>20));
    w.reg(0x405,(uint32_t)(((uint64_t)far*0xfffffU)>>20));
    // Keep stencil writes after fragment KILL regardless of whether this
    // particular validated shader discards. Grate uses60 for late stencil.
    w.emit(immediate(0x40f,s.stencilTest?0x60U:0x48U));
    if(s.stencilTest) {
        w.reg(0x400,s.front.compareMask|(s.front.function<<8));
        w.reg(0x401,s.back.compareMask|(s.back.function<<8));
        w.reg(0x402,0x28U);
        w.reg(0xe28,stencilOps(s.front));w.reg(0xe29,stencilOps(s.back));
    }
    int32_t viewportX=0,viewportY=0,viewportWidth=(int32_t)q.target.width,viewportHeight=(int32_t)q.target.height;
    if(q.flags&TegraRender::ProgramViewport) {
        viewportX=q.viewport[0];viewportY=q.viewport[1];
        viewportWidth=q.viewport[2];viewportHeight=q.viewport[3];
    }
    w.emit(increment(0x352,6));
    // Methods 352..354 are bias; 355..357 are scale (Grate's register
    // definitions). Full-target origin zero makes X/Y pairs equal, but a
    // translated viewport must preserve their distinct order.
    w.emit(Binding::signedFloatBits(viewportX*16+viewportWidth*8));
    w.emit(Binding::signedFloatBits(viewportY*16+viewportHeight*8));
    // Map clip Z [-1,1] to [near,far]. Grate's hardware correction is
    // -2^-21 on both bias and scale, including a reversed/equal range.
    w.emit(depthFloatBits(2*(int32_t)(near+far)-2*(int32_t)TegraRender::ProgramDepthRangeOne-1));
    w.emit(Binding::floatBits((uint32_t)viewportWidth*8));w.emit(Binding::floatBits((uint32_t)viewportHeight*8));
    w.emit(depthFloatBits(2*((int32_t)far-(int32_t)near)-1));
    // Grate ce8c4d2 examples select pattern779 at method e26; RT_PARAMS
    // bit0 independently enables dither. Disabled jobs retain reset pattern0.
    if(q.flags&TegraRender::ProgramDither)w.emit(immediate(0xe26,0x779));
    uint32_t targets=2;
    if(s.depthTest) {w.reg(0xe00,q.depth.buffer.dma);w.reg(0xe10,(q.depth.pitch<<8)|(11U<<2));targets|=0x10001U;}
    if(s.stencilTest) {w.reg(0xe02,q.stencil.buffer.dma);w.reg(0xe12,(q.stencil.pitch<<8)|(3U<<2));targets|=4U;}
    w.reg(0xe01,q.target.buffer.dma);w.reg(0xe11,(q.target.pitch<<8)|(q.target.format<<2)|(q.flags&TegraRender::ProgramDither));w.reg(0x903,targets);
    for(unsigned slot=0;slot<16;++slot)if(info.program.attributeMask&(1U<<slot)) {
        const unsigned offset=4*TegraRender::programAttributeWordOffset(q.flags,info.program.attributeMask,slot);
        w.emit(increment(0x100+2*slot,2));w.emit(q.vertices.dma+offset);w.emit(0x104d);
    }
}
template <bool Store> static void tail(const ProgramQuad &q,const ProgramCommandInfo &info,ProgramWriter<Store> &w,uint32_t syncpoint) {
    if(q.flags&(TegraRender::ProgramCullFront|TegraRender::ProgramCullBack|TegraRender::ProgramFrontClockwise)) {
        const bool clockwise=(q.flags&TegraRender::ProgramFrontClockwise)!=0;
        uint32_t cull=0;
        if(q.flags&TegraRender::ProgramCullFront)cull|=clockwise?2U:1U;
        if(q.flags&TegraRender::ProgramCullBack)cull|=clockwise?1U:2U;
        // Shader upload writes method343 with its LINK count and no culling.
        // Override only after upload, preserving LINK and the setup constant.
        w.reg(0x343,(0x2e38U<<18)|((info.program.linkCount-1)<<5)|
                    (clockwise?0x8000U:0U)|(cull<<16));
    }
    uint32_t mode=0,count=0;TegraRender::decodeProgramPrimitive(q.flags,mode,count);
    Binding::invalidateTextures(w);
    for(unsigned slot=0;slot<16;++slot)if(info.program.samplerMask&(1U<<slot)) {
        const unsigned unit=q.fragmentUniforms->samplerUnits[slot];const Image &texture=q.textures[unit];
        uint32_t wrapS=(q.samplerWrap[0]>>(2*unit))&3U,wrapT=(q.samplerWrap[1]>>(2*unit))&3U;
        uint32_t wrap=(wrapS==TegraRender::ClampToEdge?2U:wrapS==TegraRender::MirroredRepeat?8U:0U)|
                      (wrapT==TegraRender::ClampToEdge?1U:wrapT==TegraRender::MirroredRepeat?4U:0U);
        uint32_t magMask=(q.flags&TegraRender::ProgramSeparateFilters)?q.magLinearMask:q.linearMask;
        uint32_t filters=((q.linearMask&(1U<<unit))?0x10000000U:0U)|
                         ((magMask&(1U<<unit))?0x20000000U:0U);
        if(q.samplerMips&(1U<<unit)) {
            // Grate TGR3D_TEXTURE_DESC1/2: 0x08000000 interpolates
            // between levels and bit7 of DESC2 disables mip selection.
            TegraTexture::MipLayout layout={};
            TegraTexture::mipLayout(texture.width,texture.height/2,layout);
            if(q.samplerMips&(1U<<(16+unit)))filters|=0x08000000U;
            w.reg(0x710+slot,texture.buffer.dma);
            w.emit(0x10000002U|((0x720+2*slot)<<16));
            w.emit((texture.format<<8)|wrap|filters);
            w.emit((layout.widthLog2<<28)|(layout.heightLog2<<24)|(layout.maxLevel<<12));
            w.reg(0x750+slot,0);
        }else Binding::emitTexture(w,slot,texture,wrap|filters);
    }
    w.reg(0x122,0xc0000000U|(mode<<24));w.reg(0x123,(count-1U)<<20);
    w.emit(0x20000001);w.emit((SyncpointOpDone<<8)|syncpoint);
}
static bool overlaps(const void *a,size_t bytes,const void *b,size_t otherBytes) {
    uintptr_t first=reinterpret_cast<uintptr_t>(a),second=reinterpret_cast<uintptr_t>(b),maximum=~uintptr_t(0);
    return first>maximum-bytes || second>maximum-otherBytes || (first<second+otherBytes && second<first+bytes);
}
static bool inputOverlap(const ProgramQuad &q,const void *out,size_t bytes) {
    return overlaps(out,bytes,&q,sizeof(q)) || overlaps(out,bytes,q.vertex,sizeof(*q.vertex)) ||
        overlaps(out,bytes,q.fragment,sizeof(*q.fragment)) || overlaps(out,bytes,q.vertexUniforms,sizeof(*q.vertexUniforms)) ||
        overlaps(out,bytes,q.fragmentUniforms,sizeof(*q.fragmentUniforms));
}
static bool emptyImage(const Image &i) {
    return !i.buffer.dma && !i.buffer.bytes && !i.width && !i.height && !i.pitch && !i.format;
}
static bool attachmentImage(const Image &i,const Image &target,uint32_t format,uint32_t element) {
    return i.width==target.width && i.height==target.height && i.width<=2048 && i.height<=2048 &&
        i.format==format && i.pitch==((i.width*element+63U)&~63U) &&
        i.buffer.bytes==((i.pitch*i.height+4095U)&~4095U) && Binding::range(i.buffer,i.pitch*i.height) &&
        !Binding::overlaps(i.buffer,target.buffer);
}
static ProgramResult inspect(const ProgramQuad &q,uint32_t syncpoint,ProgramCommandInfo &info,uint32_t &prefix,
                             const TegraGPUProgram::PreparedUpload *prepared) {
    if(!q.vertex || !q.fragment || !q.vertexUniforms || !q.fragmentUniforms)return InvalidShader;
    if(prepared) {
        if(!prepared->information(info.program) || !prepared->matchesSamplers(*q.fragmentUniforms))return InvalidShader;
    }else if(TegraGPUProgram::validate(*q.vertex,*q.fragment,*q.vertexUniforms,*q.fragmentUniforms,info.program)!=TegraGPUProgram::Valid)return InvalidShader;
    uint32_t mode,count;
    if(!TegraRender::decodeProgramPrimitive(q.flags,mode,count) || syncpoint>=32 || syncpoint==26 || !Binding::image(q.target,false) || !Binding::clip(q.target,q.clip) ||
       !Binding::range(q.vertices,ProgramVertexBytes) || Binding::overlaps(q.target.buffer,q.vertices) ||
       (q.textureMask&~0xffffU) || (q.linearMask&~0xffffU))return InvalidBindings;
    if((q.flags&TegraRender::ProgramPackedList) && count>TegraRender::programListCapacity(info.program.attributeMask))return InvalidBindings;
    if(q.flags&TegraRender::ProgramViewport) {
        if(!TegraRender::validProgramViewport(q.viewport))return InvalidBindings;
    }else for(unsigned lane=0;lane<4;++lane)if(q.viewport[lane])return InvalidBindings;
    if(q.flags&TegraRender::ProgramDepthRange) {
        if(!TegraRender::validProgramDepthRange(q.depthRange))return InvalidBindings;
    }else if(q.depthRange[0] || q.depthRange[1])return InvalidBindings;
    if(q.flags&TegraRender::ProgramPolygonOffset) {
        if(!TegraRender::validProgramPolygonOffset(q.polygonOffset))return InvalidBindings;
    }else if(q.polygonOffset[0] || q.polygonOffset[1])return InvalidBindings;
    if(q.flags&TegraRender::ProgramDepthStencil) {
        if(!TegraAttachment::validate(q.depthStencil))return InvalidBindings;
    }else if(!TegraAttachment::zero(q.depthStencil))return InvalidBindings;
    if(q.depthStencil.depthTest) {
        if(!attachmentImage(q.depth,q.target,11,2) || Binding::overlaps(q.depth.buffer,q.vertices))return InvalidBindings;
    }else if(!emptyImage(q.depth))return InvalidBindings;
    if(q.depthStencil.stencilTest) {
        if(!attachmentImage(q.stencil,q.target,3,1) || Binding::overlaps(q.stencil.buffer,q.vertices) ||
           (q.depthStencil.depthTest && Binding::overlaps(q.stencil.buffer,q.depth.buffer)))return InvalidBindings;
    }else if(!emptyImage(q.stencil))return InvalidBindings;
    if(!(q.flags&TegraRender::ProgramSamplerWrap) && (q.samplerWrap[0] || q.samplerWrap[1]))return InvalidBindings;
    if((q.magLinearMask&~q.textureMask) ||
       (!(q.flags&TegraRender::ProgramSeparateFilters) && q.magLinearMask))return InvalidBindings;
    if(!TegraRender::validProgramMipmaps(q.flags,q.textureMask,q.samplerMips))return InvalidBindings;
    for(unsigned unit=0;unit<16;++unit) {
        uint32_t s=(q.samplerWrap[0]>>(2*unit))&3U,t=(q.samplerWrap[1]>>(2*unit))&3U;
        if(s>TegraRender::MirroredRepeat || t>TegraRender::MirroredRepeat ||
           ((s || t) && !(q.textureMask&(1U<<unit))))return InvalidBindings;
    }
    info.textureMask=0;
    for(unsigned slot=0;slot<16;++slot)if(info.program.samplerMask&(1U<<slot)) {
        unsigned unit=q.fragmentUniforms->samplerUnits[slot];
        if(!(q.textureMask&(1U<<unit)))return InvalidBindings;
        const Image &texture=q.textures[unit];
        if(!Binding::image(texture,true) ||
           Binding::overlaps(q.target.buffer,texture.buffer) ||
           (q.depthStencil.depthTest && Binding::overlaps(q.depth.buffer,texture.buffer)) ||
           (q.depthStencil.stencilTest && Binding::overlaps(q.stencil.buffer,texture.buffer)))return InvalidBindings;
        if(q.samplerMips&(1U<<unit)) {
            TegraTexture::MipLayout layout;
            if(!(texture.height&1) || colorElement(texture.format)!=4 ||
               !TegraTexture::mipLayout(texture.width,texture.height/2,layout) ||
               !Binding::range(texture.buffer,layout.bytes))return InvalidBindings;
        }else {
            if(!Binding::textureDimensions(texture))return InvalidBindings;
            uint32_t wrap=((q.samplerWrap[0]|q.samplerWrap[1])>>(2*unit))&3U;
            if(wrap && ((texture.width&(texture.width-1)) || (texture.height&(texture.height-1))))return InvalidBindings;
        }
        info.textureMask|=1U<<unit;
    }
    // Keep one command recipe, with a separate compile-time counting writer.
    // Sizing needs the packet shape but no viewport/texture register values.
    ProgramWriter<false> w(0);header(q,info,w);prefix=w.count;tail(q,info,w,syncpoint);
    info.wordCount=w.count+info.program.wordCount;
    return info.wordCount<=MaxProgramWords?ProgramReady:ProgramNoSpace;
}
ProgramResult measureProgramQuad(const ProgramQuad &q,uint32_t syncpoint,ProgramCommandInfo &output,
                                 const TegraGPUProgram::PreparedUpload *prepared) {
    ProgramCommandInfo info;uint32_t prefix;ProgramResult result=inspect(q,syncpoint,info,prefix,prepared);
    if(result!=ProgramReady)return result;
    if(inputOverlap(q,&output,sizeof(output)) || (prepared && overlaps(prepared,sizeof(*prepared),&output,sizeof(output))))return InvalidProgramStorage;
    output=info;return ProgramReady;
}
ProgramResult ProgramQuadEncoding::prepare(const ProgramQuad &q,uint32_t ownedSyncpoint,
                                           const TegraGPUProgram::PreparedUpload *prepared) {
    quad=0;
    ProgramResult result=inspect(q,ownedSyncpoint,info,prefix,prepared);
    if(result==ProgramReady){quad=&q;upload=prepared;syncpoint=ownedSyncpoint;}
    return result;
}
ProgramResult ProgramQuadEncoding::emit(uint32_t *words,size_t capacity,ProgramCommandInfo &output) const {
    if(!quad)return InvalidProgramStorage;
    if(!words || capacity<info.wordCount)return ProgramNoSpace;
    const ProgramQuad &q=*quad;
    const size_t bytes=4*info.wordCount;
    if((reinterpret_cast<uintptr_t>(words)&3) || inputOverlap(q,words,bytes) || inputOverlap(q,&output,sizeof(output)) ||
       overlaps(words,bytes,&output,sizeof(output)) ||
       overlaps(this,sizeof(*this),words,bytes) || overlaps(this,sizeof(*this),&output,sizeof(output)) || (upload &&
       (overlaps(upload,sizeof(*upload),words,bytes) || overlaps(upload,sizeof(*upload),&output,sizeof(output)))))return InvalidProgramStorage;
    // Upload is the last fallible operation and preserves output on failure.
    // Run it first, at its final offset, then write the infallible header/tail.
    TegraGPUProgram::Layout layout;
    TegraGPUProgram::Status status=upload?upload->copy(words+prefix,info.program.wordCount,layout):
        TegraGPUProgram::upload(*q.vertex,*q.fragment,*q.vertexUniforms,*q.fragmentUniforms,
            words+prefix,info.program.wordCount,layout);
    if(status!=TegraGPUProgram::Valid)return InvalidShader;
    ProgramWriter<true> writer(words);header(q,info,writer);writer.count+=info.program.wordCount;tail(q,info,writer,syncpoint);
    output=info;return ProgramReady;
}
ProgramResult buildProgramQuad(const ProgramQuad &q,uint32_t *words,size_t capacity,uint32_t syncpoint,ProgramCommandInfo &output,
                               const TegraGPUProgram::PreparedUpload *prepared) {
    ProgramQuadEncoding encoding;
    const ProgramResult result=encoding.prepare(q,syncpoint,prepared);
    return result==ProgramReady?encoding.emit(words,capacity,output):result;
}
}
