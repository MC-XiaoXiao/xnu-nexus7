/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GLDVertex.h"
#include "Tegra30GLDPP.h"
#include "Tegra30VPE.h"
#include <string.h>
namespace TegraGLDVertex {
namespace PP=TegraGLDPP;
namespace VP=TegraGLDVPE;
static unsigned scalarMath(uint8_t opcode) {
    return opcode==PP::Reciprocal?VP::Reciprocal:opcode==PP::ReciprocalSquareRoot?VP::ReciprocalSquareRoot:
        opcode==PP::Log2?VP::Log2:opcode==PP::Exp2?VP::Exp2:0U;
}
static unsigned comparison(uint8_t opcode) {
    return opcode==PP::Equal?VP::Equal:opcode==PP::GreaterEqual?VP::GreaterEqual:
        opcode==PP::GreaterThan?VP::GreaterThan:opcode==PP::LessEqual?VP::LessEqual:
        opcode==PP::LessThan?VP::LessThan:opcode==PP::NotEqual?VP::NotEqual:0U;
}
static VP::Source rotated(const VP::Source &input,unsigned offset) {
    VP::Source result=input;result.swizzle=0;
    for(unsigned lane=0;lane<3;++lane)
        result.swizzle|=((input.swizzle>>(2*((lane+offset)%3)))&3U)<<(2*lane);
    result.swizzle|=input.swizzle&0xc0U;return result;
}
static bool floating(const PP::Binding &b,uint32_t tag) {
    return b.type==0 && b.precision>=1 && b.precision<=3 &&
        (b.raw[0]&~255U)==tag && !(b.raw[1]&~0x3fffU);
}
static bool emit(Program &p,const VP::Instruction &in) {
    if(p.instructionCount==MaxInstructions)return false;
    if(VP::encode(in,p.words[p.instructionCount])!=VP::Encoded)return false;
    ++p.instructionCount;return true;
}
static bool source(const PP::Program &p,const PP::Operand &o,VP::Source &s) {
    s.swizzle=0;s.flags=(o.negate?VP::Negate:0)|(o.absolute?VP::Absolute:0);
    for(unsigned lane=0;lane<4;++lane)s.swizzle|=uint32_t(o.swizzle[lane])<<(2*lane);
    if(o.bank==PP::Temporary) {s.bank=VP::Temporary;s.index=o.index;}
    else if(o.bank==PP::Attribute) {s.bank=VP::Attribute;s.index=p.attributes[o.index].index;}
    else if(o.bank==PP::Parameter) {s.bank=VP::Uniform;s.index=o.index;}
    else return false;
    return true;
}
Status compileGLES2(const void *bytes,size_t length,Program &output) {
    PP::Program pp;
    const PP::Status decoded=PP::decode(bytes,length,pp);
    if(decoded!=PP::Decoded)return decoded==PP::InvalidStream?InvalidPP:UnsupportedPP;
    if(PP::lowerPackedMoves(pp)!=PP::Decoded)return UnsupportedPP;
    if(PP::lowerControlFlow(pp)!=PP::Decoded)return UnsupportedPP;
    if(pp.stage!=0x8b31U)return UnsupportedPP;
    for(unsigned i=1;i<=5;++i)if(pp.header[i])return UnsupportedPP;
    if(pp.header[7])return UnsupportedPP; // no unimplemented program options.
    if(pp.temporaryCount>30 || pp.attributeCount>16 ||
       pp.parameterCount>MaxParameters || pp.outputCount>MaxOutputs)return ResourceLimit;
    bool twoStep=false,sign=false;
    for(unsigned i=0;i<pp.operationCount;++i) {
        if(pp.operations[i].opcode==PP::Interpolate || pp.operations[i].opcode==PP::Clamp ||
           pp.operations[i].opcode==PP::Ceiling || pp.operations[i].opcode==PP::Power ||
           pp.operations[i].opcode==PP::Compare || pp.operations[i].opcode==PP::SquareRoot ||
           pp.operations[i].opcode==PP::Divide || pp.operations[i].opcode==PP::HomogeneousDot ||
           pp.operations[i].opcode==PP::Cross || pp.operations[i].opcode==PP::SelectValue ||
           PP::dotWidth(pp.operations[i])==2 ||
           PP::reductionWidth(pp.operations[i])>1 || scalarMath(pp.operations[i].opcode))twoStep=true;
        if(pp.operations[i].opcode==PP::Sign)sign=true;
    }
    // Reserve r29 for lowered math/LRP/CLM/reduction results; r30/r31 hold shared-fetch
    // spills. Native PP temporaries must not alias any of these scratch rows.
    if(twoStep && pp.temporaryCount>29)return ResourceLimit;
    Program p;memset(&p,0,sizeof(p));p.arithmeticPrecision=32;
    p.parameterCount=pp.parameterCount;p.outputCount=pp.outputCount;
    p.temporaryCount=sign?32U:twoStep?30U:pp.temporaryCount;
    for(unsigned i=0;i<pp.temporaryCount;++i)
        if(!floating(pp.temporaries[i],0)) {
            const PP::Binding &b=pp.temporaries[i];
            if(b.type!=PP::Boolean || b.precision<1 || b.precision>3 ||
               (b.raw[0]&~255U) || (b.raw[1]&~0x3fffU))return UnsupportedPP;
        }
    for(unsigned i=0;i<pp.attributeCount;++i) {
        const PP::Binding &b=pp.attributes[i];
        if(!floating(b,0x2400U) || b.index>15)return UnsupportedPP;
        p.attributeMask|=1U<<b.index;
    }
    for(unsigned i=0;i<pp.parameterCount;++i) {
        const PP::Binding &b=pp.parameters[i];
        if(!floating(b,b.constant?0x1400U:0x200U) &&
           !(b.type==PP::Boolean && b.precision>=1 && b.precision<=3 &&
             (b.raw[0]&~255U)==(b.constant?0x1400U:0x200U) && !(b.raw[1]&~0x3fffU)))return UnsupportedPP;
        Parameter &v=p.parameters[i];v.constant=(b.constant?Constant:0U)|(b.type==PP::Boolean?Boolean:0U);
        v.index=b.index;v.components=b.components;v.minimumPrecision=b.precision;
        if(b.constant) {
            if(b.index>=pp.constantCount)return InvalidPP;
            if(b.type==PP::Boolean) {
                // Canonical native boolean masks stay private to the PP VM.
                // The owned Tegra constant row contains exact numeric0/1.
                for(unsigned lane=0;lane<b.components;++lane)
                    v.value[lane]=pp.constants[b.index][lane]?0x3f800000U:0U;
            }else memcpy(v.value,pp.constants[b.index],sizeof(v.value));
        }
    }
    int position=-1;uint32_t exports=0;
    for(unsigned i=0;i<pp.outputCount;++i) {
        const PP::Binding &b=pp.outputs[i];Output &o=p.outputs[i];
        o.semantic=(b.raw[0]>>8)&15;o.index=b.index;
        o.components=b.components;o.minimumPrecision=b.precision;
        if(!floating(b,o.semantic<<8))return UnsupportedPP;
        if(o.semantic==1 && !o.index && o.components==4) {
            if(position>=0)return InvalidPP;position=int(i);o.exportIndex=0;
        } else if((o.semantic==6 || o.semantic==9) && o.index<8)o.exportIndex=7+o.index;
        // Original GLE _correctOutputBindings maps generic varying9 to
        // texcoord6 for indices0..7 after ShLink. Preserve its native semantic;
        // both forms use the same Tegra varying export, never fixed GL color.
        else return UnsupportedPP;
        if(exports&(1U<<o.exportIndex))return InvalidPP;
        exports|=1U<<o.exportIndex;
    }
    if(position<0)return UnsupportedPP;
    uint8_t defined[30]={0},written[MaxOutputs]={0};
    unsigned previous=0;
    for(unsigned i=0;i<pp.operationCount;++i) {
        const PP::Operation &o=pp.operations[i];
        // PP insertion before (0x327126a8) transfers the first-token flag and
        // updates bits3..5 with the preceding operation's source token count.
        if(((o.raw[0]>>3)&7)!=previous || bool(o.raw[0]&0x4000U)!=(i==0))return InvalidPP;
        previous=o.raw[0]&7;
        const uint32_t allowed=7U|0x38U|0x3fc0U|0x4000U|(7U<<19);
        if(o.raw[0]&~allowed)return UnsupportedPP;
        if(o.opcode==PP::Return) {
            if(o.precision || o.raw[1])return UnsupportedPP;
            continue; // decoder requires final unconditional RET.
        }
        if(!PP::operationTypes(pp,o) || o.precision<1 || o.precision>3 ||
           o.raw[1]!=(1U|((uint32_t(o.components)-1)<<4)|(uint32_t(o.type)<<6)|(o.saturate?0x800U:0)))return UnsupportedPP;
        VP::Instruction in;memset(&in,0,sizeof(in));
        if(o.opcode==PP::Move || o.opcode==PP::Convert || o.opcode==PP::AbsoluteValue)in.opcode=VP::Move;
        else if(PP::reductionWidth(o))in.opcode=VP::Move;
        else if(comparison(o.opcode))in.opcode=comparison(o.opcode);
        else if(o.opcode==PP::LogicalNot)in.opcode=VP::Equal;
        else if(o.opcode==PP::LogicalAnd)in.opcode=VP::Multiply;
        else if(o.opcode==PP::LogicalOr)in.opcode=VP::Maximum;
        else if(o.opcode==PP::LogicalXor)in.opcode=VP::NotEqual;
        else if(o.opcode==PP::Fraction)in.opcode=VP::Fraction;
        else if(o.opcode==PP::Floor || o.opcode==PP::Ceiling)in.opcode=VP::Floor;
        else if(o.opcode==PP::Sign)in.opcode=VP::Add;
        else if(o.opcode==PP::Power)in.opcode=VP::Move;
        else if(o.opcode==PP::Compare || o.opcode==PP::SelectValue)in.opcode=VP::Move;
        else if(o.opcode==PP::SquareRoot)in.opcode=VP::Move;
        else if(o.opcode==PP::Divide)in.opcode=VP::Multiply;
        else if(o.opcode==PP::Add || o.opcode==PP::Subtract)in.opcode=VP::Add;
        else if(o.opcode==PP::Multiply || o.opcode==PP::Cross || o.opcode==PP::Dot)in.opcode=VP::Multiply;
        else if(o.opcode==PP::MultiplyAdd || o.opcode==PP::Interpolate)in.opcode=VP::MultiplyAdd;
        else if(o.opcode==PP::Minimum || o.opcode==PP::Clamp)in.opcode=VP::Minimum;
        else if(o.opcode==PP::Maximum)in.opcode=VP::Maximum;
        else if(o.opcode==PP::Dot3)in.opcode=VP::Dot3;
        else if(o.opcode==PP::Dot4)in.opcode=VP::Dot4;
        else if(o.opcode==PP::HomogeneousDot)in.opcode=VP::Add;
        else if(scalarMath(o.opcode))in.opcode=scalarMath(o.opcode);
        else return UnsupportedPP;
        const PP::Operand &d=o.destination;
        const PP::Binding &destination=d.bank==PP::Output?pp.outputs[d.index]:pp.temporaries[d.index];
        if(d.components!=o.components || !d.writeMask ||
           (d.writeMask&~((1U<<d.components)-1)) ||
           (d.writeMask&~((1U<<destination.components)-1)))return UnsupportedPP;
        for(unsigned lane=0;lane<4;++lane)if(d.swizzle[lane]!=lane)return UnsupportedPP;
        in.destination=d.bank==PP::Output?VP::Discard:d.index;
        in.exportIndex=d.bank==PP::Output?p.outputs[d.index].exportIndex:VP::NoExport;
        in.writeMask=d.writeMask;in.flags=o.saturate?VP::Saturate:0;
        const unsigned dot=PP::dotWidth(o);
        if(o.opcode==PP::Dot && dot>=3)in.opcode=dot==3?VP::Dot3:VP::Dot4;
        const unsigned reduction=PP::reductionWidth(o);
        for(unsigned j=0;j<o.sourceCount;++j) {
            const PP::Operand &s=o.source[j];
            const unsigned readMask=PP::sourceReadMask(o,j);
            if(!source(pp,s,in.source[j]))return UnsupportedPP;
            const PP::Binding &binding=s.bank==PP::Attribute?pp.attributes[s.index]:
                s.bank==PP::Temporary?pp.temporaries[s.index]:pp.parameters[s.index];
            for(unsigned lane=0;lane<4;++lane)
                if((readMask&(1U<<lane)) && s.swizzle[lane]>=binding.components)return UnsupportedPP;
            if(s.bank==PP::Temporary) {
                for(unsigned lane=0;lane<4;++lane)
                    if((readMask&(1U<<lane)) && !(defined[s.index]&(1U<<s.swizzle[lane])))return UnsupportedPP;
            }
        }
        // SUB uses ADD's A+C slots and toggles the second source's negate
        // after its absolute modifier. Negated native sources cancel here.
        if(o.opcode==PP::Subtract)in.source[1].flags^=VP::Negate;
        // abs of the modified source removes either sign, including negate.
        if(o.opcode==PP::AbsoluteValue)in.source[0].flags=VP::Absolute;
        // Materialize conflicting shared fetches into reserved r30/r31.
        // Loads use identity/no modifiers; original swizzle and flags remain
        // on the arithmetic operand. Repeated references reuse one load.
        int attribute=-1,uniform=-1;VP::Source loaded[2];unsigned loads=0;
        for(unsigned j=0;j<o.sourceCount;++j) {
            VP::Source &s=in.source[j];
            int *fetch=s.bank==VP::Attribute?&attribute:s.bank==VP::Uniform?&uniform:0;
            if(!fetch)continue;
            if(*fetch<0) {*fetch=int(s.index);continue;}
            if(uint32_t(*fetch)==s.index)continue;
            unsigned slot=0;
            while(slot<loads && (loaded[slot].bank!=s.bank || loaded[slot].index!=s.index))++slot;
            if(slot==loads) {
                if(loads==2)return ResourceLimit;
                loaded[loads]=s;VP::Instruction move;memset(&move,0,sizeof(move));
                move.opcode=VP::Move;move.destination=30+loads;
                move.exportIndex=VP::NoExport;move.writeMask=15;
                move.source[0]=s;move.source[0].swizzle=0xe4;move.source[0].flags=0;
                if(!emit(p,move))return ResourceLimit;
                ++loads;
            }
            s.bank=VP::Temporary;s.index=30+slot;
        }
        if(loads && p.temporaryCount<30+loads)p.temporaryCount=30+loads;
        if(o.opcode==PP::Cross) {
            // Stage a.zxy*b.yzx before any native destination/export write.
            // Both original vectors survive the final a.yzx*b.zxy-product.
            const VP::Source a=in.source[0],b=in.source[1];
            VP::Instruction product;memset(&product,0,sizeof(product));
            product.opcode=VP::Multiply;product.destination=29;product.exportIndex=VP::NoExport;
            product.writeMask=d.writeMask;product.source[0]=rotated(a,2);product.source[1]=rotated(b,1);
            if(!emit(p,product))return ResourceLimit;
            in.opcode=VP::MultiplyAdd;in.source[0]=rotated(a,1);in.source[1]=rotated(b,2);
            in.source[2].bank=VP::Temporary;in.source[2].index=29;
            in.source[2].swizzle=0xe4;in.source[2].flags=VP::Negate;
        }else if(o.opcode==PP::HomogeneousDot) {
            VP::Instruction sum;memset(&sum,0,sizeof(sum));
            sum.opcode=VP::Dot3;sum.destination=29;sum.exportIndex=VP::NoExport;
            sum.writeMask=1;sum.source[0]=in.source[0];sum.source[1]=in.source[1];
            if(!emit(p,sum))return ResourceLimit;
            // DPH(a,b)=dot(a.xyz,b.xyz)+b.w in the actual native VM.
            // Keep b's modifiers and select its post-swizzle w component.
            in.source[1].swizzle=((in.source[1].swizzle>>6)&3U)*0x55U;
            in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0;in.source[0].flags=0;
        }else if(dot==2) {
            VP::Instruction product;memset(&product,0,sizeof(product));
            product.opcode=VP::Multiply;product.destination=29;product.exportIndex=VP::NoExport;
            product.writeMask=3;product.source[0]=in.source[0];product.source[1]=in.source[1];
            if(!emit(p,product))return ResourceLimit;
            in.opcode=VP::Add;in.source[0].bank=in.source[1].bank=VP::Temporary;
            in.source[0].index=in.source[1].index=29;
            in.source[0].swizzle=0;in.source[1].swizzle=0x55;
            in.source[0].flags=in.source[1].flags=0;
        }else if(reduction) {
            const VP::Source input=in.source[0];
            if(reduction==1)in.source[0].swizzle=(input.swizzle&3U)*0x55U;
            else {
                VP::Instruction accumulated;memset(&accumulated,0,sizeof(accumulated));
                accumulated.opcode=VP::Move;accumulated.destination=29;accumulated.exportIndex=VP::NoExport;
                accumulated.writeMask=1;accumulated.source[0]=input;
                accumulated.source[0].swizzle=(input.swizzle&3U)*0x55U;
                if(!emit(p,accumulated))return ResourceLimit;
                for(unsigned component=1;component<reduction;++component) {
                    accumulated.opcode=o.opcode==PP::All?VP::Multiply:VP::Maximum;
                    accumulated.source[0].bank=VP::Temporary;accumulated.source[0].index=29;
                    accumulated.source[0].swizzle=0;accumulated.source[0].flags=0;
                    accumulated.source[1]=input;
                    accumulated.source[1].swizzle=((input.swizzle>>(2*component))&3U)*0x55U;
                    if(!emit(p,accumulated))return ResourceLimit;
                }
                // Original inputs never alias private r29. Publish the
                // scalar reduction to every requested destination component.
                in.source[0].bank=VP::Temporary;in.source[0].index=29;
                in.source[0].swizzle=0;in.source[0].flags=0;
            }
        }else if(o.opcode==PP::LogicalNot) {
            // Normalized boolean x is0 or1. Equality with -x flips truth
            // without a synthetic uniform, scratch row or integer opcode.
            in.source[1]=in.source[0];in.source[1].flags^=VP::Negate;
        }else if(o.opcode==PP::Convert && o.type==PP::Boolean) {
            // Private typed boolean rows hold numeric0/1, not the VM's
            // all-bit masks. Nonzero float (including unordered NaN) is
            // true; x != -x recognizes it without a new zero uniform.
            // Bool-to-bool MOV retains already normalized values.
            const PP::Operand &s=o.source[0];
            const PP::Binding &b=s.bank==PP::Attribute?pp.attributes[s.index]:
                s.bank==PP::Temporary?pp.temporaries[s.index]:pp.parameters[s.index];
            if(b.type==PP::Float) {
                in.opcode=VP::NotEqual;in.source[1]=in.source[0];in.source[1].flags^=VP::Negate;
            }
        }else if(o.opcode==PP::Interpolate) {
            VP::Instruction difference;memset(&difference,0,sizeof(difference));
            difference.opcode=VP::Add;difference.destination=29;
            difference.exportIndex=VP::NoExport;difference.writeMask=d.writeMask;
            difference.source[0]=in.source[1];difference.source[1]=in.source[2];
            difference.source[1].flags^=VP::Negate;
            if(!emit(p,difference))return ResourceLimit;
            // Both original inputs survive the scratch write. The final MAD
            // carries the native destination/export mask and saturation.
            in.source[1].bank=VP::Temporary;in.source[1].index=29;
            in.source[1].swizzle=0xe4;in.source[1].flags=0;
        }else if(o.opcode==PP::Clamp) {
            VP::Instruction lower;memset(&lower,0,sizeof(lower));
            lower.opcode=VP::Maximum;lower.destination=29;
            lower.exportIndex=VP::NoExport;lower.writeMask=d.writeMask;
            lower.source[0]=in.source[0];lower.source[1]=in.source[1];
            if(!emit(p,lower))return ResourceLimit;
            // CLM = min(max(value, lower), upper), with a distinct scratch
            // destination so an in-place clamp retains its original bounds.
            in.source[1]=in.source[2];
            in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
        }else if(o.opcode==PP::Divide) {
            const VP::Source denominator=in.source[1];
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                VP::Instruction reciprocal;memset(&reciprocal,0,sizeof(reciprocal));
                reciprocal.opcode=VP::Reciprocal;reciprocal.destination=29;reciprocal.exportIndex=VP::NoExport;
                reciprocal.writeMask=1U<<lane;reciprocal.source[0]=denominator;
                reciprocal.source[0].swizzle=((denominator.swizzle>>(2*lane))&3U)*0x55U;
                if(!emit(p,reciprocal))return ResourceLimit;
            }
            // Both native operands survive reciprocal staging. The final
            // multiply publishes the original destination/export/saturation.
            in.source[1].bank=VP::Temporary;in.source[1].index=29;
            in.source[1].swizzle=0xe4;in.source[1].flags=0;
        }else if(o.opcode==PP::SquareRoot) {
            const VP::Source input=in.source[0];
            VP::Instruction positive;memset(&positive,0,sizeof(positive));
            positive.opcode=VP::LessThan;positive.destination=29;positive.exportIndex=VP::NoExport;
            positive.writeMask=d.writeMask;positive.flags=VP::WriteCondition;
            positive.source[0]=input;positive.source[0].flags^=VP::Negate;positive.source[1]=input;
            if(!emit(p,positive))return ResourceLimit;
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                VP::Instruction root;memset(&root,0,sizeof(root));
                root.opcode=VP::ReciprocalSquareRoot;root.destination=29;root.exportIndex=VP::NoExport;
                root.writeMask=1U<<lane;root.source[0]=input;
                root.source[0].swizzle=((input.swizzle>>(2*lane))&3U)*0x55U;
                root.source[0].flags=VP::Absolute;
                if(!emit(p,root))return ResourceLimit;
                root.opcode=VP::Reciprocal;root.source[0].bank=VP::Temporary;root.source[0].index=29;
                root.source[0].swizzle=lane*0x55U;root.source[0].flags=0;
                if(!emit(p,root))return ResourceLimit;
            }
            VP::Instruction zero;memset(&zero,0,sizeof(zero));
            zero.opcode=VP::Move;zero.destination=29;zero.exportIndex=VP::NoExport;
            zero.writeMask=d.writeMask;zero.flags=VP::IfZero;zero.source[0]=input;
            if(!emit(p,zero))return ResourceLimit;
            // RCP(RSQ(x)) approximates sqrt(x) for positive inputs. Restore
            // the original signed zero independently of SFU zero behaviour.
            // Negative inputs are outside GLSL sqrt's defined domain.
            in.opcode=VP::Move;in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
        }else if(o.opcode==PP::Compare || o.opcode==PP::SelectValue) {
            // CC0 classifies a sign test or captured normalized Boolean.
            // Select into scratch before publishing, so native B/C aliases
            // retain original data throughout both predicated writes.
            VP::Instruction condition;memset(&condition,0,sizeof(condition));
            condition.opcode=VP::LessThan;condition.destination=29;condition.exportIndex=VP::NoExport;
            condition.writeMask=d.writeMask;condition.flags=VP::WriteCondition;
            condition.source[0]=in.source[0];condition.source[1]=in.source[0];
            // Internal typed selection uses a normalized Boolean predicate:
            // -p<p sets CC0 for true. Native CMP retains a<-a for a<0.
            if(o.opcode==PP::SelectValue)condition.source[0].flags^=VP::Negate;
            else condition.source[1].flags^=VP::Negate;
            if(!emit(p,condition))return ResourceLimit;
            VP::Instruction selected;memset(&selected,0,sizeof(selected));
            selected.opcode=VP::Move;selected.destination=29;selected.exportIndex=VP::NoExport;
            selected.writeMask=d.writeMask;selected.flags=VP::IfPositive;selected.source[0]=in.source[1];
            if(!emit(p,selected))return ResourceLimit;
            selected.flags=VP::IfZero;selected.source[0]=in.source[2];
            if(!emit(p,selected))return ResourceLimit;
            in.opcode=VP::Move;in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
        }else if(o.opcode==PP::Power) {
            const VP::Source base=in.source[0],exponent=in.source[1];
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                VP::Instruction logarithm;memset(&logarithm,0,sizeof(logarithm));
                logarithm.opcode=VP::Log2;logarithm.destination=29;logarithm.exportIndex=VP::NoExport;
                logarithm.writeMask=1U<<lane;logarithm.source[0]=base;
                logarithm.source[0].swizzle=((base.swizzle>>(2*lane))&3U)*0x55U;
                logarithm.source[0].flags=VP::Absolute;
                if(!emit(p,logarithm))return ResourceLimit;
            }
            VP::Instruction product;memset(&product,0,sizeof(product));
            product.opcode=VP::Multiply;product.destination=29;product.exportIndex=VP::NoExport;
            product.writeMask=d.writeMask;product.source[0].bank=VP::Temporary;
            product.source[0].index=29;product.source[0].swizzle=0xe4;product.source[1]=exponent;
            if(!emit(p,product))return ResourceLimit;
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                VP::Instruction power;memset(&power,0,sizeof(power));
                power.opcode=VP::Exp2;power.destination=29;power.exportIndex=VP::NoExport;
                power.writeMask=1U<<lane;power.source[0].bank=VP::Temporary;
                power.source[0].index=29;power.source[0].swizzle=lane*0x55U;
                if(!emit(p,power))return ResourceLimit;
            }
            // Original VM uses exp2(log2(abs(base))*modified exponent).
            // Scratch never aliases either native operand. Publish and
            // saturate only after all requested components are complete.
            in.opcode=VP::Move;in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
        }else if(o.opcode==PP::Sign) {
            // Unary SSG has no shared-fetch conflict. Reuse r30/r31, which
            // are outside all native PP temporary indices and do not retain
            // values across operations. SLT has explicit documented A+B
            // operands; its numeric masks combine into -1/0/+1.
            VP::Instruction negative;memset(&negative,0,sizeof(negative));
            negative.opcode=VP::LessThan;negative.destination=30;negative.exportIndex=VP::NoExport;
            negative.writeMask=d.writeMask;negative.source[0]=in.source[0];negative.source[1]=in.source[0];
            negative.source[1].flags^=VP::Negate;
            if(!emit(p,negative))return ResourceLimit;
            VP::Instruction positive=negative;positive.destination=31;
            positive.source[0]=negative.source[1];positive.source[1]=negative.source[0];
            if(!emit(p,positive))return ResourceLimit;
            in.source[0].bank=VP::Temporary;in.source[0].index=31;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
            in.source[1].bank=VP::Temporary;in.source[1].index=30;
            in.source[1].swizzle=0xe4;in.source[1].flags=VP::Negate;
        }else if(o.opcode==PP::Ceiling) {
            VP::Instruction floor;memset(&floor,0,sizeof(floor));
            floor.opcode=VP::Floor;floor.destination=29;floor.exportIndex=VP::NoExport;
            floor.writeMask=d.writeMask;floor.source[0]=in.source[0];floor.source[0].flags^=VP::Negate;
            if(!emit(p,floor))return ResourceLimit;
            // ceil(x)=-floor(-x); clamp only the final negated writeback.
            in.opcode=VP::Move;in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=VP::Negate;
        }else if(scalarMath(o.opcode)) {
            const VP::Source input=in.source[0];
            for(unsigned lane=0;lane<4;++lane)if(d.writeMask&(1U<<lane)) {
                VP::Instruction math;memset(&math,0,sizeof(math));
                math.opcode=in.opcode;math.destination=29;math.exportIndex=VP::NoExport;
                math.writeMask=1U<<lane;math.source[0]=input;
                math.source[0].swizzle=((input.swizzle>>(2*lane))&3U)*0x55U;
                // Native RSQ/LG2 remove the modified input's sign before
                // sqrt/log. The LG2 VM replaces bits23..31, including sign.
                if(o.opcode==PP::ReciprocalSquareRoot || o.opcode==PP::Log2)math.source[0].flags=VP::Absolute;
                if(!emit(p,math))return ResourceLimit;
            }
            // Original operands survive every scalar write to r29. Publish
            // only after all components, using the known vector export path.
            in.opcode=VP::Move;in.source[0].bank=VP::Temporary;in.source[0].index=29;
            in.source[0].swizzle=0xe4;in.source[0].flags=0;
        }
        if(!emit(p,in))return ResourceLimit;
        if(d.bank==PP::Temporary)defined[d.index]|=d.writeMask;
        else written[d.index]|=d.writeMask;
    }
    for(unsigned i=0;i<pp.outputCount;++i)
        if(written[i]!=(1U<<pp.outputs[i].components)-1)return UnsupportedPP;
    if(!p.instructionCount)return UnsupportedPP;
    p.words[p.instructionCount-1][3]|=1U; // end-of-program, not scalar RET.
    output=p;return Compiled;
}
}
