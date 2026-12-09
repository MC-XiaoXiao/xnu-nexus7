/* SPDX-License-Identifier: BSD-2-Clause
 * Register facts and setup sequence: Grate ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d.
 * Ported reset and shader artifacts carry upstream permission notices.
 */
#include "Tegra30GR3D.h"
#include "Tegra30GR3DBinding.h"
namespace TegraGR3D {
using namespace Binding;
#include "Tegra30GR3DProgram.inc"
#include "Tegra30GR3DComposite.inc"
static uint32_t immediate(uint32_t r,uint32_t v){return 0x40000000U|(r<<16)|v;}
static uint32_t increment(uint32_t r,uint32_t n){return 0x10000000U|(r<<16)|n;}
static uint32_t mask(uint32_t r,uint32_t m){return 0x30000000U|(r<<16)|m;}
static bool valid(const CopyQuad &q,uint32_t id) {
    return id<32 && id!=26 && image(q.target,false) && image(q.texture,true) &&
        range(q.vertices,128) && !overlaps(q.target.buffer,q.texture.buffer) &&
        !overlaps(q.target.buffer,q.vertices);
}
class Writer {
    CommandBuffer *destination;
    const CommandBuffer *reference;
    uint32_t cursor;
    bool good;
public:
    Writer(CommandBuffer *d,const CommandBuffer *r):destination(d),reference(r),cursor(0),good(true) {}
    void emit(uint32_t word) {
        if(cursor>=MaxWords || (reference && (cursor>=reference->count || reference->words[cursor]!=word)))good=false;
        if(good && destination)destination->words[cursor]=word;
        ++cursor;
    }
    void reg(uint32_t address,uint32_t value){emit(increment(address,1));emit(value);}
    void sequence(const uint32_t *words,uint32_t count){for(uint32_t i=0;i<count;++i)emit(words[i]);}
    void reset(){unsigned i;
#include "Tegra30GR3DReset.inc"
    }
    bool finish(){if(reference && cursor!=reference->count)good=false;
        if(destination)destination->count=good?cursor:0;return good;}
};
static bool fragmentSequence(const uint32_t *words,uint32_t count,Writer &w,bool opaque,bool copy) {
    if(!opaque){w.sequence(words,count);return true;}
    // Parse only compiled-in fixed uploads. No caller shader or packet enters
    // this path. Alpha is changed in the last ALU group, after all RGB factors.
    for(unsigned i=0;i<count;) {
        const uint32_t header=words[i++],opcode=header>>28;
        if(opcode==4){w.emit(header);continue;}
        if(opcode!=1 && opcode!=2)return false;
        const unsigned method=(header>>16)&0xfffU,n=header&0xffffU;
        if(n>count-i)return false;
        if(opcode==2 && method==0x804) {
            if(n && (n<8 || (n&7U)))return false;
            const unsigned output=n?n:8;
            w.emit((header&~0xffffU)|output);
            for(unsigned j=0;j<output;++j) {
                uint32_t value;
                if(j==output-2)value=0x0101c7e8U; // r3.h = #1 * #1 + #0, sat
                else if(j==output-1)value=0x3f41f200U;
                else value=n?words[i+j]:((j&1U)?0x3e41f200U:0x000fe7e8U);
                w.emit(value);
            }
        }else {
            w.emit(header);
            for(unsigned j=0;j<n;++j)
                w.emit(copy && opcode==2 && method==0x801 && j+1==n?1U:words[i+j]);
        }
        i+=n;
    }
    return true;
}
static bool bindings(const CopyQuad &q,const Image *background,uint32_t syncpoint,bool affine=false) {
    if(!valid(q,syncpoint))return false;
    if(!textureDimensions(q.texture))return false;
    if(background && (!image(*background,true) || !textureDimensions(*background) ||
       background->width!=q.target.width || background->height!=q.target.height ||
       (!affine && (q.texture.width!=q.target.width || q.texture.height!=q.target.height)) ||
       overlaps(q.target.buffer,background->buffer)))return false;
    return true;
}
bool validateCopyBindings(const CopyQuad &q,uint32_t id){return bindings(q,0,id);}
bool validateSourceOverBindings(const SourceOverQuad &q,uint32_t id){return bindings(q.source,&q.background,id);}
static bool clip(const CopyQuad &q,const Clip &c) {
    return Binding::clip(q.target,c);
}
bool validateClippedCopyBindings(const ClippedCopyQuad &q,uint32_t id){return bindings(q.image,0,id) && clip(q.image,q.clip);}
bool validateCompositeBindings(const CompositeQuad &q,uint32_t id) {
    return q.opacity<=256 && bindings(q.image.source,&q.image.background,id,true) && clip(q.image.source,q.clip);
}
static bool pipeline(const CopyQuad &q,const Image *background,Writer &w,uint32_t syncpoint,const Clip *c=0,const uint32_t *opacity=0) {
    if(!bindings(q,background,syncpoint,opacity!=0))return false;
    if(opacity && (!background || !c || *opacity>256))return false;
    if(c && !clip(q,*c))return false;
    w.emit(0x60U<<6);w.reset();
    w.emit(immediate(0x503,0));w.emit(immediate(0x545,0));
    w.emit(immediate(0x740,0x35));w.emit(immediate(0xe27,1));
    static const uint32_t startup[]={0x1a020006,0x1ff,0x1ff,0x1ff,0x30,0x20,0x30,
                                    0x4a000e01,0x4a080100,0x440c0006};
    w.sequence(startup,sizeof(startup)/4);
    // Grate's SCISSOR_MIN occupies bits16..31, exclusive MAX bits0..15.
    // Keep the viewport at the full target; scissor does not scale vertices.
    w.reg(0x350,c?((c->x<<16)|(c->x+c->width)):q.target.width);
    w.reg(0x351,c?((c->y<<16)|(c->y+c->height)):q.target.height);
    w.reg(0x343,(0x2e38U<<18)|(opacity?1U<<5:0)); // linker count minus one
    w.reg(0x403,0x200);w.reg(0x404,0);w.reg(0x405,0xfffff);
    w.emit(immediate(0x40f,0x48));w.reg(0xe20,0x4a000000);
    w.reg(0x501,0x223212cf);w.reg(0x520,opacity?0x20006004:(background?0x20006003:0x20006002));
    w.reg(0x546,opacity?0xc0:(background?0x80:0x40));
    w.reg(0xe21,opacity?0x220:0x140); // two rows/div32 or one row/div64
    w.emit(increment(0x352,6));
    w.emit(floatBits(q.target.width*8));w.emit(floatBits(q.target.height*8));w.emit(0xb5000000);
    w.emit(floatBits(q.target.width*8));w.emit(floatBits(q.target.height*8));w.emit(0x3f7ffff8);
    w.reg(0xe01,q.target.buffer.dma); // fragment DW stores to RT1
    w.reg(0xe11,(q.target.pitch<<8)|(q.target.format<<2));w.reg(0x903,2);
    w.emit(increment(0x100,2));w.emit(q.vertices.dma);w.emit(0x104d);
    w.emit(increment(0x102,2));w.emit(q.vertices.dma+64);w.emit(0x104d);
    w.reg(0x120,opacity?0x00030181:0x00030081); // two inputs; position/source UV[/screen UV]
    w.emit(immediate(0x205,0));w.emit(immediate(0xe22,0));
    w.emit(immediate(0x603,0));w.emit(immediate(0x803,0));
    if(opacity) {
        // c0=(.5,.5,.5,.5) maps affine clip XY to screen UV. Exact IEEE
        // constants and FX10 opacity (fraction bits=8); no kernel VFP.
        w.emit(immediate(0x207,0));w.emit(0x22080004);
        for(unsigned i=0;i<4;++i)w.emit(0x3f000000);
        w.reg(0x820,*opacity);
        w.sequence(compositeVertex,sizeof(compositeVertex)/4);
        if(!fragmentSequence(compositeFragment,sizeof(compositeFragment)/4,w,q.opaqueAlpha,false))return false;
        w.sequence(compositeLinker,sizeof(compositeLinker)/4);
    }else {
    w.sequence(quadVertex,sizeof(quadVertex)/4);
    if(background) {
        if(!fragmentSequence(sourceOverFragment,sizeof(sourceOverFragment)/4,w,q.opaqueAlpha,false))return false;
    }else if(!fragmentSequence(copyFragment,sizeof(copyFragment)/4,w,q.opaqueAlpha,true))return false;
    w.sequence(quadLinker,sizeof(quadLinker)/4);
    }
    // Tegra30 cache/internal state maintenance sequence before each draw.
    Binding::invalidateTextures(w);
    Binding::emitTexture(w,0,q.texture,3U|(q.linearFilter?0x30000000U:0));
    // Background is sampled at pixel centers, without source filtering.
    if(background)Binding::emitTexture(w,1,*background,3U);
    w.reg(0x122,0xc5000000);w.reg(0x123,3U<<20); // four vertices, triangle strip
    // RD_DONE does not cover all shader/output work and cannot retire a draw.
    w.emit(0x20000001);w.emit((SyncpointOpDone<<8)|syncpoint);
    return w.finish();
}
bool buildCompositeQuad(const CompositeQuad &q,CommandBuffer &b,uint32_t id) {
    b.count=0;Writer writer(&b,0);return pipeline(q.image.source,&q.image.background,writer,id,&q.clip,&q.opacity);
}
bool validateCompositeQuad(const CommandBuffer &b,const CompositeQuad &q,uint32_t id) {
    if(!b.count || b.count>MaxWords)return false;
    Writer writer(0,&b);return pipeline(q.image.source,&q.image.background,writer,id,&q.clip,&q.opacity);
}
bool buildCopyQuad(const CopyQuad &q,CommandBuffer &b,uint32_t id) {
    b.count=0;Writer writer(&b,0);return pipeline(q,0,writer,id);
}
bool validateCopyQuad(const CommandBuffer &b,const CopyQuad &q,uint32_t id) {
    if(!b.count || b.count>MaxWords)return false;
    Writer writer(0,&b);return pipeline(q,0,writer,id);
}
bool buildSourceOverQuad(const SourceOverQuad &q,CommandBuffer &b,uint32_t id) {
    b.count=0;Writer writer(&b,0);return pipeline(q.source,&q.background,writer,id);
}
bool validateSourceOverQuad(const CommandBuffer &b,const SourceOverQuad &q,uint32_t id) {
    if(!b.count || b.count>MaxWords)return false;
    Writer writer(0,&b);return pipeline(q.source,&q.background,writer,id);
}
bool buildClippedCopyQuad(const ClippedCopyQuad &q,CommandBuffer &b,uint32_t id) {
    b.count=0;Writer writer(&b,0);return pipeline(q.image,0,writer,id,&q.clip);
}
bool validateClippedCopyQuad(const CommandBuffer &b,const ClippedCopyQuad &q,uint32_t id) {
    if(!b.count || b.count>MaxWords)return false;
    Writer writer(0,&b);return pipeline(q.image,0,writer,id,&q.clip);
}
}
