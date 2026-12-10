/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 stream layouts: grate ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d,
 * fragment_asm.h/.y, docs/fragment-shader-isa.md and shader-linking.md.
 * Explicit numeric field encoding; no upstream implementation is embedded.
 */
#include "Tegra30GLDFragment.h"
#include "Tegra30GLDPP.h"
#include "Tegra30GLDRaster.h"
#include <string.h>
namespace TegraGLDFragment {
namespace PP=TegraGLDPP;
bool encodeFP20(uint32_t bits,uint32_t &output) {
    if(!(bits&0x7fffffffU)) {output=0;return true;}
    const unsigned exponent=(bits>>23)&255;
    if(exponent<97 || exponent>158)return false;
    output=((bits>>12)&0x80000U)|((exponent-96)<<13)|((bits&0x7fffffU)>>10);
    return true;
}
static bool floating(const PP::Binding &b,uint32_t tag,bool interpolant=false) {
    return b.type==0 && b.precision>=(interpolant?1U:2U) && b.precision<=3 &&
        (b.raw[0]&~255U)==tag && !(b.raw[1]&~0x3fffU);
}
static bool booleanBinding(const PP::Binding &b,uint32_t tag) {
    return b.type==PP::Boolean && b.precision>=1 && b.precision<=3 &&
        (b.raw[0]&~255U)==tag && !(b.raw[1]&~0x3fffU);
}
struct Source { uint32_t reg, fixed, high, negate, absolute; };
static Source scalar(uint32_t reg) {Source s={reg,0,0,0,0};return s;}
static Source literal(bool one) {Source s={31,1,one?1U:0U,0,0};return s;}
static uint32_t operand(const Source &s) {
    return (s.reg<<6)|(s.high<<5)|(s.fixed<<3)|(s.absolute<<2)|(s.negate<<1);
}
static void alu(uint32_t *words,uint32_t destination,uint32_t mask,
                const Source &a,const Source &b,const Source &c,bool saturate) {
    const uint64_t instruction=(uint64_t(operand(a))<<32)|(uint64_t(operand(b))<<19)|
        (uint64_t(operand(c))<<6)|(uint64_t(mask)<<45)|(uint64_t(destination)<<47)|
        (saturate?(uint64_t(1)<<56):0);
    words[0]=uint32_t(instruction>>32);words[1]=uint32_t(instruction);
}
class Builder {
public:
    Program p;
    Builder() {memset(&p,0,sizeof(p));}
    bool batch(Batch *&b) {
        if(p.batchCount==MaxBatches)return false;
        b=&p.batches[p.batchCount++];return true;
    }
    bool arithmetic(Batch &b,uint32_t *&words) {
        if(p.aluCount==MaxBatches)return false;
        b.aluSchedule=(p.aluCount<<2)|1;words=p.alu[p.aluCount++];
        // A disabled scalar writes to the dedicated #0/#1 constant register.
        for(unsigned lane=0;lane<4;++lane) {words[2*lane]=0x000f87c8U;words[2*lane+1]=0x3e41f200U;}
        return true;
    }
    bool interpolate(unsigned attribute,unsigned components,bool packed=false) {
        Batch *b;if(!batch(b) || p.mfuCount==MaxBatches)return false;
        b->mfuSchedule=(p.mfuCount<<2)|1;
        uint64_t instruction=(uint64_t(4)<<58)|(uint64_t(1)<<54)|
            (uint64_t(0x1ca)<<43)|(uint64_t(0x1ba)<<32);
        if(packed)p.attributes[attribute].tram|=InterpolationFX10ZW;
        for(unsigned lane=packed?2U:0U;lane<components;++lane)
            instruction|=uint64_t((attribute<<3)|(packed?4U:2U))<<(7*lane);
        p.mfu[p.mfuCount][0]=uint32_t(instruction>>32);
        p.mfu[p.mfuCount++][1]=uint32_t(instruction);return true;
    }
    bool math(unsigned opcode) {
        if(opcode!=1 && opcode!=2 && opcode!=3 && opcode!=4 && opcode!=5 && opcode!=8 && opcode!=9)return false;
        Batch *b;if(!batch(b) || p.mfuCount==MaxBatches)return false;
        b->mfuSchedule=(p.mfuCount<<2)|1;
        // Supported SFU math operates on staged r0, without TRAM/MUL fields.
        const uint64_t instruction=uint64_t(opcode)<<54;
        p.mfu[p.mfuCount][0]=uint32_t(instruction>>32);
        p.mfu[p.mfuCount++][1]=uint32_t(instruction);return true;
    }
};
// r0..r3 carry the MFU/TEX packet; g0..g7 name ALU working values.
// The upload scheduler combines dependent stages before GPU execution.
static uint32_t physical(unsigned scalarIndex) {return 16+scalarIndex;}
struct ArithmeticInputs {
    unsigned attributeCount, attributes[3], offsets[3], aliasOffset, mathOffset, scalarCount;
    uint8_t aliasMask;
};
static bool binaryMath(uint8_t opcode) {return opcode==PP::Power || opcode==PP::Divide;}
static bool interpolatedCoordinates(const PP::Operand &uv) {
    return uv.bank==PP::Attribute && !uv.negate && !uv.absolute &&
        uv.swizzle[0]==0 && uv.swizzle[1]==1;
}
static unsigned textureScratch(const PP::Operation &o) {
    // Permanent values and uniforms never alias the r0/r1 destinations.
    // Attribute swizzles do, so retain a snapshot for that general case.
    return o.source[0].bank==PP::Attribute && !interpolatedCoordinates(o.source[0])?2U:0U;
}
static unsigned mathOpcode(uint8_t opcode) {
    return (opcode==PP::Reciprocal || opcode==PP::Divide)?1U:opcode==PP::ReciprocalSquareRoot?2U:
        (opcode==PP::Log2 || opcode==PP::Power)?3U:
        opcode==PP::SquareRoot?5U:opcode==PP::Exp2?9U:
        (opcode==PP::Fraction || opcode==PP::Floor || opcode==PP::Ceiling)?8U:0U;
}
static ArithmeticInputs arithmeticInputs(const PP::Program &pp,const PP::Operation &o) {
    ArithmeticInputs inputs;memset(&inputs,0,sizeof(inputs));
    uint8_t selfMask=0;bool snapshot=false;
    const unsigned dot=PP::dotWidth(o),reduction=PP::reductionWidth(o);
    for(unsigned j=0;j<o.sourceCount;++j) {
        const PP::Operand &s=o.source[j];
        const unsigned readMask=PP::sourceReadMask(o,j);
        if(s.bank==PP::Attribute) {
            unsigned a=0;while(a<inputs.attributeCount && inputs.attributes[a]!=s.index)++a;
            if(a==inputs.attributeCount)inputs.attributes[inputs.attributeCount++]=s.index;
        }
        if(o.destination.bank==PP::Temporary && s.bank==PP::Temporary && s.index==o.destination.index)
            for(unsigned lane=0;lane<4;++lane)if(readMask&(1U<<lane)) {
                selfMask|=uint8_t(1U<<s.swizzle[lane]);
                if((!mathOpcode(o.opcode) || binaryMath(o.opcode)) &&
                   (dot || reduction || o.opcode==PP::Cross || o.opcode==PP::Interpolate || o.opcode==PP::Clamp ||
                    o.opcode==PP::Sign || binaryMath(o.opcode) || s.swizzle[lane]!=lane))snapshot=true;
            }
    }
    // Binary SFU math overwrites r0 even with one interpolant. Preserve every
    // attribute once, shared by both operands, before any scalar math.
    if(inputs.attributeCount>1 || binaryMath(o.opcode))for(unsigned a=0;a<inputs.attributeCount;++a) {
        inputs.offsets[a]=inputs.scalarCount;
        inputs.scalarCount+=pp.attributes[inputs.attributes[a]].components;
    }
    inputs.aliasOffset=inputs.scalarCount;
    if(snapshot) {
        inputs.aliasMask=selfMask;
        inputs.scalarCount+=pp.temporaries[o.destination.index].components;
    }
    inputs.mathOffset=inputs.scalarCount;
    if(mathOpcode(o.opcode) && !binaryMath(o.opcode))
        for(unsigned lane=0;lane<4;++lane)if(o.destination.writeMask&(1U<<lane))
            ++inputs.scalarCount;
    return inputs;
}
static Status allocateTemporaries(const PP::Program &pp,uint16_t temporaries[][4],
                                 uint16_t scratch[PP::MaxOperations],unsigned &allocated) {
    uint16_t firstWrite[PP::MaxBindings][4],lastTouch[PP::MaxBindings][4];
    memset(firstWrite,0xff,sizeof(firstWrite));memset(lastTouch,0,sizeof(lastTouch));
    memset(temporaries,0xff,PP::MaxBindings*4*sizeof(uint16_t));
    unsigned colorRow=PP::MaxBindings;
    if(pp.outputCount==1 && pp.operationCount>=2) {
        const PP::Operation &publish=pp.operations[pp.operationCount-2];
        const PP::Operand &s=publish.source[0];
        // A sole final identity export can share its temporary's storage.
        // Native QuartzCore emits this as MTC; flow lowering uses MOV.
        bool earlierOutput=false;
        for(unsigned i=0;i+2<pp.operationCount;++i)
            if(pp.operations[i].destination.bank==PP::Output)earlierOutput=true;
        if(!earlierOutput && (publish.opcode==PP::Move || publish.opcode==PP::Convert) && publish.destination.bank==PP::Output &&
           !publish.destination.index && publish.destination.writeMask==15 && publish.sourceCount==1 &&
           s.bank==PP::Temporary && pp.temporaries[s.index].components==4 && !s.negate && !s.absolute &&
           s.swizzle[0]==0 && s.swizzle[1]==1 && s.swizzle[2]==2 && s.swizzle[3]==3)colorRow=s.index;
    }
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        if(o.destination.bank==PP::Temporary && o.opcode!=PP::Return)
            for(unsigned lane=0;lane<4;++lane)if(o.destination.writeMask&(1U<<lane)) {
                if(firstWrite[o.destination.index][lane]==0xffffU)firstWrite[o.destination.index][lane]=uint16_t(i);
                lastTouch[o.destination.index][lane]=uint16_t(i);
            }
        for(unsigned j=0;j<o.sourceCount;++j)if(o.source[j].bank==PP::Temporary) {
            const PP::Operand &s=o.source[j];const unsigned mask=PP::sourceReadMask(o,j);
            for(unsigned lane=0;lane<4;++lane)if(mask&(1U<<lane))lastTouch[s.index][s.swizzle[lane]]=uint16_t(i);
        }
    }
    // Color storage occupies scalar slots0..3; the lowered final color
    // version can use it directly. The remaining four FP20 slots hold other
    // temporary components and transient coordinate/alias snapshots.
    // A component keeps one assignment from its first write to its last use;
    // separate lifetimes may reuse the same slot. Undefined PP reads are
    // still rejected by the logical definition checks during code emission.
    unsigned owners[4];memset(owners,0xff,sizeof(owners));allocated=4;
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        // These emit one componentwise ALU batch. An identity-swizzled
        // dying source can become the new destination in place: each scalar
        // lane reads its inputs before writing that same lane. Reductions,
        // SFU and multistep operations retain their separate storage.
        const bool componentwise=o.opcode==PP::Move || o.opcode==PP::Convert ||
            o.opcode==PP::Add || o.opcode==PP::Subtract || o.opcode==PP::Multiply ||
            o.opcode==PP::MultiplyAdd || o.opcode==PP::Minimum || o.opcode==PP::Maximum ||
            o.opcode==PP::AbsoluteValue;
        for(unsigned t=0;t<pp.temporaryCount;++t)for(unsigned lane=0;lane<4;++lane)
            if(firstWrite[t][lane]==i) {
                if(t==colorRow) {temporaries[t][lane]=uint16_t(lane);continue;}
                unsigned slot=4;
                if(componentwise && pp.temporaries[t].type==PP::Float)
                    for(unsigned j=0;j<o.sourceCount && slot==4;++j) {
                        const PP::Operand &s=o.source[j];
                        if(s.bank!=PP::Temporary || s.index==t || pp.temporaries[s.index].type!=PP::Float ||
                           firstWrite[s.index][lane]>=i || lastTouch[s.index][lane]!=i ||
                           !(PP::sourceReadMask(o,j)&(1U<<lane)) ||
                           temporaries[s.index][lane]<4 || temporaries[s.index][lane]>=8)continue;
                        bool identity=true;
                        for(unsigned source=0;source<o.sourceCount;++source) {
                            const PP::Operand &read=o.source[source];
                            if(read.bank==PP::Temporary && read.index==s.index)
                                for(unsigned component=0;component<4;++component)
                                    if(read.swizzle[component]!=component)identity=false;
                        }
                        const unsigned candidate=temporaries[s.index][lane]-4;
                        if(identity && owners[candidate]==s.index*4+lane)slot=candidate;
                    }
                if(slot==4) {slot=0;while(slot<4 && owners[slot]!=~0U)++slot;}
                if(slot==4)return ResourceLimit;
                owners[slot]=t*4+lane;temporaries[t][lane]=uint16_t(4+slot);
                if(5+slot>allocated)allocated=5+slot;
            }
        const unsigned needed=o.opcode==PP::Texture?textureScratch(o):
            o.opcode==PP::GuardedKill?(o.sourceCount==2?1U:0U):
            (o.opcode==PP::Return || o.opcode==PP::Kill)?0U:arithmeticInputs(pp,o).scalarCount;
        scratch[i]=4;
        if(needed) {
            unsigned first=0;
            for(;first+needed<=4;++first) {
                bool available=true;
                for(unsigned slot=first;slot<first+needed;++slot)if(owners[slot]!=~0U)available=false;
                if(available)break;
            }
            if(first+needed>4)return ResourceLimit;
            scratch[i]=uint16_t(4+first);
            if(4+first+needed>allocated)allocated=4+first+needed;
        }
        // Release only the current owner. A coalesced destination keeps the
        // dying source's slot through its own later lifetime; a release of
        // the old logical name must not free that newly transferred value.
        for(unsigned t=0;t<pp.temporaryCount;++t)for(unsigned lane=0;lane<4;++lane)
            if(firstWrite[t][lane]!=0xffffU && firstWrite[t][lane]<=i && lastTouch[t][lane]==i)
                if(temporaries[t][lane]>=4 && owners[temporaries[t][lane]-4]==t*4+lane)
                    owners[temporaries[t][lane]-4]=~0U;
    }
    return Compiled;
}
static Status arithmeticSources(const PP::Program &pp,const PP::Operation &o,const ArithmeticInputs &inputs,
    unsigned scratch,const uint16_t temporaries[][4],const uint16_t parameters[][4],const uint8_t *defined,
    unsigned readMask,Source values[4][3]) {
    for(unsigned lane=0;lane<4;++lane) {
        values[lane][0]=literal(false);values[lane][1]=literal(true);values[lane][2]=literal(false);
        if(!(readMask&(1U<<lane)))continue;
        for(unsigned j=0;j<o.sourceCount;++j) {
            if(!(PP::sourceReadMask(o,j)&(1U<<lane)))continue;
            const PP::Operand &s=o.source[j];const unsigned component=s.swizzle[lane];Source value;
            if(s.bank==PP::Attribute) {
                if(component>=pp.attributes[s.index].components)return UnsupportedPP;
                unsigned a=0;while(a<inputs.attributeCount && inputs.attributes[a]!=s.index)++a;
                if(a==inputs.attributeCount)return InvalidPP;
                value=(inputs.attributeCount>1 || binaryMath(o.opcode))?
                    scalar(physical(scratch+inputs.offsets[a]+component)):scalar(component);
            }else if(s.bank==PP::Temporary) {
                if(component>=pp.temporaries[s.index].components || !(defined[s.index]&(1U<<component)))return UnsupportedPP;
                if(temporaries[s.index][component]==0xffffU)return InvalidPP;
                const bool saved=inputs.aliasMask && o.destination.bank==PP::Temporary && o.destination.index==s.index;
                value=scalar(physical(saved?scratch+inputs.aliasOffset+component:temporaries[s.index][component]));
            }else {
                if(component>=pp.parameters[s.index].components || parameters[s.index][component]==0xffffU)return UnsupportedPP;
                value=scalar(32+parameters[s.index][component]);
            }
            value.negate=s.negate;value.absolute=s.absolute;values[lane][j]=value;
        }
    }
    return Compiled;
}
void initializeColorProgram(Program &output) {
    Builder build;Program &p=build.p;p.temporaryScalars=4;p.uniformCount=4;
    Batch *store;uint32_t *words;
    (void)build.batch(store);(void)build.arithmetic(*store,words);
    for(unsigned lane=0;lane<4;++lane) {
        p.uniforms[lane].component=lane;p.uniforms[lane].minimumPrecision=2;
        // Uniform color needs no intermediate ALU register or feedback pass.
        alu(words+2*lane,2+lane/2,1U<<(lane&1),scalar(32+lane),literal(true),literal(false),true);
    }
    store->dw=0x28005U;p.pseqToDW=0;output=p;
}
enum TargetBlend { Over,Add,ScreenBlend,DstOver,SrcIn,SrcOut,DstIn,DstOut,SrcAtop,DstAtop,XorBlend,
                   ClearBlend,KeepBlend,MultiplyBlend,MultiplyOverBlend,MinBlend,MaxBlend,SubtractBlend,ReverseSubtractBlend };
static Status targetBlend(Program &p,TargetBlend mode,uint32_t alphaChannels,
                          MultiplyAlpha multiplyAlpha=MultiplyProduct,ExtremaAlpha extremaAlpha=ExtremaSame,
                          SubtractAlpha subtractAlpha=SubtractSame) {
    const bool paired=mode==SrcAtop || mode==DstAtop || mode==XorBlend || mode==MultiplyOverBlend;
    if(alphaChannels!=0 && alphaChannels!=7 && alphaChannels!=15)return InvalidPP;
    if(!p.batchCount || !p.aluCount || p.batchCount>MaxBatches || p.aluCount>MaxBatches)return InvalidPP;
    if(p.batchCount==MaxBatches || p.aluCount>MaxBatches-(paired?2U:1U))return ResourceLimit;
    const Batch &last=p.batches[p.batchCount-1];
    if(last.dw!=0x28005U || last.mfuSchedule || last.texture || last.complement ||
       last.aluSchedule!=(((p.aluCount-1)<<2)|1) || p.pseqToDW!=p.batchCount-1)return UnsupportedPP;
    for(unsigned i=0;i<p.batchCount;++i)if(p.batches[i].pseq || (i+1<p.batchCount && p.batches[i].dw))return UnsupportedPP;
    uint32_t packed[8],blend[8],product[8];memcpy(packed,p.alu[p.aluCount-1],sizeof(packed));
    for(unsigned lane=0;lane<4;++lane) {
        uint64_t inst=(uint64_t(packed[2*lane])<<32)|packed[2*lane+1];
        if(((inst>>47)&31)!=2+lane/2 || ((inst>>45)&3)!=(1U<<(lane&1)) ||
           !(inst&(uint64_t(1)<<56)))return UnsupportedPP;
        // The old final store now packs source color into r0/r1. PSEQ then
        // fetches destination into r2/r3, exactly as the pinned Xorg shader.
        inst-=uint64_t(2)<<47;packed[2*lane]=uint32_t(inst>>32);packed[2*lane+1]=uint32_t(inst);
        Source destination={2+lane/2,1,lane&1,1,0};
        Source alpha={1,1,1,0,0},source={lane/2,1,lane&1,0,0};
        if(mode==MinBlend || mode==MaxBlend) {
            if(lane==3 && extremaAlpha==ExtremaSource)
                alu(blend+2*lane,lane/2,1U<<(lane&1),source,literal(true),literal(false),true);
            else if(lane==3 && extremaAlpha==ExtremaDestination) {
                destination.negate=0;
                alu(blend+2*lane,lane/2,1U<<(lane&1),destination,literal(true),literal(false),true);
            }else if(lane==3 && extremaAlpha==ExtremaOver) {
                alu(blend+2*lane,lane/2,1U<<(lane&1),destination,alpha,source,true);
                blend[2*lane+1]|=0x10U<<19;
            }else {
                destination.negate=0;
                alu(blend+2*lane,lane/2,1U<<(lane&1),source,literal(true),destination,true);
                bool maximum=mode==MaxBlend;
                if(lane==3 && extremaAlpha==ExtremaOpposite)maximum=!maximum;
                blend[2*lane]|=maximum?0x80000000U:0x40000000U;
            }
        }else if(mode==SubtractBlend || mode==ReverseSubtractBlend) {
            if(lane==3 && subtractAlpha==SubtractAdd) {
                destination.negate=0;
                alu(blend+2*lane,lane/2,1U<<(lane&1),destination,literal(true),source,true);
            }else if(lane==3 && (subtractAlpha==SubtractSource || subtractAlpha==SubtractDestination)) {
                destination.negate=0;
                alu(blend+2*lane,lane/2,1U<<(lane&1),
                    subtractAlpha==SubtractSource?source:destination,literal(true),literal(false),true);
            }else if(lane==3 && subtractAlpha==SubtractOver) {
                alu(blend+2*lane,lane/2,1U<<(lane&1),destination,alpha,source,true);
                blend[2*lane+1]|=0x10U<<19;
            }else {
                bool reverse=mode==ReverseSubtractBlend;
                if(lane==3 && subtractAlpha==SubtractOpposite)reverse=!reverse;
                Source first=reverse?destination:source,second=reverse?source:destination;
                first.negate=0;second.negate=1;
                alu(blend+2*lane,lane/2,1U<<(lane&1),first,literal(true),second,true);
            }
        }else if(mode==ClearBlend) {
            alu(blend+2*lane,lane/2,1U<<(lane&1),literal(false),literal(true),literal(false),true);
        }else if(mode==KeepBlend || (mode==MultiplyBlend && lane==3 && multiplyAlpha==MultiplyDestinationAlpha)) {
            destination.negate=0;
            alu(blend+2*lane,lane/2,1U<<(lane&1),destination,literal(true),literal(false),true);
        }else if(mode==MultiplyBlend) {
            if(lane==3 && multiplyAlpha==MultiplySourceAlpha)
                alu(blend+2*lane,lane/2,1U<<(lane&1),source,literal(true),literal(false),true);
            else if(lane==3 && multiplyAlpha==MultiplyOverAlpha) {
                alu(blend+2*lane,lane/2,1U<<(lane&1),destination,alpha,source,true);
                blend[2*lane+1]|=0x10U<<19;
            }else {
                destination.negate=0;
                alu(blend+2*lane,lane/2,1U<<(lane&1),source,destination,literal(false),true);
            }
        }else if(paired) {
            destination.negate=0;Source destinationAlpha={3,1,1,0,0};
            // g0..g3 are dead after the source pack and final PSEQ. Keep the
            // first product in FP20, retaining both packed source/destination
            // colors for the second group. No additional texture read occurs.
            Source first=mode==DstAtop?source:destination;first.negate=1;
            alu(product+2*lane,16+lane,3,first,mode==DstAtop?destinationAlpha:alpha,literal(false),false);
            product[2*lane+1]|=0x10U<<19;
            Source value=mode==DstAtop?destination:source;
            if(mode==XorBlend)value.negate=1;
            alu(blend+2*lane,lane/2,1U<<(lane&1),value,
                mode==MultiplyOverBlend?destination:(mode==DstAtop?alpha:destinationAlpha),scalar(16+lane),true);
            if(mode==XorBlend)blend[2*lane+1]|=0x10U<<19;
            // Atop copies exact alpha. Multiply-over either retains Da or
            // adds Sa to the FP20 destination-out product.
            if(lane==3 && mode!=XorBlend) {
                if(mode==MultiplyOverBlend && multiplyAlpha==MultiplyOverAlpha)
                    alu(blend+2*lane,lane/2,1U<<(lane&1),source,literal(true),scalar(16+lane),true);
                else alu(blend+2*lane,lane/2,1U<<(lane&1),
                    mode==SrcAtop || mode==MultiplyOverBlend?destination:source,
                    literal(true),literal(false),true);
            }
        }else if(mode>=DstOver) {
            destination.negate=0;Source destinationAlpha={3,1,1,0,0};
            Source factor=mode==DstIn || mode==DstOut?alpha:destinationAlpha;
            Source value=mode==DstIn || mode==DstOut?destination:source;
            const bool complement=mode==DstOver || mode==SrcOut || mode==DstOut;
            value.negate=complement?1U:0U;
            alu(blend+2*lane,lane/2,1U<<(lane&1),value,factor,mode==DstOver?destination:literal(false),true);
            if(complement)blend[2*lane+1]|=0x10U<<19;
        }else if(mode==Add) {
            destination.negate=0;
            if(alphaChannels&(1U<<lane))alu(blend+2*lane,lane/2,1U<<(lane&1),source,alpha,destination,true);
            else alu(blend+2*lane,lane/2,1U<<(lane&1),destination,literal(true),source,true);
        }else {
            alu(blend+2*lane,lane/2,1U<<(lane&1),destination,mode==ScreenBlend?source:alpha,source,true);
            blend[2*lane+1]|=0x10U<<19; // selected source channel minus one.
            // Grate rD selects unmodified rB.h (source alpha), independently
            // of rB's minus-one flag, and multiplies rC by it.
            if(alphaChannels&(1U<<lane))blend[2*lane+1]|=0x15U;
        }
    }
    // All validation is complete before changing the program.
    memcpy(p.alu[p.aluCount-1],packed,sizeof(packed));p.batches[p.batchCount-1].dw=0;
    Batch b={0x0081000aU,0,0,(p.aluCount<<2)|(paired?2U:1U),0,0x20005U};
    p.batches[p.batchCount++]=b;
    if(paired)memcpy(p.alu[p.aluCount++],product,sizeof(product));
    memcpy(p.alu[p.aluCount++],blend,sizeof(blend));
    // Native blend references use the one-based EXEC containing the DW.
    p.pseqToDW=p.batchCount;return Compiled;
}
Status sourceOver(Program &p) {return targetBlend(p,Over,0);}
Status sourceAlphaOver(Program &p,bool separateAlpha) {return targetBlend(p,Over,separateAlpha?7U:15U);}
Status additive(Program &p,bool sourceAlpha,bool separateAlpha) {
    return targetBlend(p,Add,sourceAlpha?(separateAlpha?7U:15U):0U);
}
Status subtract(Program &p,bool reverse,SubtractAlpha alpha) {
    if(alpha!=SubtractSame && alpha!=SubtractOpposite && alpha!=SubtractAdd &&
       alpha!=SubtractSource && alpha!=SubtractDestination && alpha!=SubtractOver)return InvalidPP;
    return targetBlend(p,reverse?ReverseSubtractBlend:SubtractBlend,0,MultiplyProduct,ExtremaSame,alpha);
}
Status screen(Program &p) {return targetBlend(p,ScreenBlend,0);}
Status clearBlend(Program &p) {return targetBlend(p,ClearBlend,0);}
Status keepDestination(Program &p) {return targetBlend(p,KeepBlend,0);}
Status multiply(Program &p,MultiplyAlpha alpha) {
    if(alpha!=MultiplyProduct && alpha!=MultiplySourceAlpha &&
       alpha!=MultiplyDestinationAlpha && alpha!=MultiplyOverAlpha)return InvalidPP;
    return targetBlend(p,MultiplyBlend,0,alpha);
}
Status multiplyOver(Program &p,bool sourceOverAlpha) {
    return targetBlend(p,MultiplyOverBlend,0,sourceOverAlpha?MultiplyOverAlpha:MultiplyDestinationAlpha);
}
Status extrema(Program &p,bool maximum,ExtremaAlpha alpha) {
    if(alpha!=ExtremaSame && alpha!=ExtremaOpposite && alpha!=ExtremaSource &&
       alpha!=ExtremaDestination && alpha!=ExtremaOver)return InvalidPP;
    return targetBlend(p,maximum?MaxBlend:MinBlend,0,MultiplyProduct,alpha);
}
Status porterDuff(Program &p,PorterDuff mode) {
    switch(mode) {
    case DestinationOver:return targetBlend(p,DstOver,0);
    case SourceIn:return targetBlend(p,SrcIn,0);
    case SourceOut:return targetBlend(p,SrcOut,0);
    case DestinationIn:return targetBlend(p,DstIn,0);
    case DestinationOut:return targetBlend(p,DstOut,0);
    case SourceAtop:return targetBlend(p,SrcAtop,0);
    case DestinationAtop:return targetBlend(p,DstAtop,0);
    case ExclusiveOr:return targetBlend(p,XorBlend,0);
    default:return InvalidPP;
    }
}
static Source blendFactorSource(unsigned factor,unsigned lane,const unsigned constants[8],bool &complement) {
    complement=factor>=0x300 && factor<=0x307 && (factor&1U);
    if(factor<=1)return literal(factor==1);
    if(factor==0x308)return literal(true); // SATURATE's alpha factor is one.
    if(factor>=0x8001 && factor<=0x8004) {
        const unsigned component=factor>=0x8003?3U:lane;
        return scalar(32+constants[component+((factor==0x8002 || factor==0x8004)?4U:0U)]);
    }
    if(factor>=0x300 && factor<=0x307)factor&=~1U;
    Source value={0,1,0,0,0};
    if(factor==0x300){value.reg=lane/2;value.high=lane&1;}
    else if(factor==0x306){value.reg=2+lane/2;value.high=lane&1;}
    else {value.reg=factor==0x302?1U:3U;value.high=1;}
    return value;
}
Status generalBlend(Program &p,const TegraGLDRaster::BlendState &state) {
    namespace R=TegraGLDRaster;
    const R::BlendState owned=state;
    const unsigned equations[2]={owned.equations&0xffffU,owned.equations>>16};
    const unsigned factors[2]={owned.rgbFactors,owned.alphaFactors};
    if(!R::blendEquation(equations[0]) || !R::blendEquation(equations[1]) ||
       !R::blendFactors(factors[0],equations[0]) || !R::blendFactors(factors[1],equations[1]))return InvalidPP;
    if(!p.batchCount || p.batchCount>MaxBatches || !p.aluCount || p.aluCount>MaxBatches ||
       p.uniformCount>MaxUniforms)return InvalidPP;
    const uint32_t colorMask=R::constantComponents(factors[0],equations[0],false)|R::constantComponents(factors[1],equations[1],true);
    unsigned colorCount=0;for(unsigned component=0;component<8;++component)if(colorMask&(1U<<component))++colorCount;
    const bool saturate=(factors[0]&0xffffU)==0x308 && equations[0]!=0x8007 && equations[0]!=0x8008;
    if(p.batchCount>MaxBatches-(saturate?2U:1U) || p.aluCount>MaxBatches-(saturate?4U:2U) ||
       p.uniformCount>MaxUniforms-colorCount)return ResourceLimit;
    const Batch &last=p.batches[p.batchCount-1];
    if(last.dw!=0x28005U || last.mfuSchedule || last.texture || last.complement ||
       last.aluSchedule!=(((p.aluCount-1)<<2)|1) || p.pseqToDW!=p.batchCount-1)return UnsupportedPP;
    for(unsigned i=0;i<p.batchCount;++i)if(p.batches[i].pseq || (i+1<p.batchCount && p.batches[i].dw))return UnsupportedPP;
    uint32_t packed[8],product[8],sum[8],complement[8],minimum[8],constants[8]={};unsigned indices[8]={},rank=0;
    for(unsigned component=0;component<8;++component)if(colorMask&(1U<<component)) {
        uint32_t bits=owned.color[component&3U];
        if((bits&0x7f800000U)==0x7f800000U)return InvalidPP;
        bits=(bits&0x80000000U)?0:(bits>0x3f800000U?0x3f800000U:bits);
        if(component>=4) {
            // This compiler is userspace. Materialize complemented FP20
            // constants here; ISA minus-one is valid only for FX10 operands.
            float value;memcpy(&value,&bits,4);value=1.0f-value;memcpy(&bits,&value,4);
        }
        if(bits<uint32_t(97U<<23))bits=0;
        if(!encodeFP20(bits,constants[component]))return InvalidPP;
        indices[component]=p.uniformCount+rank++;
    }
    memcpy(packed,p.alu[p.aluCount-1],sizeof(packed));
    for(unsigned lane=0;lane<4;++lane) {
        uint64_t inst=(uint64_t(packed[2*lane])<<32)|packed[2*lane+1];
        if(((inst>>47)&31U)!=2+lane/2 || ((inst>>45)&3U)!=(1U<<(lane&1)) ||
           !(inst&(uint64_t(1)<<56)))return UnsupportedPP;
        inst-=uint64_t(2)<<47;packed[2*lane]=uint32_t(inst>>32);packed[2*lane+1]=uint32_t(inst);
        Source source={lane/2,1,lane&1,0,0},destination={2+lane/2,1,lane&1,0,0};
        if(saturate) {
            Source destinationAlpha={3,1,1,1,0},sourceAlpha={1,1,1,0,0};
            // Separate ALU groups avoid dependencies between scalar lanes.
            // All g0..g3 hold the same factor until their own products replace it.
            alu(complement+2*lane,16+lane,3,destinationAlpha,literal(true),literal(true),false);
            alu(minimum+2*lane,16+lane,3,sourceAlpha,literal(true),scalar(16+lane),false);
            minimum[2*lane]|=0x40000000U;
        }
        const unsigned equation=equations[lane==3?1:0],pair=factors[lane==3?1:0];
        if(equation==0x8007 || equation==0x8008) {
            alu(product+2*lane,16+lane,3,literal(false),literal(true),literal(false),false);
            alu(sum+2*lane,lane/2,1U<<(lane&1),source,literal(true),destination,true);
            sum[2*lane]|=equation==0x8007?0x40000000U:0x80000000U;
        }else {
            bool sourceComplement=false,destinationComplement=false;
            Source sf=blendFactorSource(pair&0xffffU,lane,indices,sourceComplement);
            if(saturate && lane<3)sf=scalar(16+lane);
            Source df=blendFactorSource(pair>>16,lane,indices,destinationComplement);
            source.negate=(equation==0x800b)^sourceComplement;
            destination.negate=(equation==0x800a)^destinationComplement;
            alu(product+2*lane,16+lane,3,source,sf,literal(false),false);
            alu(sum+2*lane,lane/2,1U<<(lane&1),destination,df,scalar(16+lane),true);
            // A complemented factor is represented as -(factor-1). Keep
            // its minus-one control on rB and combine the sign on rA.
            if(sourceComplement)product[2*lane+1]|=0x10U<<19;
            if(destinationComplement)sum[2*lane+1]|=0x10U<<19;
        }
    }
    // All bounds and inputs were checked before modifying the program.
    for(unsigned component=0;component<8;++component)if(colorMask&(1U<<component)) {
        Uniform &u=p.uniforms[p.uniformCount++];memset(&u,0,sizeof(u));
        u.component=component&3U;u.minimumPrecision=2;u.constant=1;u.bits=constants[component];
    }
    memcpy(p.alu[p.aluCount-1],packed,sizeof(packed));p.batches[p.batchCount-1].dw=0;
    if(saturate) {
        Batch read={0x0081000aU,0,0,(p.aluCount<<2)|3,0,0};
        p.batches[p.batchCount++]=read;
        memcpy(p.alu[p.aluCount++],complement,sizeof(complement));
        memcpy(p.alu[p.aluCount++],minimum,sizeof(minimum));
        memcpy(p.alu[p.aluCount++],product,sizeof(product));
        Batch store={0,0,0,(p.aluCount<<2)|1,0,0x20005U};
        p.batches[p.batchCount++]=store;memcpy(p.alu[p.aluCount++],sum,sizeof(sum));
    }else {
        Batch read={0x0081000aU,0,0,(p.aluCount<<2)|2,0,0x20005U};
        p.batches[p.batchCount++]=read;
        memcpy(p.alu[p.aluCount++],product,sizeof(product));memcpy(p.alu[p.aluCount++],sum,sizeof(sum));
    }
    p.pseqToDW=p.batchCount;return Compiled;
}
static bool deferredTargetRead(const Program &p) {
    return p.batchCount>=3 && p.batchCount<=MaxBatches && !p.batches[p.batchCount-1].pseq &&
        p.batches[p.batchCount-2].pseq==0x0081000aU;
}
static bool deferredTargetSchedule(const Program &p) {
    const Batch &fetch=p.batches[p.batchCount-2];
    return p.aluCount>=4 && fetch.aluSchedule==(((p.aluCount-4)<<2)|3) &&
        !fetch.mfuSchedule && !fetch.texture && !fetch.complement && !fetch.dw;
}
Status colorMask(Program &p,uint32_t mask) {
    if(mask&~15U)return InvalidPP;
    if(mask==15)return Compiled;
    if(!p.batchCount || !p.aluCount || p.batchCount>MaxBatches || p.aluCount>MaxBatches)return InvalidPP;
    const Batch &last=p.batches[p.batchCount-1];
    const bool deferred=deferredTargetRead(p),targetRead=deferred || last.pseq==0x0081000aU;
    const bool paired=targetRead && !deferred && p.aluCount>=2 && last.aluSchedule==(((p.aluCount-2)<<2)|2);
    if(last.pseq!=(targetRead && !deferred?0x0081000aU:0) || last.dw!=(targetRead?0x20005U:0x28005U) ||
       last.mfuSchedule || last.texture || last.complement ||
       (!paired && last.aluSchedule!=(((p.aluCount-1)<<2)|1)) ||
       p.pseqToDW!=(targetRead?p.batchCount:p.batchCount-1))return UnsupportedPP;
    if(deferred && !deferredTargetSchedule(p))return UnsupportedPP;
    for(unsigned i=0;i+1<p.batchCount;++i)
        if(p.batches[i].pseq!=(deferred && i+2==p.batchCount?0x0081000aU:0) || p.batches[i].dw)return UnsupportedPP;
    uint32_t packed[8],masked[8];memcpy(packed,p.alu[p.aluCount-1],sizeof(packed));
    if(targetRead)memcpy(masked,packed,sizeof(masked));
    else {
        if(p.batchCount==MaxBatches || p.aluCount==MaxBatches)return ResourceLimit;
        for(unsigned lane=0;lane<4;++lane) {
            uint64_t inst=(uint64_t(packed[2*lane])<<32)|packed[2*lane+1];
            if(((inst>>47)&31)!=2+lane/2 || ((inst>>45)&3)!=(1U<<(lane&1)) ||
               !(inst&(uint64_t(1)<<56)))return UnsupportedPP;
            inst-=uint64_t(2)<<47;
            packed[2*lane]=uint32_t(inst>>32);packed[2*lane+1]=uint32_t(inst);
        }
    }
    for(unsigned lane=0;lane<4;++lane)if(!targetRead || !(mask&(1U<<lane))) {
        Source value={(mask&(1U<<lane))?lane/2:2+lane/2,1,lane&1,0,0};
        alu(masked+2*lane,lane/2,1U<<(lane&1),value,literal(true),literal(false),true);
    }
    if(targetRead)memcpy(p.alu[p.aluCount-1],masked,sizeof(masked));
    else {
        memcpy(p.alu[p.aluCount-1],packed,sizeof(packed));p.batches[p.batchCount-1].dw=0;
        Batch read={0x0081000aU,0,0,(p.aluCount<<2)|1,0,0x20005U};
        p.batches[p.batchCount++]=read;memcpy(p.alu[p.aluCount++],masked,sizeof(masked));
        p.pseqToDW=p.batchCount;
    }
    return Compiled;
}
Status opaqueAlpha(Program &p) {
    if(!p.batchCount || p.batchCount>MaxBatches || !p.aluCount || p.aluCount>MaxBatches)return InvalidPP;
    const Batch &last=p.batches[p.batchCount-1];
    const bool deferred=deferredTargetRead(p),targetRead=deferred || last.pseq==0x0081000aU;
    const unsigned count=last.aluSchedule&3U;
    if((count!=1 && !(targetRead && !deferred && count==2)) || count>p.aluCount ||
       last.aluSchedule!=(((p.aluCount-count)<<2)|count) || last.mfuSchedule || last.texture || last.complement ||
       last.dw!=(targetRead?0x20005U:0x28005U) ||
       last.pseq!=(targetRead && !deferred?0x0081000aU:0) ||
       p.pseqToDW!=(targetRead?p.batchCount:p.batchCount-1))return UnsupportedPP;
    if(deferred && !deferredTargetSchedule(p))return UnsupportedPP;
    for(unsigned i=0;i+1<p.batchCount;++i)
        if(p.batches[i].pseq!=(deferred && i+2==p.batchCount?0x0081000aU:0) || p.batches[i].dw)return UnsupportedPP;
    const uint64_t current=(uint64_t(p.alu[p.aluCount-1][6])<<32)|p.alu[p.aluCount-1][7];
    const unsigned destination=targetRead?1U:3U;
    if(((current>>47)&31U)!=destination || ((current>>45)&3U)!=2U ||
       !(current&(uint64_t(1)<<56)))return UnsupportedPP;
    // The original source pack, including Sa used by RGB blending, survives.
    // Only the alpha scalar of the last output group becomes exact one.
    uint32_t replacement[2];
    alu(replacement,destination,2,literal(true),literal(true),literal(false),true);
    memcpy(p.alu[p.aluCount-1]+6,replacement,sizeof(replacement));return Compiled;
}
static bool identity(const PP::Operand &s) {
    return !s.negate && !s.absolute && s.swizzle[0]==0 && s.swizzle[1]==1 && s.swizzle[2]==2 && s.swizzle[3]==3;
}
static Source packedScalar(unsigned base,unsigned component) {
    Source s={base+component/2,1,component&1U,0,0};return s;
}
static bool temporarySource(const PP::Operand &source,const PP::Operation &producer) {
    return source.bank==PP::Temporary && source.index==producer.destination.index;
}
static bool scalarTemporarySource(const PP::Operand &source,const PP::Operation &producer,unsigned component) {
    return temporarySource(source,producer) && !source.negate && !source.absolute &&
        source.swizzle[0]==component && source.swizzle[1]==component &&
        source.swizzle[2]==component && source.swizzle[3]==component;
}
static bool maskedColorProgram(const PP::Program &pp,const uint16_t *samplers,Builder &build) {
    const bool invertMask=pp.operationCount==7;
    if(pp.operationCount!=6 && !invertMask)return false;
    // The native compositor loads both textures first. The compiler can also
    // tint the color before loading the mask when the samples are inlined,
    // or compute the mask complement before tinting when both samples lead.
    const bool tintFirst=pp.operations[1].opcode==PP::Multiply;
    const bool invertBeforeTint=invertMask && pp.operations[2].opcode==PP::Subtract;
    const PP::Operation &color=pp.operations[0],&mask=pp.operations[tintFirst?2:1];
    const PP::Operation &tint=pp.operations[tintFirst?1:invertBeforeTint?3:2];
    const PP::Operation &invert=pp.operations[invertBeforeTint?2:3];
    const unsigned publishIndex=pp.operationCount-2;
    const PP::Operation &apply=pp.operations[publishIndex-1];
    const PP::Operation &publish=pp.operations[publishIndex],&end=pp.operations[publishIndex+1];
    if(color.opcode!=PP::Texture || mask.opcode!=PP::Texture || tint.opcode!=PP::Multiply ||
       (invertMask && invert.opcode!=PP::Subtract) ||
       apply.opcode!=PP::Multiply || (publish.opcode!=PP::Convert && publish.opcode!=PP::Move) ||
       end.opcode!=PP::Return || end.precision || end.raw[1])return false;
    unsigned previous=0;
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        const uint32_t known=7U|0x38U|0x3fc0U|0x4000U|(7U<<19);
        if(((o.raw[0]>>3)&7)!=previous || bool(o.raw[0]&0x4000U)!=(i==0) ||
           (o.raw[0]&~known)!=(o.opcode==PP::Texture?0x28000U:0))return false;
        previous=o.raw[0]&7;
        if(i>publishIndex)break;
        const PP::Operand &d=o.destination;
        const unsigned components=invertMask && &o==&invert?1U:4U;
        if(o.type!=PP::Float || o.precision!=(i<publishIndex?3U:2U) || o.components!=components ||
           o.raw[1]!=(1U|((components-1)<<4)) || !PP::operationTypes(pp,o) ||
           d.components!=components || !identity(d) || d.writeMask!=((1U<<components)-1) ||
           d.bank!=(i<publishIndex?PP::Temporary:PP::Output) ||
           (i<publishIndex && pp.temporaries[d.index].components!=components))return false;
    }
    const PP::Operation *textures[2]={&color,&mask};
    for(unsigned i=0;i<2;++i) {
        const PP::Operation &tex=*textures[i];
        const PP::Operand &uv=tex.source[0],&sampler=tex.source[1];
        if(!interpolatedCoordinates(uv) || pp.attributes[uv.index].components!=2 ||
           sampler.bank!=PP::Parameter || samplers[sampler.index]==0xffffU ||
           sampler.components!=1 || sampler.negate || sampler.absolute || sampler.swizzle[0] ||
           tex.textureConfig[0]!=(3U|(uint32_t(pp.parameters[sampler.index].index)<<8)) ||
           tex.textureConfig[1])return false;
    }
    const PP::Operand &varying=tint.source[0],&alpha=apply.source[1];
    if(varying.bank!=PP::Attribute || !identity(varying) || pp.attributes[varying.index].components!=4 ||
       pp.attributes[varying.index].precision!=3 || !temporarySource(tint.source[1],color) ||
       !identity(tint.source[1]) || !temporarySource(apply.source[0],tint) ||
       !identity(apply.source[0]) || !scalarTemporarySource(alpha,invertMask?invert:mask,invertMask?0U:3U) ||
       !temporarySource(publish.source[0],apply) || !identity(publish.source[0]) ||
       (!tintFirst && mask.destination.index==color.destination.index) ||
       mask.destination.index==tint.destination.index)
        return false;
    if(invertMask) {
        const PP::Operand &one=invert.source[0];
        if(one.bank!=PP::Parameter || one.negate || one.absolute || !scalarTemporarySource(invert.source[1],mask,3))
            return false;
        const PP::Binding &constant=pp.parameters[one.index];
        if(!constant.constant || pp.constants[constant.index][one.swizzle[0]]!=0x3f800000U)return false;
    }

    // Interpolate the lowp tint into r2/r3. Both TEX stages replace only
    // their own UV pair (r0/r1), leaving the tint or tinted color intact.
    // Preserve the signed tint product until applying the mask. The mask's
    // alpha stays in r1.h until the last lane consumes it.
    (void)build.interpolate(varying.index,4,true);
    Batch *stage;uint32_t *words;
    for(unsigned i=0;i<2;++i) {
        const PP::Operation &tex=*textures[i];
        (void)build.interpolate(tex.source[0].index,2);
        (void)build.batch(stage);(void)build.arithmetic(*stage,words);
        stage->texture=0x400U|samplers[tex.source[1].index];
        if(i && invertMask) {
            // Use a complete packed row update, with only alpha live after
            // this packet. Preserve tinted color in the other two rows.
            for(unsigned lane=0;lane<3;++lane)
                alu(words+2*lane,lane/2,1U<<(lane&1),literal(false),literal(true),literal(false),true);
            Source alpha=packedScalar(0,3);alpha.negate=1;
            alu(words+6,1,2,alpha,literal(true),literal(true),true);
            (void)build.batch(stage);(void)build.arithmetic(*stage,words);
        }
        for(unsigned lane=0;lane<4;++lane)
            alu(words+2*lane,(i?0U:2U)+lane/2,1U<<(lane&1),packedScalar(2,lane),
                packedScalar(0,i?3U:lane),literal(false),i!=0);
    }
    (void)build.batch(stage);(void)build.arithmetic(*stage,words);
    for(unsigned lane=0;lane<4;++lane)
        alu(words+2*lane,2+lane/2,1U<<(lane&1),packedScalar(0,lane),literal(true),literal(false),true);
    stage->dw=0x28005U;build.p.pseqToDW=build.p.batchCount-1;
    build.p.temporaryScalars=4;return true;
}
static bool uniformSource(const PP::Program &pp,const Program &p,const PP::Operand &s,unsigned lane,Source &value) {
    const PP::Binding &b=pp.parameters[s.index];unsigned index=0;
    while(index<p.uniformCount && (p.uniforms[index].index!=b.index ||
          p.uniforms[index].component!=s.swizzle[lane] || bool(p.uniforms[index].constant&Constant)!=b.constant))++index;
    if(index==p.uniformCount)return false;
    value=scalar(32+index);value.negate=s.negate;value.absolute=s.absolute;return true;
}
static bool uniformTextureFill(const PP::Program &pp,const PP::Operation &tex,const PP::Operation &fill) {
    return (fill.opcode==PP::Move || fill.opcode==PP::Convert) && fill.type==PP::Float &&
        fill.components==4 && fill.destination.bank==PP::Temporary &&
        fill.destination.index==tex.destination.index &&
        fill.destination.writeMask==(15U^tex.destination.writeMask) && !fill.saturate &&
        fill.source[0].bank==PP::Parameter && pp.parameters[fill.source[0].index].type==PP::Float;
}
// Lower the checked color/TEX/color-modulation PP forms without working
// values that outlive an ALU invocation. The first pack holds sampled color
// in the pixel packet's r0/r1, so a later partial MFU can fill r2/r3 safely.
// This is an instruction selection optimization over decoded PP operands;
// it does not depend on GLSL names, uniform values, or a particular client.
static bool packedColorProgram(const PP::Program &pp,const Program &checked,Program &output) {
    if(pp.operationCount<2 || pp.operationCount>5 || pp.operations[pp.operationCount-1].opcode!=PP::Return)return false;
    const PP::Operation &publish=pp.operations[pp.operationCount-2];
    if((publish.opcode!=PP::Move && publish.opcode!=PP::Convert) || publish.destination.bank!=PP::Output ||
       publish.destination.index || publish.destination.writeMask!=15 || publish.components!=4 || publish.saturate)return false;
    Builder build;Program &p=build.p;p.temporaryScalars=4;
    p.uniformCount=checked.uniformCount;p.samplerCount=checked.samplerCount;p.attributeCount=checked.attributeCount;
    memcpy(p.uniforms,checked.uniforms,sizeof(p.uniforms));memcpy(p.samplers,checked.samplers,sizeof(p.samplers));
    memcpy(p.attributes,checked.attributes,sizeof(p.attributes));
    Batch *stage;uint32_t *words;bool modulated=false;Source modulation[4];
    if(pp.operationCount==2) {
        const PP::Operand &s=publish.source[0];
        if(s.bank==PP::Parameter) {
            (void)build.batch(stage);(void)build.arithmetic(*stage,words);
            for(unsigned lane=0;lane<4;++lane) {
                unsigned index=0;const PP::Binding &b=pp.parameters[s.index];
                while(index<p.uniformCount && (p.uniforms[index].index!=b.index ||
                      p.uniforms[index].component!=s.swizzle[lane] || bool(p.uniforms[index].constant&Constant)!=b.constant))++index;
                if(index==p.uniformCount)return false;
                Source value=scalar(32+index);value.negate=s.negate;value.absolute=s.absolute;
                alu(words+2*lane,2+lane/2,1U<<(lane&1),value,literal(true),literal(false),true);
            }
            stage->dw=0x28005U;p.pseqToDW=0;output=p;return true;
        }
        if(s.bank!=PP::Attribute || pp.attributes[s.index].components!=4)return false;
        (void)build.interpolate(s.index,4);(void)build.batch(stage);(void)build.arithmetic(*stage,words);
        for(unsigned lane=0;lane<4;++lane) {
            Source value=scalar(s.swizzle[lane]);value.negate=s.negate;value.absolute=s.absolute;
            // The row destinations below must not destroy a later swizzled
            // FP20 input; the native color form uses the identity mapping.
            if(s.swizzle[lane]!=lane)return false;
            alu(words+2*lane,lane/2,1U<<(lane&1),value,literal(true),literal(false),true);
        }
    }else {
        const PP::Operation &tex=pp.operations[0];const PP::Operand &uv=tex.source[0],&sampler=tex.source[1];
        if(tex.opcode!=PP::Texture || tex.destination.bank!=PP::Temporary ||
           uv.bank!=PP::Attribute || !interpolatedCoordinates(uv) || sampler.bank!=PP::Parameter ||
           publish.source[0].bank!=PP::Temporary)return false;
        const PP::Operand *sample=&publish.source[0],*color=0;
        const PP::Operation *fill=0,*multiply=0;
        if(pp.operationCount==4) {
            if(uniformTextureFill(pp,tex,pp.operations[1]) &&
               publish.source[0].index==tex.destination.index && identity(publish.source[0]))fill=&pp.operations[1];
            else multiply=&pp.operations[1];
        }else if(pp.operationCount==5) {
            // Native opaque-RGB modulation keeps the separate Alpha fill
            // before multiplying the completed color by its varying tint.
            if(!uniformTextureFill(pp,tex,pp.operations[1]))return false;
            fill=&pp.operations[1];multiply=&pp.operations[2];
        }
        if(multiply) {
            const PP::Operation &mul=*multiply;
            if((tex.destination.writeMask!=15 && !fill) || mul.opcode!=PP::Multiply || mul.components!=4 || mul.destination.bank!=PP::Temporary ||
               mul.destination.writeMask!=15 || mul.saturate || publish.source[0].index!=mul.destination.index ||
               !identity(publish.source[0]))return false;
            for(unsigned i=0;i<2;++i)if((mul.source[i].bank==PP::Attribute || mul.source[i].bank==PP::Parameter) &&
                mul.source[1-i].bank==PP::Temporary) {color=&mul.source[i];sample=&mul.source[1-i];}
            if(!color)return false;
            if(color->bank==PP::Attribute) {
                if(!identity(*color) || pp.attributes[color->index].components!=4 ||
                   pp.attributes[color->index].precision!=3 || color->index==uv.index)return false;
                for(unsigned lane=0;lane<4;++lane)modulation[lane]=packedScalar(2,lane);
            }else {
                if(pp.parameters[color->index].type!=PP::Float)return false;
                for(unsigned lane=0;lane<4;++lane)
                    if(!uniformSource(pp,p,*color,lane,modulation[lane]))return false;
            }
            modulated=true;
        }
        if(tex.destination.writeMask!=15 && !fill)return false;
        if(sample->index!=tex.destination.index || (color && sample->negate) ||
           (fill && color && !identity(*sample)))return false;
        unsigned unit=0;while(unit<p.samplerCount && p.samplers[unit].index!=pp.parameters[sampler.index].index)++unit;
        if(unit==p.samplerCount)return false;
        (void)build.interpolate(uv.index,pp.attributes[uv.index].components);
        (void)build.batch(stage);stage->texture=0x420U|unit;(void)build.arithmetic(*stage,words);
        for(unsigned lane=0;lane<4;++lane) {
            Source value;
            if(fill && (fill->destination.writeMask&(1U<<lane))) {
                // The native RGB texture form supplies Alpha separately.
                // Pack the requested uniform lanes directly with the sampled
                // lanes; no invocation-local GPR crosses an EXEC boundary.
                if(!uniformSource(pp,p,fill->source[0],lane,value))return false;
            }else {
                value=packedScalar(2,sample->swizzle[lane]);value.negate=sample->negate;value.absolute=sample->absolute;
            }
            alu(words+2*lane,lane/2,1U<<(lane&1),value,literal(true),literal(false),true);
        }
        if(color && color->bank==PP::Attribute)(void)build.interpolate(color->index,4,true);
    }
    (void)build.batch(stage);(void)build.arithmetic(*stage,words);
    for(unsigned lane=0;lane<4;++lane)
        alu(words+2*lane,2+lane/2,1U<<(lane&1),packedScalar(0,lane),
            modulated?modulation[lane]:literal(true),literal(false),true);
    stage->dw=0x28005U;p.pseqToDW=p.batchCount-1;output=p;return true;
}
Status compileGLES2(const void *bytes,size_t length,Program &output) {
    PP::Program pp;const PP::Status decoded=PP::decode(bytes,length,pp);
    if(decoded!=PP::Decoded)return decoded==PP::InvalidStream?InvalidPP:UnsupportedPP;
    if(PP::lowerPackedMoves(pp)!=PP::Decoded)return UnsupportedPP;
    if(PP::lowerControlFlow(pp)!=PP::Decoded)return UnsupportedPP;
    if(pp.stage!=0x8b30U || pp.header[7])return UnsupportedPP;
    for(unsigned i=1;i<=3;++i)if(pp.header[i])return UnsupportedPP;
    if(pp.attributeCount>MaxAttributes || pp.parameterCount>PP::MaxBindings ||
       pp.outputCount>1)return ResourceLimit;
    if(pp.outputCount && (!floating(pp.outputs[0],0x400U) || pp.outputs[0].index ||
       pp.outputs[0].components!=4))return UnsupportedPP;
    Builder build;Program &p=build.p;p.attributeCount=pp.attributeCount;
    uint16_t temporaries[PP::MaxBindings][4],parameters[PP::MaxBindings][4],samplers[PP::MaxBindings],scratch[PP::MaxOperations];
    memset(parameters,0xff,sizeof(parameters));memset(samplers,0xff,sizeof(samplers));
    for(unsigned i=0;i<pp.temporaryCount;++i) {
        const PP::Binding &b=pp.temporaries[i];
        if(!floating(b,0) && !booleanBinding(b,0))return UnsupportedPP;
    }
    const unsigned color=0;
    for(unsigned i=0;i<pp.attributeCount;++i) {
        // QuartzCore declares its texture coordinates F32. Interpolation uses
        // the Tegra FP20 row; this does not enable F32 fragment arithmetic.
        // Full native GLE linking uses texcoord input7 (1c00); direct ShLink
        // retains generic input9 (2400). Both address the same varying index.
        const PP::Binding &b=pp.attributes[i];
        if((!floating(b,0x2400U,true) && !floating(b,0x1c00U,true)) || b.index>=8)return UnsupportedPP;
        Attribute &a=p.attributes[i];a.index=b.index;a.components=b.components;
        a.minimumPrecision=b.precision;a.tram=i;
        for(unsigned j=0;j<i;++j)if(p.attributes[j].index==a.index)return InvalidPP;
    }
    // Only the canonical fragment header pair observed in the native linked
    // PP fixtures is accepted. Do not discard arbitrary header token fields.
    uint32_t attributeMask=0;
    for(unsigned i=0;i<p.attributeCount;++i)attributeMask|=1U<<p.attributes[i].index;
    if(pp.header[4]!=attributeMask || pp.header[5]!=attributeMask)return UnsupportedPP;
    // Only consumed components need a physical constant register. Preserve
    // original external indices/components in each owned binding; sparse
    // source swizzles must not turn into contiguous CPU vector reads.
    uint8_t usedParameters[PP::MaxBindings]={0};
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        for(unsigned j=0;j<o.sourceCount;++j)if(o.source[j].bank==PP::Parameter) {
            const PP::Operand &s=o.source[j];
            const unsigned mask=PP::sourceReadMask(o,j);
            for(unsigned lane=0;lane<4;++lane)if(mask&(1U<<lane))
                usedParameters[s.index]|=uint8_t(1U<<s.swizzle[lane]);
        }
    }
    for(unsigned i=0;i<pp.parameterCount;++i) {
        const PP::Binding &b=pp.parameters[i];
        if(b.raw[0]==0x213U && (b.raw[1]&~0x3fffU)==0x1c000U) {
            if(usedParameters[i]&~1U)return UnsupportedPP;
            if(!usedParameters[i])continue;
            if(p.samplerCount==MaxSamplers)return ResourceLimit;
            samplers[i]=uint16_t(p.samplerCount);Sampler &s=p.samplers[p.samplerCount];
            s.index=b.index;s.unit=p.samplerCount++;continue;
        }
        if(!floating(b,b.constant?0x1400U:0x200U) &&
           !booleanBinding(b,b.constant?0x1400U:0x200U))return UnsupportedPP;
        if(b.constant && b.index>=pp.constantCount)return InvalidPP;
        if(usedParameters[i]&~((1U<<b.components)-1))return UnsupportedPP;
        for(unsigned lane=0;lane<b.components;++lane)if(usedParameters[i]&(1U<<lane)) {
            if(p.uniformCount==MaxUniforms)return ResourceLimit;
            parameters[i][lane]=uint16_t(p.uniformCount);
            Uniform &u=p.uniforms[p.uniformCount++];u.index=b.index;u.component=lane;
            u.minimumPrecision=b.precision;u.constant=(b.constant?Constant:0U)|(b.type==PP::Boolean?Boolean:0U);
            if(b.constant) {
                if(b.type==PP::Boolean)u.bits=pp.constants[b.index][lane]?BooleanOne:0U;
                else if(!encodeFP20(pp.constants[b.index][lane],u.bits))return UnsupportedPP;
            }
        }
    }
    if(maskedColorProgram(pp,samplers,build)) {output=p;return Compiled;}
    unsigned allocated=4;uint8_t defined[PP::MaxBindings]={0};
    const Status allocation=allocateTemporaries(pp,temporaries,scratch,allocated);
    if(allocation!=Compiled)return allocation;
    p.temporaryScalars=allocated;
    unsigned previous=0;uint8_t written=0;bool unconditionalKill=false,partialTexture=false;
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        const unsigned coordinateScratch=scratch[i];
        if(((o.raw[0]>>3)&7)!=previous || bool(o.raw[0]&0x4000U)!=(i==0))return InvalidPP;
        previous=o.raw[0]&7;
        const uint32_t extras=o.opcode==PP::Texture?0x28000U:0;
        const uint32_t known=7U|0x38U|0x3fc0U|0x4000U|(7U<<19);
        if((o.raw[0]&~known)!=extras)return UnsupportedPP;
        if(o.opcode==PP::Return) {if(o.precision || o.raw[1])return UnsupportedPP;continue;}
        if(o.opcode==PP::GuardedKill) {
            if(o.precision || o.raw[1]!=(o.sourceCount==2?1U:0U) || !PP::operationTypes(pp,o))return UnsupportedPP;
            const ArithmeticInputs inputs=arithmeticInputs(pp,o);
            if(inputs.attributeCount && !build.interpolate(inputs.attributes[0],
                pp.attributes[inputs.attributes[0]].components))return ResourceLimit;
            Source values[4][3];
            const Status status=arithmeticSources(pp,o,inputs,coordinateScratch,temporaries,parameters,
                defined,o.sourceCount==2?15U:1U,values);
            if(status!=Compiled)return status;
            if(o.sourceCount==1) {
                Batch *discard;uint32_t *words;
                if(!build.batch(discard) || !build.arithmetic(*discard,words))return ResourceLimit;
                alu(words,76,3,values[0][0],literal(true),literal(false),false);
            }else for(unsigned lane=0;lane<4;++lane) {
                Batch *sign,*discard;uint32_t *classified,*words;
                if(!build.batch(sign) || !build.arithmetic(*sign,classified) ||
                   !build.batch(discard) || !build.arithmetic(*discard,words))return ResourceLimit;
                const unsigned flag=physical(coordinateScratch);
                alu(classified,flag,3,values[lane][1],literal(true),literal(false),false);
                classified[0]|=0xc0000000U; // negative source -> exact1, otherwise0
                alu(words,76,3,scalar(flag),values[0][0],literal(false),false);
            }
            continue;
        }
        if(o.opcode==PP::Kill) {
            // KIL has no numeric result/type/precision or destination token.
            // The parser may mark the source form in bit0 of word1.
            if(o.precision || (o.raw[1]&~1U) || !PP::operationTypes(pp,o))return UnsupportedPP;
            Source values[4][3];
            if(o.sourceCount) {
                const ArithmeticInputs inputs=arithmeticInputs(pp,o);
                if(inputs.attributeCount && !build.interpolate(inputs.attributes[0],
                    pp.attributes[inputs.attributes[0]].components))return ResourceLimit;
                const Status status=arithmeticSources(pp,o,inputs,0,temporaries,parameters,defined,15,values);
                if(status!=Compiled)return status;
            }else unconditionalKill=true;
            Batch *discard;uint32_t *words;
            if(!build.batch(discard) || !build.arithmetic(*discard,words))return ResourceLimit;
            const unsigned count=o.sourceCount?4U:1U;
            for(unsigned lane=0;lane<count;++lane) {
                Source input=o.sourceCount?values[lane][0]:literal(true);
                if(!o.sourceCount)input.negate=1;
                // A negative component selects1 into the sticky KILL76
                // register; later zero writes cannot resurrect a fragment.
                alu(words+2*lane,76,3,input,literal(true),literal(false),false);
                words[2*lane]|=0xc0000000U;
            }
            continue;
        }
        const bool booleanOperation=o.type==PP::Boolean;
        if(!PP::operationTypes(pp,o) || o.precision<(booleanOperation?1U:2U) || o.precision>3 ||
           o.raw[1]!=(1U|((uint32_t(o.components)-1)<<4)|(uint32_t(o.type)<<6)|(o.saturate?0x800U:0)))return UnsupportedPP;
        const bool floatComparison=PP::comparison(o.opcode) && !booleanOperation;
        bool floatToBoolean=false;
        if(o.opcode==PP::Convert && booleanOperation) {
            const PP::Operand &s=o.source[0];
            const PP::Binding &b=s.bank==PP::Attribute?pp.attributes[s.index]:
                s.bank==PP::Temporary?pp.temporaries[s.index]:pp.parameters[s.index];
            floatToBoolean=b.type==PP::Float;
        }
        const PP::Operand &d=o.destination;
        const PP::Binding &binding=d.bank==PP::Output?pp.outputs[d.index]:pp.temporaries[d.index];
        if(!d.writeMask || d.components!=o.components ||
           (d.writeMask&~((1U<<d.components)-1)) ||
           (d.writeMask&~((1U<<binding.components)-1)))return UnsupportedPP;
        for(unsigned lane=0;lane<4;++lane)if(d.swizzle[lane]!=lane)return UnsupportedPP;
        unsigned destination[4];
        for(unsigned lane=0;lane<4;++lane) {
            destination[lane]=d.bank==PP::Output?color+lane:temporaries[d.index][lane];
            if((d.writeMask&(1U<<lane)) && destination[lane]==0xffffU)return InvalidPP;
        }
        if(o.opcode==PP::Texture) {
            const PP::Operand &uv=o.source[0],&sampler=o.source[1];
            if(o.components!=4 || o.saturate ||
               sampler.bank!=PP::Parameter || samplers[sampler.index]==0xffffU ||
               sampler.components!=1 || sampler.negate || sampler.absolute || sampler.swizzle[0] ||
               o.textureConfig[0]!=(3U|(uint32_t(pp.parameters[sampler.index].index)<<8)) ||
               o.textureConfig[1])return UnsupportedPP;
            partialTexture|=d.writeMask!=15;
            // Coordinates below use the same scalar mapping as arithmetic.
            if(uv.bank==PP::Attribute) {
                if(!build.interpolate(uv.index,pp.attributes[uv.index].components))return ResourceLimit;
            }
            Source coordinate[2];
            for(unsigned lane=0;lane<2;++lane) {
                const unsigned component=uv.swizzle[lane];Source s;
                if(uv.bank==PP::Attribute) {
                    if(component>=pp.attributes[uv.index].components)return UnsupportedPP;s=scalar(component);
                } else if(uv.bank==PP::Temporary) {
                    if(component>=pp.temporaries[uv.index].components || !(defined[uv.index]&(1U<<component)))return UnsupportedPP;
                    if(temporaries[uv.index][component]==0xffffU)return InvalidPP;
                    s=scalar(physical(temporaries[uv.index][component]));
                } else {
                    if(component>=pp.parameters[uv.index].components || parameters[uv.index][component]==0xffffU)return UnsupportedPP;
                    s=scalar(32+parameters[uv.index][component]);
                }
                s.negate=uv.negate;s.absolute=uv.absolute;
                coordinate[lane]=s;
            }
            if(!interpolatedCoordinates(uv)) {
                const bool snapshot=textureScratch(o)!=0;
                Batch *coordinates;uint32_t *words;
                if(!build.batch(coordinates) || !build.arithmetic(*coordinates,words))return ResourceLimit;
                for(unsigned lane=0;lane<2;++lane)
                    alu(words+2*lane,snapshot?physical(coordinateScratch+lane):lane,3,
                        coordinate[lane],literal(true),literal(false),false);
                if(snapshot) {
                    // A direct yx copy would destroy its second input.
                    Batch *fetch;uint32_t *moved;
                    if(!build.batch(fetch) || !build.arithmetic(*fetch,moved))return ResourceLimit;
                    for(unsigned lane=0;lane<2;++lane)
                        alu(moved+2*lane,lane,3,scalar(physical(coordinateScratch+lane)),literal(true),literal(false),false);
                }
            }
            Batch *texture;uint32_t *converted;
            if(!build.batch(texture) || !build.arithmetic(*texture,converted))return ResourceLimit;
            texture->texture=0x420U|samplers[sampler.index];
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                Source s=scalar(2+lane/2);s.fixed=1;s.high=lane&1;
                alu(converted+2*lane,physical(destination[lane]),3,s,literal(true),literal(false),false);
            }
        } else {
            if(o.opcode!=PP::Move && o.opcode!=PP::Convert && o.opcode!=PP::Add &&
               o.opcode!=PP::Subtract && o.opcode!=PP::Multiply && o.opcode!=PP::MultiplyAdd &&
               o.opcode!=PP::Minimum && o.opcode!=PP::Maximum &&
               o.opcode!=PP::Dot && o.opcode!=PP::Dot3 && o.opcode!=PP::Dot4 &&
               o.opcode!=PP::HomogeneousDot && o.opcode!=PP::Cross && o.opcode!=PP::Interpolate &&
               o.opcode!=PP::Clamp && o.opcode!=PP::Compare && o.opcode!=PP::SelectValue && o.opcode!=PP::Reciprocal &&
               o.opcode!=PP::SquareRoot && o.opcode!=PP::ReciprocalSquareRoot &&
               o.opcode!=PP::AbsoluteValue && o.opcode!=PP::Fraction && o.opcode!=PP::Floor &&
               o.opcode!=PP::Ceiling && o.opcode!=PP::Log2 && o.opcode!=PP::Exp2 &&
               o.opcode!=PP::Sign && o.opcode!=PP::Power && o.opcode!=PP::Divide &&
               o.opcode!=PP::LogicalNot && o.opcode!=PP::LogicalAnd && o.opcode!=PP::LogicalOr &&
               o.opcode!=PP::LogicalXor && !PP::comparison(o.opcode) &&
               o.opcode!=PP::Any && o.opcode!=PP::All)return UnsupportedPP;
            const ArithmeticInputs inputs=arithmeticInputs(pp,o);
            for(unsigned a=0;a<inputs.attributeCount;++a) {
                const unsigned attribute=inputs.attributes[a],components=pp.attributes[attribute].components;
                if(!build.interpolate(attribute,components))return ResourceLimit;
                if(inputs.attributeCount>1 || binaryMath(o.opcode)) {
                    Batch *saved;uint32_t *copied;
                    if(!build.batch(saved) || !build.arithmetic(*saved,copied))return ResourceLimit;
                    for(unsigned lane=0;lane<components;++lane)
                        alu(copied+2*lane,physical(coordinateScratch+inputs.offsets[a]+lane),3,
                            scalar(lane),literal(true),literal(false),false);
                }
            }
            if(inputs.aliasMask) {
                const unsigned components=pp.temporaries[d.index].components;
                if((inputs.aliasMask&~((1U<<components)-1)) ||
                   (inputs.aliasMask&~defined[d.index]))return UnsupportedPP;
                Batch *saved;uint32_t *copied;
                if(!build.batch(saved) || !build.arithmetic(*saved,copied))return ResourceLimit;
                for(unsigned lane=0;lane<components;++lane)if(inputs.aliasMask&(1U<<lane))
                    alu(copied+2*lane,physical(coordinateScratch+inputs.aliasOffset+lane),3,
                        scalar(physical(temporaries[d.index][lane])),literal(true),literal(false),false);
            }
            const unsigned dot=PP::dotWidth(o),reduction=PP::reductionWidth(o);
            unsigned readMask=0;
            for(unsigned j=0;j<o.sourceCount;++j)readMask|=PP::sourceReadMask(o,j);
            Source values[4][3];
            const Status sources=arithmeticSources(pp,o,inputs,coordinateScratch,temporaries,parameters,defined,readMask,values);
            if(sources!=Compiled)return sources;
            const unsigned math=mathOpcode(o.opcode);
            if(floatComparison) {
                Batch *compare;uint32_t *classified;
                if(!build.batch(compare) || !build.arithmetic(*compare,classified))return ResourceLimit;
                const bool reverse=o.opcode==PP::LessThan || o.opcode==PP::LessEqual;
                const unsigned condition=(o.opcode==PP::Equal || o.opcode==PP::NotEqual)?1U:
                    (o.opcode==PP::GreaterEqual || o.opcode==PP::LessEqual)?3U:2U;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source negative=values[lane][reverse?0:1];negative.negate^=1U;
                    alu(classified+2*lane,physical(destination[lane]),3,
                        values[lane][reverse?1:0],literal(true),negative,false);
                    // Classify the ALU difference in this instruction. Do
                    // not round/store a difference to FP20 before testing it.
                    // The only published intermediate is exact Boolean0/1.
                    classified[2*lane]|=condition<<22;
                }
                if(o.opcode==PP::NotEqual) {
                    Batch *invert;uint32_t *truth;
                    if(!build.batch(invert) || !build.arithmetic(*invert,truth))return ResourceLimit;
                    for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                        Source negative=scalar(physical(destination[lane]));negative.negate=1;
                        alu(truth+2*lane,physical(destination[lane]),3,
                            negative,literal(true),literal(true),false);
                    }
                }
            }else if(floatToBoolean) {
                Batch *zero,*truth;uint32_t *classified,*converted;
                if(!build.batch(zero) || !build.arithmetic(*zero,classified) ||
                   !build.batch(truth) || !build.arithmetic(*truth,converted))return ResourceLimit;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    alu(classified+2*lane,physical(destination[lane]),3,
                        values[lane][0],literal(true),literal(false),false);
                    // ALU_CC_ZERO1 tests the modified value before publishing
                    // an exact truth value. x==0 becomes1; x!=0 becomes0.
                    // Exceptional-value behaviour follows the hardware ALU;
                    // no native VM NaN/denormal equivalence is assumed.
                    classified[2*lane]|=1U<<22; // instruction bits54..55=1
                    Source negative=scalar(physical(destination[lane]));negative.negate=1;
                    alu(converted+2*lane,physical(destination[lane]),3,
                        negative,literal(true),literal(true),false);
                }
            }else if(reduction) {
                unsigned first=0;while(!(d.writeMask&(1U<<first)))++first;
                const unsigned accumulator=physical(destination[first]);
                Batch *initial;uint32_t *loaded;
                if(!build.batch(initial) || !build.arithmetic(*initial,loaded))return ResourceLimit;
                alu(loaded,accumulator,3,values[0][0],literal(true),literal(false),false);
                for(unsigned component=1;component<reduction;++component) {
                    Batch *fold;uint32_t *words;
                    if(!build.batch(fold) || !build.arithmetic(*fold,words))return ResourceLimit;
                    if(o.opcode==PP::All)
                        alu(words,accumulator,3,scalar(accumulator),values[component][0],literal(false),false);
                    else {
                        alu(words,accumulator,3,scalar(accumulator),literal(true),values[component][0],false);
                        words[0]|=0x80000000U;
                    }
                }
                if(d.writeMask!=(1U<<first)) {
                    Batch *broadcast;uint32_t *words;
                    if(!build.batch(broadcast) || !build.arithmetic(*broadcast,words))return ResourceLimit;
                    for(unsigned lane=0;lane<4;++lane)if(lane!=first && (d.writeMask&(1U<<lane)))
                        alu(words+2*lane,physical(destination[lane]),3,
                            scalar(accumulator),literal(true),literal(false),false);
                }
            }else if(o.opcode==PP::LogicalXor || o.opcode==PP::Equal || o.opcode==PP::NotEqual) {
                Batch *difference,*truth;uint32_t *first,*last;
                if(!build.batch(difference) || !build.arithmetic(*difference,first) ||
                   !build.batch(truth) || !build.arithmetic(*truth,last))return ResourceLimit;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source negative=values[lane][1];negative.negate=1;
                    alu(first+2*lane,physical(destination[lane]),3,
                        values[lane][0],literal(true),negative,false);
                    // Exact0/1 operands make |a-b| an exact XOR/NE result.
                    // EQ complements that value. Keep cross-lane/self
                    // references in the existing pre-operation snapshots.
                    Source magnitude=scalar(physical(destination[lane]));magnitude.absolute=1;
                    magnitude.negate=o.opcode==PP::Equal?1U:0U;
                    alu(last+2*lane,physical(destination[lane]),3,magnitude,literal(true),
                        literal(o.opcode==PP::Equal),false);
                }
            }else if(o.opcode==PP::Divide) {
                // Attribute/alias snapshots retain both operands across r0
                // math and every component's in-place destination write.
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Batch *input,*result;uint32_t *loaded,*stored;
                    if(!build.batch(input) || !build.arithmetic(*input,loaded))return ResourceLimit;
                    alu(loaded,0,3,values[lane][1],literal(true),literal(false),false);
                    if(!build.math(1) || !build.batch(result) || !build.arithmetic(*result,stored))return ResourceLimit;
                    alu(stored,physical(destination[lane]),3,values[lane][0],scalar(0),literal(false),o.saturate);
                }
            }else if(o.opcode==PP::Power) {
                // Attributes and in-place aliases were snapshotted above.
                // Other temporaries/uniforms survive until this whole PP op,
                // so both original inputs remain stable without duplicate
                // dense base/exponent snapshots for every output component.
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source base=values[lane][0];base.absolute=1;base.negate=0;
                    Batch *input,*multiply,*result;uint32_t *loaded,*product,*stored;
                    if(!build.batch(input) || !build.arithmetic(*input,loaded))return ResourceLimit;
                    alu(loaded,0,3,base,literal(true),literal(false),false);
                    if(!build.math(3) || !build.batch(multiply) || !build.arithmetic(*multiply,product))return ResourceLimit;
                    alu(product,0,3,scalar(0),values[lane][1],literal(false),false);
                    if(!build.math(9) || !build.math(4) ||
                       !build.batch(result) || !build.arithmetic(*result,stored))return ResourceLimit;
                    alu(stored,physical(destination[lane]),3,scalar(0),literal(true),literal(false),o.saturate);
                }
            }else if(math) {
                Batch *saved;uint32_t *copied;
                if(!build.batch(saved) || !build.arithmetic(*saved,copied))return ResourceLimit;
                unsigned rank=0;
                // Capture all operands before r0 is overwritten, including
                // single interpolants and in-place/swizzled destinations.
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source input=values[lane][0];
                    // Native RSQ/LG2 remove input signs before sqrt/log.
                    // abs after either source modifier is abs(x).
                    if(o.opcode==PP::ReciprocalSquareRoot || o.opcode==PP::Log2) {input.absolute=1;input.negate=0;}
                    alu(copied+2*lane,physical(coordinateScratch+inputs.mathOffset+rank++),3,
                        input,literal(true),literal(false),false);
                }
                rank=0;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Batch *input,*result;uint32_t *loaded,*stored;
                    if(!build.batch(input) || !build.arithmetic(*input,loaded))return ResourceLimit;
                    const unsigned savedInput=physical(coordinateScratch+inputs.mathOffset+rank++);
                    Source mathInput=scalar(savedInput);
                    if(o.opcode==PP::Ceiling)mathInput.negate=1;
                    alu(loaded,0,3,mathInput,
                        literal(true),literal(false),false);
                    if(!build.math(math) || (o.opcode==PP::Exp2 && !build.math(4)) ||
                       !build.batch(result) || !build.arithmetic(*result,stored))return ResourceLimit;
                    if(o.opcode==PP::Floor || o.opcode==PP::Ceiling) {
                        // FRC(x)=x-floor(x). The staged modified source is
                        // retained independently of r0 and the destination.
                        // ceil(x)=x+fract(-x), using the same saved x.
                        Source fraction=scalar(0);fraction.negate=o.opcode==PP::Floor?1U:0U;
                        alu(stored,physical(destination[lane]),3,scalar(savedInput),literal(true),fraction,o.saturate);
                    }else alu(stored,physical(destination[lane]),3,scalar(0),literal(true),literal(false),o.saturate);
                }
            }else if(o.opcode==PP::Cross) {
                Batch *product,*difference;uint32_t *first,*last;
                if(!build.batch(product) || !build.arithmetic(*product,first) ||
                   !build.batch(difference) || !build.arithmetic(*difference,last))return ResourceLimit;
                for(unsigned lane=0;lane<3;++lane)if(d.writeMask&(1U<<lane)) {
                    const unsigned next=(lane+1)%3,previous=(lane+2)%3;
                    // All in-place inputs were captured before either batch.
                    // Store the second product, then publish the difference.
                    alu(first+2*lane,physical(destination[lane]),3,
                        values[previous][0],values[next][1],literal(false),false);
                    Source negative=scalar(physical(destination[lane]));negative.negate=1;
                    alu(last+2*lane,physical(destination[lane]),3,
                        values[next][0],values[previous][1],negative,o.saturate);
                }
            }else if(dot) {
                unsigned first=0;while(!(d.writeMask&(1U<<first)))++first;
                const unsigned accumulator=physical(destination[first]);
                // Do not clamp individual products or partial sums. Snapshot
                // all aliased dot sources before the accumulator is written.
                for(unsigned component=0;component<dot;++component) {
                    Batch *sum;uint32_t *words;
                    if(!build.batch(sum) || !build.arithmetic(*sum,words))return ResourceLimit;
                    alu(words,accumulator,3,values[component][0],values[component][1],
                        component?scalar(accumulator):literal(false),
                        o.saturate && component+1==dot && o.opcode!=PP::HomogeneousDot);
                }
                if(o.opcode==PP::HomogeneousDot) {
                    Batch *homogeneous;uint32_t *words;
                    if(!build.batch(homogeneous) || !build.arithmetic(*homogeneous,words))return ResourceLimit;
                    alu(words,accumulator,3,scalar(accumulator),literal(true),values[3][1],o.saturate);
                }
                if(d.writeMask!=(1U<<first)) {
                    Batch *copies;uint32_t *words;
                    if(!build.batch(copies) || !build.arithmetic(*copies,words))return ResourceLimit;
                    for(unsigned lane=0;lane<4;++lane)if(lane!=first && (d.writeMask&(1U<<lane)))
                        alu(words+2*lane,physical(destination[lane]),3,scalar(accumulator),literal(true),literal(false),false);
                }
            }else if(o.opcode==PP::Sign) {
                Batch *negative,*positive;uint32_t *first,*last;
                if(!build.batch(negative) || !build.arithmetic(*negative,first) ||
                   !build.batch(positive) || !build.arithmetic(*positive,last))return ResourceLimit;
                Source minusOne=literal(true);minusOne.negate=1;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    // First select -1 for x<0, else0. Then select +1 for
                    // -x<0, else the prior result. Zero stays zero; only
                    // the final result is saturated. Both comparisons use
                    // the original modified input, including in-place writes.
                    Source input=values[lane][0],negativeInput=input;negativeInput.negate^=1U;
                    alu(first+2*lane,physical(destination[lane]),3,input,minusOne,literal(false),false);
                    first[2*lane]|=0xc0000000U;
                    alu(last+2*lane,physical(destination[lane]),3,negativeInput,literal(true),
                        scalar(physical(destination[lane])),o.saturate);
                    last[2*lane]|=0xc0000000U;
                }
            }else if(o.opcode==PP::Interpolate) {
                Batch *difference,*mix;uint32_t *first,*last;
                if(!build.batch(difference) || !build.arithmetic(*difference,first) ||
                   !build.batch(mix) || !build.arithmetic(*mix,last))return ResourceLimit;
                // Original glvmOperationLRP: c + a*(b-c). Only the final
                // result is saturated; saved self-references remain original.
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source negative=values[lane][2];negative.negate^=1U;
                    alu(first+2*lane,physical(destination[lane]),3,
                        values[lane][1],literal(true),negative,false);
                    alu(last+2*lane,physical(destination[lane]),3,
                        values[lane][0],scalar(physical(destination[lane])),values[lane][2],o.saturate);
                }
            }else if(o.opcode==PP::Clamp) {
                Batch *lower,*upper;uint32_t *first,*last;
                if(!build.batch(lower) || !build.arithmetic(*lower,first) ||
                   !build.batch(upper) || !build.arithmetic(*upper,last))return ResourceLimit;
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    alu(first+2*lane,physical(destination[lane]),3,
                        values[lane][0],literal(true),values[lane][1],false);
                    first[2*lane]|=0x80000000U;
                    alu(last+2*lane,physical(destination[lane]),3,
                        scalar(physical(destination[lane])),literal(true),values[lane][2],o.saturate);
                    last[2*lane]|=0x40000000U;
                }
            }else {
                Batch *batch;uint32_t *words;
                if(!build.batch(batch) || !build.arithmetic(*batch,words))return ResourceLimit;
                // ALU lanes execute serially. Every permuted self-reference reads
                // the saved pre-instruction value, including partial write masks.
                for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                    Source *operands=values[lane];
                    if(o.opcode==PP::AbsoluteValue) {operands[0].absolute=1;operands[0].negate=0;}
                    if(o.opcode==PP::SelectValue)operands[0].negate^=1U;
                    if(o.opcode==PP::LogicalNot) {
                        operands[0].negate=1;operands[1]=literal(true);operands[2]=literal(true);
                    }
                    const bool extrema=o.opcode==PP::Minimum || o.opcode==PP::Maximum || o.opcode==PP::LogicalOr;
                    if(o.opcode==PP::Add || o.opcode==PP::Subtract || extrema) {
                        operands[2]=operands[1];operands[1]=literal(true);
                        if(o.opcode==PP::Subtract)operands[2].negate^=1U;
                    }
                    alu(words+2*lane,physical(destination[lane]),3,operands[0],operands[1],operands[2],o.saturate);
                    // MIN/MAX compare rA*one and rC*one; implicit rD is one.
                    // Keep source modifiers and apply saturation to the result.
                    if(extrema)words[2*lane]|=o.opcode==PP::Minimum?0x40000000U:0x80000000U;
                    else if(o.opcode==PP::Compare || o.opcode==PP::SelectValue)words[2*lane]|=0xc0000000U;
                }
            }
        }
        if(d.bank==PP::Output)written|=d.writeMask;else defined[d.index]|=d.writeMask;
    }
    if(written!=15) {
        if(!unconditionalKill && !pp.allPathsDiscard)return UnsupportedPP;
        // A straight-line unconditional discard may declare/write no color.
        // Initialize only absent output lanes for the bounded final DW;
        // killed fragments cannot publish those placeholder values.
        Batch *unused;uint32_t *zeros;
        if(!build.batch(unused) || !build.arithmetic(*unused,zeros))return ResourceLimit;
        for(unsigned lane=0;lane<4;++lane)if(!(written&(1U<<lane)))
            alu(zeros+2*lane,physical(color+lane),3,literal(false),literal(true),literal(false),false);
    }
    Batch *store;uint32_t *words;
    if(!build.batch(store) || !build.arithmetic(*store,words))return ResourceLimit;
    for(unsigned lane=0;lane<4;++lane)
        alu(words+2*lane,2+lane/2,1U<<(lane&1),scalar(physical(color+lane)),literal(true),literal(false),true);
    store->dw=0x28005U;p.pseqToDW=p.batchCount-1;
    Program packed;
    if(packedColorProgram(pp,p,packed))output=packed;
    else if(partialTexture)return UnsupportedPP;
    else output=p;
    return Compiled;
}
Status linkVaryings(const TegraGLDVertex::Program &v,const Program &f,Linkage &output) {
    if(v.outputCount>TegraGLDVertex::MaxOutputs || f.attributeCount>MaxAttributes)return ResourceLimit;
    Linkage p;memset(&p,0,sizeof(p));
    for(unsigned i=0;i<v.outputCount;++i) {
        const TegraGLDVertex::Output &o=v.outputs[i];
        if(o.minimumPrecision<1 || o.minimumPrecision>3 || o.exportIndex>15 || (p.vertexOutputMask&(1U<<o.exportIndex)) || !o.components || o.components>4)return InvalidPP;
        if(o.semantic==1) {if(o.index || o.exportIndex || o.components!=4)return InvalidPP;}
        else if((o.semantic!=6 && o.semantic!=9) || o.index>=8 || o.exportIndex!=7+o.index)return UnsupportedPP;
        p.vertexOutputMask|=1U<<o.exportIndex;
    }
    if(!(p.vertexOutputMask&1U))return InvalidPP;
    for(unsigned i=0;i<f.attributeCount;++i) {
        const Attribute &a=f.attributes[i];const bool packed=(a.tram&InterpolationFX10ZW)!=0;
        if((a.tram&~InterpolationFX10ZW)!=i || !a.components || a.components>4 || a.minimumPrecision<1 || a.minimumPrecision>3 ||
           (packed && (a.components!=4 || a.minimumPrecision!=3)))return InvalidPP;
        if(a.index>=8)return InvalidPP;
        for(unsigned j=0;j<i;++j)if(f.attributes[j].index==a.index)return InvalidPP;
        const TegraGLDVertex::Output *source=0;
        for(unsigned j=0;j<v.outputCount;++j)if((v.outputs[j].semantic==6 || v.outputs[j].semantic==9) && v.outputs[j].index==a.index)source=&v.outputs[j];
        if(!source || source->components<a.components)return UnsupportedPP;
        unsigned rank=0;for(unsigned bit=0;bit<source->exportIndex;++bit)if(p.vertexOutputMask&(1U<<bit))++rank;
        p.words[i][0]=(rank<<3)|(i<<9);p.words[i][1]=0x3210U;
        if(packed)p.words[i][1]=0xb7a6U;
        else for(unsigned lane=0;lane<a.components;++lane)p.words[i][1]|=3U<<(4*lane+2);
        ++p.count;
    }
    if(!p.count) {p.count=1;p.words[0][1]=0x3210U;}
    p.tramRows=f.attributeCount?f.attributeCount:1;
    output=p;return Compiled;
}
}
