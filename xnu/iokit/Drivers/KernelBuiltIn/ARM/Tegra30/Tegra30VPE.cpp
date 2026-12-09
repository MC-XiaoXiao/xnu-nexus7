/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 VPE wire fields independently encoded using the documented layout
 * in grate-driver/grate ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d,
 * src/libgrate/vpe_vliw.h. No compiler bitfields or host endianness dependency.
 */
#include "Tegra30VPE.h"
#include <string.h>
namespace TegraGLDVPE {
static uint32_t readField(const uint32_t *words,unsigned bit,unsigned width) {
    // Internal ISA fields are 1..10 bits within the 128-bit instruction.
    // Split a crossing field without any 32-bit shift or 64-bit helper.
    const unsigned index=bit/32,offset=bit%32;
    uint32_t value=words[3-index]>>offset;
    if(offset+width>32)value|=words[2-index]<<(32-offset);
    return value&((1U<<width)-1U);
}
static void field(uint32_t *words,unsigned bit,unsigned width,uint32_t value) {
    const unsigned index=bit/32,offset=bit%32;
    value&=(1U<<width)-1U;
    words[index]|=value<<offset;
    if(offset+width>32)words[index+1]|=value>>(32-offset);
}
Status encode(const Instruction &in,uint32_t *output) {
    if(!output || (in.destination>31 && in.destination!=Discard) ||
       (in.exportIndex>15 && in.exportIndex!=NoExport) ||
       !in.writeMask || in.writeMask>15 || (in.flags&~31U) ||
       (in.destination==Discard && in.exportIndex==NoExport))return InvalidInstruction;
    unsigned count;
    const bool scalar=isScalarMath(in.opcode);
    const unsigned predicate=in.flags&(IfPositive|IfZero);
    if(predicate==(IfPositive|IfZero) || ((in.flags&WriteCondition) && predicate))return InvalidInstruction;
    if((in.flags&WriteCondition) && (in.opcode!=LessThan || in.exportIndex!=NoExport ||
       in.destination==Discard || (in.flags&Saturate)))return InvalidInstruction;
    if(predicate && (in.opcode!=Move || in.exportIndex!=NoExport || in.destination==Discard ||
       (in.flags&Saturate)))return InvalidInstruction;
    if(scalar && (in.exportIndex!=NoExport || in.destination==Discard ||
       (in.flags&(Saturate|WriteCondition|IfPositive|IfZero))))return InvalidInstruction;
    switch(in.opcode) {
        case Move:case Fraction:case Floor:case Reciprocal:case ReciprocalSquareRoot:case Log2:case Exp2:count=1;break;
        case Multiply:case Add:case Dot3:case Dot4:case Minimum:case Maximum:
        case LessThan:case GreaterEqual:case Equal:case GreaterThan:case LessEqual:case NotEqual:count=2;break;
        case MultiplyAdd:count=3;break;
        default:return InvalidInstruction;
    }
    int attribute=-1,uniform=-1;
    for(unsigned i=0;i<count;++i) {
        const Source &s=in.source[i];
        if(s.swizzle>255 || (s.flags&~3U))return InvalidInstruction;
        if(scalar && s.swizzle!=(s.swizzle&3U)*0x55U)return InvalidInstruction;
        if(s.bank==Temporary) {if(s.index>31)return InvalidInstruction;}
        else if(s.bank==Attribute) {if(s.index>15)return InvalidInstruction;}
        else if(s.bank==Uniform) {if(s.index>1023)return InvalidInstruction;}
        else return InvalidInstruction;
        int *fetch=s.bank==Attribute?&attribute:s.bank==Uniform?&uniform:0;
        if(fetch) {
            if(*fetch>=0 && uint32_t(*fetch)!=s.index)return FetchConflict;
            *fetch=int(s.index);
        }
    }
    uint32_t w[4]={0,0,0,0}; // low-to-high instruction words before upload.
    field(w,0,1,(in.flags&End)?1:0);
    field(w,2,5,in.exportIndex);
    if(scalar) {
        field(w,91,5,in.opcode&31U);field(w,7,6,in.destination);
        field(w,111,6,Discard); // inactive vector NOP destination.
    }
    else {field(w,86,5,in.opcode);field(w,111,6,in.destination);}
    field(w,122,1,(in.flags&Saturate)?1:0);
    field(w,110,1,(in.flags&WriteCondition)?1:0);
    field(w,125,1,(in.flags&WriteCondition)?1:0);
    field(w,109,1,predicate?1:0);
    field(w,108,1,(in.flags&IfPositive)?1:0);
    field(w,107,1,(in.flags&IfZero)?1:0);
    field(w,126,1,in.exportIndex==NoExport?0:1);
    for(unsigned lane=0;lane<4;++lane) {
        field(w,(scalar?20U:16U)-lane,1,(in.writeMask>>lane)&1);
        field(w,104-2*lane,2,lane); // inactive predicate defaults to xyzw.
    }
    if(attribute>=0)field(w,72,4,uint32_t(attribute));
    if(uniform>=0)field(w,76,10,uint32_t(uniform));
    // A/B/C slot fields descend in the ISA. ADD uses A+C, not A+B.
    const unsigned typeBits[]={55,38,21},indexBits[]={57,40,23};
    const unsigned swizzleBits[]={69,52,35},negateBits[]={71,54,37};
    for(unsigned slot=0;slot<3;++slot)
        for(unsigned lane=0;lane<4;++lane)field(w,swizzleBits[slot]-2*lane,2,lane);
    for(unsigned i=0;i<count;++i) {
        const Source &s=in.source[i];const unsigned slot=(scalar || (in.opcode==Add && i==1))?2:i;
        field(w,typeBits[slot],2,s.bank);
        field(w,indexBits[slot],6,s.bank==Temporary?s.index:0);
        // Replace the default swizzle instead of OR'ing it with the operand.
        for(unsigned lane=0;lane<4;++lane) {
            const unsigned bit=swizzleBits[slot]-2*lane;
            for(unsigned j=0;j<2;++j)w[(bit+j)/32]&=~(1U<<((bit+j)%32));
            field(w,bit,2,(s.swizzle>>(2*lane))&3);
        }
        field(w,negateBits[slot],1,(s.flags&Negate)?1:0);
        field(w,117+slot,1,(s.flags&Absolute)?1:0);
    }
    // GR3D VP_UPLOAD_INST words run most significant first.
    for(unsigned i=0;i<4;++i)output[i]=w[3-i];
    return Encoded;
}
Status decode(const uint32_t *words,Instruction &output) {
    if(!words)return InvalidInstruction;
    Instruction in;memset(&in,0,sizeof(in));
    const unsigned scalarOpcode=readField(words,91,5);
    const bool scalar=scalarOpcode!=0;
    if(scalar && readField(words,86,5))return InvalidInstruction;
    in.opcode=scalar?(0x20U|scalarOpcode):readField(words,86,5);
    in.destination=readField(words,scalar?7U:111U,6);
    in.exportIndex=readField(words,2,5);
    in.flags=(readField(words,0,1)?End:0)|(readField(words,122,1)?Saturate:0)|
        (readField(words,110,1)?WriteCondition:0)|(readField(words,108,1)?IfPositive:0)|
        (readField(words,107,1)?IfZero:0);
    for(unsigned lane=0;lane<4;++lane)in.writeMask|=readField(words,(scalar?20U:16U)-lane,1)<<lane;
    unsigned count;
    switch(in.opcode) {
        case Move:case Fraction:case Floor:case Reciprocal:case ReciprocalSquareRoot:case Log2:case Exp2:count=1;break;
        case Multiply:case Add:case Dot3:case Dot4:case Minimum:case Maximum:
        case LessThan:case GreaterEqual:case Equal:case GreaterThan:case LessEqual:case NotEqual:count=2;break;
        case MultiplyAdd:count=3;break;
        default:return InvalidInstruction;
    }
    const unsigned types[]={55,38,21},indices[]={57,40,23},swizzles[]={69,52,35},negate[]={71,54,37};
    for(unsigned i=0;i<count;++i) {
        Source &s=in.source[i];const unsigned slot=(scalar || (in.opcode==Add && i==1))?2:i;
        s.bank=readField(words,types[slot],2);
        s.index=readField(words,s.bank==Attribute?72:s.bank==Uniform?76:indices[slot],
                         s.bank==Attribute?4:s.bank==Uniform?10:6);
        for(unsigned lane=0;lane<4;++lane)s.swizzle|=readField(words,swizzles[slot]-2*lane,2)<<(2*lane);
        s.flags=(readField(words,negate[slot],1)?Negate:0)|(readField(words,117+slot,1)?Absolute:0);
    }
    uint32_t canonical[4];
    if(encode(in,canonical)!=Encoded || memcmp(canonical,words,sizeof(canonical)))return InvalidInstruction;
    output=in;return Encoded;
}
}
