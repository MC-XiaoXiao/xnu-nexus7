/* SPDX-License-Identifier: BSD-2-Clause
 * Wire facts: original 10B329 native PP streams and PPStreamGetStream.
 * Current ARMv7 GLProgrammability opcode-name table: 0x3989bdf0.
 * No Apple implementation or shader ISA is copied.
 */
#include "Tegra30GLDPP.h"
#include <string.h>
namespace TegraGLDPP {
static uint32_t word(const uint8_t *p) {
    return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
}
static void binding(const uint8_t *p,Binding &b) {
    b.raw[0]=word(p);b.raw[1]=word(p+4);
    b.index=uint16_t(b.raw[1]&0x3fffU);
    b.components=uint8_t(((b.raw[0]>>6)&3)+1);
    b.precision=uint8_t(b.raw[0]&7);
    b.type=uint8_t((b.raw[0]>>3)&7);
    b.constant=(b.raw[0]&0x1000U)!=0;
}
static uint32_t bankCount(const Program &p,uint32_t bank) {
    if(bank==Attribute)return p.attributeCount;
    if(bank==Temporary)return p.temporaryCount;
    if(bank==Parameter)return p.parameterCount;
    if(bank==Output)return p.outputCount;
    return 0;
}
bool comparison(uint8_t opcode) {return opcode>=Equal && opcode<=NotEqual;}
unsigned reductionWidth(const Operation &o) {
    return (o.opcode==Any || o.opcode==All)?o.source[0].components:0U;
}
unsigned dotWidth(const Operation &o) {
    if(o.opcode==Dot3 || o.opcode==HomogeneousDot)return 3;
    if(o.opcode==Dot4)return 4;
    return o.opcode==Dot && o.source[0].components>1?o.source[0].components:0U;
}
unsigned sourceReadMask(const Operation &o,unsigned source) {
    if(o.opcode==Texture)return source?1U:3U;
    if(o.opcode==If)return 1U;
    if(o.opcode==Else || o.opcode==EndIf || o.opcode==Noop || o.opcode==Return)return 0U;
    if(o.opcode==Kill)return 15U;
    if(o.opcode==GuardedKill)return source?15U:1U;
    if(o.opcode==Cross) {
        unsigned mask=0;
        for(unsigned lane=0;lane<3;++lane)if(o.destination.writeMask&(1U<<lane))
            mask|=(1U<<((lane+1)%3))|(1U<<((lane+2)%3));
        return mask;
    }
    if(o.opcode==HomogeneousDot && source==1)return 15U;
    const unsigned dot=dotWidth(o),reduction=reductionWidth(o);
    return dot?(1U<<dot)-1:reduction?(1U<<reduction)-1:o.destination.writeMask;
}
static uint8_t operandType(const Program &p,const Operand &o) {
    return o.bank==Attribute?p.attributes[o.index].type:o.bank==Temporary?p.temporaries[o.index].type:
        o.bank==Parameter?p.parameters[o.index].type:p.outputs[o.index].type;
}
static bool booleanSource(const Program &p,const Operand &s) {
    return operandType(p,s)==Boolean && !s.negate && !s.absolute &&
        (s.bank==Temporary || s.bank==Parameter);
}
bool operationTypes(const Program &p,const Operation &o) {
    if(o.opcode==Return)return true;
    if(o.opcode==If)return o.sourceCount==1 && o.source[0].components==1 && booleanSource(p,o.source[0]);
    if(o.opcode==Else || o.opcode==EndIf || o.opcode==Noop)return !o.sourceCount;
    if(o.opcode==Kill) {
        for(unsigned j=0;j<o.sourceCount;++j)if(operandType(p,o.source[j])!=Float)return false;
        return p.stage==0x8b30U;
    }
    if(o.opcode==GuardedKill) {
        return p.stage==0x8b30U && o.sourceCount>=1 && o.sourceCount<=2 &&
            booleanSource(p,o.source[0]) &&
            (o.sourceCount==1 || operandType(p,o.source[1])==Float);
    }
    const uint8_t destination=operandType(p,o.destination);
    if(o.opcode==SelectValue) {
        return o.sourceCount==3 && o.type==destination &&
            (destination==Float || destination==Boolean) &&
            booleanSource(p,o.source[0]) && operandType(p,o.source[1])==destination &&
            operandType(p,o.source[2])==destination && !o.saturate &&
            (destination!=Boolean || (booleanSource(p,o.source[1]) && booleanSource(p,o.source[2])));
    }
    if(comparison(o.opcode)) {
        if((o.type!=Float && o.type!=Boolean) || destination!=Boolean ||
           o.destination.bank!=Temporary || o.saturate ||
           (o.type==Boolean && o.opcode!=Equal && o.opcode!=NotEqual))return false;
        for(unsigned j=0;j<o.sourceCount;++j) {
            const Operand &s=o.source[j];
            if(operandType(p,s)!=o.type || (o.type==Boolean && !booleanSource(p,s)))return false;
        }
        return true;
    }
    if(o.opcode==Any || o.opcode==All || o.opcode==LogicalNot ||
       o.opcode==LogicalAnd || o.opcode==LogicalOr || o.opcode==LogicalXor) {
        if(o.type!=Boolean || destination!=Boolean || o.destination.bank!=Temporary || o.saturate)return false;
        for(unsigned j=0;j<o.sourceCount;++j)if(!booleanSource(p,o.source[j]))return false;
        return true;
    }
    if(o.opcode==Move || o.opcode==Convert) {
        const uint8_t input=operandType(p,o.source[0]);
        if(o.type!=destination || (destination!=Float && destination!=Boolean) ||
           (input!=Float && input!=Boolean) || (o.opcode==Move && input!=destination) ||
           (destination==Boolean && (o.destination.bank!=Temporary || o.saturate)))return false;
        if(input==Boolean && !booleanSource(p,o.source[0]))return false;
        return true;
    }
    if(o.type!=Float || destination!=Float)return false;
    // Native XPD's fourth result is not part of GLSL cross(vec3,vec3).
    // Do not invent its value or admit a write outside the XYZ result.
    if(o.opcode==Cross && (o.destination.writeMask&8U))return false;
    for(unsigned j=0;j<o.sourceCount;++j) {
        const uint8_t type=operandType(p,o.source[j]);
        if(o.opcode==Texture && j==1) {if(type!=Integer)return false;}
        else if(type!=Float)return false;
    }
    return true;
}
static bool operand(const uint8_t *bytes,Operand &o,bool destination,const Program &p) {
    o.raw[0]=word(bytes);o.raw[1]=word(bytes+4);
    o.index=uint16_t(o.raw[1]>>16);
    // Indirect addressing and lane arrays require a separate lowering path.
    if(o.raw[1]&0xffffU)return false;
    if(destination) {
        o.bank=uint8_t((o.raw[0]>>12)&7);
        if(o.bank!=Temporary && o.bank!=Output)return false;
        const uint32_t known=(7U<<12)|(15U<<15)|(3U<<21)|(255U<<23);
        if(o.raw[0]&~known)return false;
        o.components=uint8_t(((o.raw[0]>>21)&3)+1);
        for(unsigned i=0;i<4;++i) {
            o.swizzle[i]=uint8_t((o.raw[0]>>(23+2*i))&3);
            if(o.raw[0]&(1U<<(18-i)))o.writeMask|=uint8_t(1U<<i);
        }
    } else {
        o.bank=uint8_t((o.raw[0]>>6)&7);
        if(o.bank>Parameter)return false;
        const uint32_t known=0x30U|(7U<<6)|(255U<<9)|(3U<<19);
        if(o.raw[0]&~known)return false;
        o.components=uint8_t(((o.raw[0]>>19)&3)+1);
        o.negate=(o.raw[0]&0x10U)!=0;o.absolute=(o.raw[0]&0x20U)!=0;
        for(unsigned i=0;i<4;++i)o.swizzle[i]=uint8_t((o.raw[0]>>(9+2*i))&3);
    }
    return o.index<bankCount(p,o.bank);
}
Status decode(const void *bytes,size_t length,Program &output) {
    if(!bytes || length<144 || (length&7) || length>0x80000U)return InvalidStream;
    const uint8_t *data=static_cast<const uint8_t *>(bytes);
    Program p;memset(&p,0,sizeof(p));
    for(unsigned i=0;i<36;++i)p.header[i]=word(data+4*i);
    p.stage=p.header[0];p.tokenCount=p.header[6];
    if(p.tokenCount!=length/8)return InvalidStream;
    if(p.stage!=0x8b30U && p.stage!=0x8b31U)return UnsupportedStream;
    if(p.header[10] || p.header[11] || p.header[18] || p.header[20] ||
       p.header[22] || p.header[30] || p.header[32])return UnsupportedStream;
    // Every binding is one 8-byte token in this supported non-array layout.
    const unsigned slots[]={8,12,14,16};
    Binding *tables[]={p.temporaries,p.attributes,p.parameters,p.outputs};
    uint32_t end=18;
    for(unsigned n=0;n<4;++n) {
        const uint32_t count=p.header[slots[n]],offset=p.header[slots[n]+1];
        if(count>MaxBindings)return UnsupportedStream;
        if(offset!=end || count>p.tokenCount-offset)return InvalidStream;
        for(uint32_t j=0;j<count;++j)binding(data+8*(offset+j),tables[n][j]);
        end+=count;
    }
    p.temporaryCount=p.header[8];p.attributeCount=p.header[12];
    p.parameterCount=p.header[14];p.outputCount=p.header[16];
    for(unsigned i=19;i<=25;i+=2)if(p.header[i]!=end)return InvalidStream;
    // Native QuartzCore uses gl_FragData[0], unlike the minimal gl_FragColor
    // fixtures. Its PP contains one ARB_draw_buffers option token, decoded by
    // the original 10B329 disassembler as 0x0c000000/0. No other option, array
    // layout or vertex option is admitted. The fragment backend still requires
    // a single result.color output at index zero.
    if(p.header[24]) {
        if(p.stage!=0x8b30U || p.header[24]!=1)return UnsupportedStream;
        if(end>=p.tokenCount)return InvalidStream;
        if(word(data+8*end)!=0x0c000000U || word(data+8*end+4))return UnsupportedStream;
        ++end;
    }
    if(p.header[27]!=end || p.header[29]!=end)return InvalidStream;
    p.operationCount=p.header[26];p.constantCount=p.header[34];
    if(!p.operationCount || p.operationCount>MaxOperations || p.constantCount>MaxConstants)return UnsupportedStream;
    const uint32_t operationEnd=p.header[31];
    if(operationEnd>=p.tokenCount || p.header[33]!=operationEnd+1 ||
       p.header[35]!=((operationEnd+2)&~1U) ||
       p.header[35]>p.tokenCount ||
       p.constantCount>(p.tokenCount-p.header[35])/2 ||
       p.header[35]+2*p.constantCount!=p.tokenCount)return InvalidStream;
    for(uint32_t i=0;i<p.constantCount;++i)
        for(unsigned lane=0;lane<4;++lane)p.constants[i][lane]=word(data+8*p.header[35]+16*i+4*lane);
    for(uint32_t i=0;i<p.operationCount;++i) {
        if(end>operationEnd || operationEnd-end<2)return InvalidStream;
        Operation &o=p.operations[i];o.raw[0]=word(data+8*end);o.raw[1]=word(data+8*end+4);
        const unsigned operands=o.raw[0]&7;
        if(operands+2>operationEnd-end)return InvalidStream;
        o.opcode=uint8_t((o.raw[0]>>6)&255);o.precision=uint8_t((o.raw[0]>>19)&7);
        o.components=uint8_t(((o.raw[1]>>4)&3)+1);o.type=uint8_t((o.raw[1]>>6)&7);
        o.saturate=(o.raw[1]&0x800U)!=0;
        if(o.opcode==Return) {
            if(operands || i+1!=p.operationCount)return UnsupportedStream;
            if(word(data+8*(end+1)) || word(data+8*(end+1)+4))return UnsupportedStream;
        } else if(o.opcode==If || o.opcode==Else || o.opcode==EndIf || o.opcode==Noop) {
            if(operands!=(o.opcode==If?1U:0U) || i+1==p.operationCount ||
               word(data+8*(end+1)) || word(data+8*(end+1)+4))return UnsupportedStream;
            o.sourceCount=uint8_t(operands);
            if(operands && !operand(data+8*(end+2),o.source[0],false,p))return UnsupportedStream;
        } else if(o.opcode==Kill) {
            // KIL has a branch-condition token in the destination position.
            // A zero condition is unconditional; do not decode it as an
            // output binding. Only zero/one source forms are supported.
            if(p.stage!=0x8b30U || operands>1 || i+1==p.operationCount ||
               word(data+8*(end+1)) || word(data+8*(end+1)+4))return UnsupportedStream;
            o.sourceCount=uint8_t(operands);
            if(operands && !operand(data+8*(end+2),o.source[0],false,p))return UnsupportedStream;
        } else {
            unsigned sources=0;
            switch(o.opcode) {
                case Move:case Convert:case AbsoluteValue:case Ceiling:case Fraction:case Floor:case Sign:
                case Any:case All:case LogicalNot:case Exp2:case Log2:
                case Reciprocal:case SquareRoot:case ReciprocalSquareRoot:sources=1;break;
                case Add:case Subtract:case Multiply:case LogicalAnd:case LogicalOr:case LogicalXor:case Dot:case Dot3:case Dot4:case HomogeneousDot:case Cross:case Minimum:case Maximum:
                case Equal:case GreaterEqual:case GreaterThan:case LessEqual:case LessThan:case NotEqual:
                case Power:case Divide:sources=2;break;
                case Interpolate:case Clamp:case Compare:case MultiplyAdd:sources=3;break;
                case Texture:sources=2;break;
                default:return UnsupportedStream;
            }
            if(operands!=sources+(o.opcode==Texture?1U:0U))return InvalidStream;
            if(i+1==p.operationCount)return UnsupportedStream;
            if(!operand(data+8*(end+1),o.destination,true,p))return UnsupportedStream;
            o.sourceCount=uint8_t(sources);
            for(unsigned j=0;j<sources;++j)
                if(!operand(data+8*(end+2+j),o.source[j],false,p))return UnsupportedStream;
            if(o.opcode==Texture) {
                o.textureConfig[0]=word(data+8*(end+4));o.textureConfig[1]=word(data+8*(end+4)+4);
            }
        }
        end+=operands+2;
    }
    if(end!=operationEnd)return InvalidStream;
    output=p;return Decoded;
}
Status lowerPackedMoves(Program &p) {
    // Validate every move before changing the owned IR. Unknown instruction
    // fields must still fail rather than being erased by normalization.
    for(unsigned i=0;i<p.operationCount;++i) {
        const Operation &o=p.operations[i];if(o.opcode!=Move)continue;
        const Operand &d=o.destination;
        const Binding &b=d.bank==Temporary?p.temporaries[d.index]:p.outputs[d.index];
        if(o.sourceCount!=1 || !d.writeMask || d.components>b.components ||
           (d.writeMask&~((1U<<d.components)-1)) || (d.writeMask&~((1U<<b.components)-1)) ||
           o.raw[1]!=(1U|((uint32_t(o.components)-1)<<4)|(uint32_t(o.type)<<6)|(o.saturate?0x800U:0U)))
            return UnsupportedStream;
        for(unsigned lane=0;lane<4;++lane)
            if((d.writeMask&(1U<<lane)) && d.swizzle[lane]>=o.components)return UnsupportedStream;
    }
    for(unsigned i=0;i<p.operationCount;++i) {
        Operation &o=p.operations[i];if(o.opcode!=Move)continue;
        Operand &d=o.destination;bool packed=d.components!=o.components || (d.writeMask&~((1U<<o.components)-1))!=0;
        for(unsigned lane=0;lane<4;++lane)if(d.swizzle[lane]!=lane)packed=true;
        if(!packed)continue;
        const Operand source=o.source[0];
        for(unsigned lane=0;lane<4;++lane) {
            o.source[0].swizzle[lane]=source.swizzle[d.swizzle[lane]];
            d.swizzle[lane]=uint8_t(lane);
        }
        o.components=d.components=o.source[0].components=4;
        o.raw[1]=(o.raw[1]&~0x30U)|0x30U;
        d.raw[0]=(d.raw[0]&~((3U<<21)|(255U<<23)))|(3U<<21)|(0xe4U<<23);
        o.source[0].raw[0]=(source.raw[0]&~((3U<<19)|(255U<<9)))|(3U<<19);
        for(unsigned lane=0;lane<4;++lane)o.source[0].raw[0]|=uint32_t(o.source[0].swizzle[lane])<<(9+2*lane);
    }
    return Decoded;
}
namespace {
enum { MissingRow=0xffffU,MaxFlowDepth=8,MaxFlowSlots=MaxBindings*2 };
struct FlowState {
    uint16_t rows[MaxFlowSlots];
    uint8_t defined[MaxFlowSlots];
    bool discarded;
};
static Operand rowOperand(unsigned row,unsigned components,unsigned mask=0) {
    Operand o;memset(&o,0,sizeof(o));o.bank=Temporary;o.index=uint16_t(row);
    o.components=uint8_t(components);o.writeMask=uint8_t(mask);
    for(unsigned lane=0;lane<4;++lane)o.swizzle[lane]=uint8_t(lane);
    return o;
}
class FlowLowering {
    const Program &input;
    Program &output;
    unsigned slots;
    uint16_t references[MaxBindings],alternates[MaxOperations],ends[MaxOperations];
    bool failed;
    const Binding &bindingFor(unsigned slot) const {
        return slot<input.temporaryCount?input.temporaries[slot]:input.outputs[slot-input.temporaryCount];
    }
    static void empty(FlowState &s) {
        memset(s.rows,0xff,sizeof(s.rows));memset(s.defined,0,sizeof(s.defined));s.discarded=false;
    }
    void retain(unsigned row) {if(row!=MissingRow)++references[row];}
    void drop(unsigned row) {if(row!=MissingRow)--references[row];}
    void copy(FlowState &to,const FlowState &from) {
        to=from;for(unsigned slot=0;slot<slots;++slot)retain(to.rows[slot]);
    }
    void release(FlowState &s) {
        for(unsigned slot=0;slot<slots;++slot)drop(s.rows[slot]);
        empty(s);
    }
    unsigned allocate(const Binding &type) {
        unsigned row=0;
        for(;row<output.temporaryCount;++row) {
            const Binding &b=output.temporaries[row];
            if(!references[row] && b.type==type.type && b.precision==type.precision &&
               b.components==type.components && !(b.raw[0]&~255U) && !(b.raw[1]&~0x3fffU))break;
        }
        if(row==MaxBindings) {failed=true;return MissingRow;}
        if(row==output.temporaryCount) {
            Binding &b=output.temporaries[output.temporaryCount++];memset(&b,0,sizeof(b));
            b.index=uint16_t(row);b.type=type.type;b.precision=type.precision;b.components=type.components;
            b.raw[0]=uint32_t(b.precision)|(uint32_t(b.type)<<3)|((uint32_t(b.components)-1)<<6);
            b.raw[1]=row;
        }
        references[row]=1;return row;
    }
    unsigned booleanRow() {
        Binding b;memset(&b,0,sizeof(b));b.type=Boolean;b.precision=3;b.components=1;return allocate(b);
    }
    bool emit(Operation o) {
        if(failed || output.operationCount==MaxOperations) {failed=true;return false;}
        const unsigned tokens=o.sourceCount+(o.opcode==Texture?1U:0U);
        const unsigned previous=output.operationCount?output.operations[output.operationCount-1].raw[0]&7U:0U;
        o.raw[0]=tokens|(previous<<3)|(uint32_t(o.opcode)<<6)|
            (!output.operationCount?0x4000U:0U)|(uint32_t(o.precision)<<19)|(o.opcode==Texture?0x28000U:0U);
        if(o.opcode==Return)o.raw[1]=0;
        else if(o.opcode==Kill)o.raw[1]=o.sourceCount?1U:0U;
        else if(o.opcode==GuardedKill)o.raw[1]=o.sourceCount==2?1U:0U;
        else o.raw[1]=1U|((uint32_t(o.components)-1)<<4)|(uint32_t(o.type)<<6)|(o.saturate?0x800U:0U);
        output.operations[output.operationCount++]=o;return true;
    }
    bool move(unsigned destination,const Operand &source,unsigned mask) {
        const Binding &b=output.temporaries[destination];Operation o;memset(&o,0,sizeof(o));
        o.opcode=Move;o.precision=b.precision;o.components=b.components;o.type=b.type;o.sourceCount=1;
        o.destination=rowOperand(destination,b.components,mask);o.source[0]=source;return emit(o);
    }
    bool rewrite(Operand &source,unsigned mask,const FlowState &state) {
        const Binding &b=source.bank==Temporary?input.temporaries[source.index]:
            source.bank==Attribute?input.attributes[source.index]:input.parameters[source.index];
        for(unsigned lane=0;lane<4;++lane)if(mask&(1U<<lane)) {
            const unsigned component=source.swizzle[lane];
            if(component>=b.components || (source.bank==Temporary &&
               !(state.defined[source.index]&(1U<<component))))return false;
        }
        if(source.bank==Temporary) {
            if(state.rows[source.index]==MissingRow)return false;
            source.index=state.rows[source.index];source.raw[1]=uint32_t(source.index)<<16;
        }
        return true;
    }
    bool ordinary(const Operation &original,FlowState &state) {
        Operation o=original;
        for(unsigned j=0;j<o.sourceCount;++j)
            if(!rewrite(o.source[j],sourceReadMask(original,j),state))return false;
        const Operand &d=original.destination;
        const unsigned slot=d.bank==Temporary?d.index:input.temporaryCount+d.index;
        const Binding &b=bindingFor(slot);
        if(!d.writeMask || d.components!=o.components || (d.writeMask&~((1U<<d.components)-1)) ||
           (d.writeMask&~((1U<<b.components)-1)))return false;
        for(unsigned lane=0;lane<4;++lane)if(d.swizzle[lane]!=lane)return false;
        unsigned row=state.rows[slot];
        // Copy on write keeps the branch entry and the sibling branch intact.
        // Within one owned version, ordinary in-place updates retain the
        // backend's existing alias handling rather than growing SSA rows.
        if(row==MissingRow || references[row]>1) {
            const unsigned fresh=allocate(b);if(fresh==MissingRow)return false;
            if(row!=MissingRow && state.defined[slot] &&
               !move(fresh,rowOperand(row,b.components),state.defined[slot]))return false;
            drop(row);row=fresh;state.rows[slot]=uint16_t(row);
        }
        o.destination.bank=Temporary;o.destination.index=uint16_t(row);o.destination.raw[1]=row<<16;
        if(!emit(o))return false;
        state.defined[slot]|=d.writeMask;return true;
    }
    bool alwaysKills(const Operation &o) const {
        if(!o.sourceCount)return true;
        const Operand &s=o.source[0];
        if(s.bank!=Parameter)return false;
        const Binding &b=input.parameters[s.index];
        if(!b.constant || b.type!=Float || b.index>=input.constantCount)return false;
        for(unsigned lane=0;lane<4;++lane) {
            if(s.swizzle[lane]>=b.components)return false;
            const uint32_t bits=input.constants[b.index][s.swizzle[lane]];
            // GLSL discard is emitted with -1. Only fold exact unit values,
            // whose sign survives native F32/F16/F12 storage. A merely
            // negative F32 constant could round/flush to zero at lower PP
            // precision and must retain its ordinary source-KIL path.
            if((bits&0x7fffffffU)!=0x3f800000U)continue;
            const bool negative=(s.absolute?false:bool(bits>>31))!=s.negate;
            if(negative)return true;
        }
        return false;
    }
    bool kill(const Operation &original,FlowState &state,unsigned guard) {
        Operation o=original;
        const bool unconditional=alwaysKills(original);
        if(o.sourceCount && !rewrite(o.source[0],15,state))return false;
        if(guard!=MissingRow) {
            o.opcode=GuardedKill;
            // A known negative unit already kills every active lane.
            // Keep the path guard, without an otherwise unused constant row.
            if(unconditional)o.sourceCount=0;
            if(o.sourceCount)o.source[1]=o.source[0];
            o.source[0]=rowOperand(guard,1);o.source[0].swizzle[1]=o.source[0].swizzle[2]=o.source[0].swizzle[3]=0;
            ++o.sourceCount;
        }
        if(!emit(o))return false;
        if(unconditional)state.discarded=true;
        return true;
    }
    unsigned pathGuard(unsigned outer,unsigned condition,bool invert) {
        if(outer==MissingRow && !invert) {retain(condition);return condition;}
        const unsigned row=booleanRow();if(row==MissingRow)return row;
        Operation o;memset(&o,0,sizeof(o));o.precision=3;o.components=1;o.type=Boolean;
        o.destination=rowOperand(row,1,1);o.source[0]=rowOperand(condition,1);
        if(invert) {o.opcode=LogicalNot;o.sourceCount=1;if(!emit(o))return MissingRow;}
        if(outer!=MissingRow) {
            o.opcode=LogicalAnd;o.sourceCount=2;
            o.source[0]=rowOperand(invert?row:condition,1);o.source[1]=rowOperand(outer,1);
            if(!emit(o))return MissingRow;
        }
        return row;
    }
    bool join(FlowState &state,FlowState &yes,FlowState &no,unsigned condition) {
        release(state);
        if(yes.discarded || no.discarded) {
            if(yes.discarded && no.discarded)state.discarded=true;
            else copy(state,yes.discarded?no:yes);
        }else for(unsigned slot=0;slot<slots;++slot) {
            const unsigned mask=yes.defined[slot]&no.defined[slot];
            if(!mask)continue;
            unsigned row=yes.rows[slot];const Binding &b=bindingFor(slot);
            if(row!=no.rows[slot]) {
                if(references[row]!=1) {row=allocate(b);if(row==MissingRow)return false;}
                else retain(row);
                Operation o;memset(&o,0,sizeof(o));o.opcode=SelectValue;o.type=b.type;
                o.components=b.components;o.precision=b.precision;o.sourceCount=3;
                o.destination=rowOperand(row,b.components,mask);o.source[0]=rowOperand(condition,1);
                for(unsigned lane=0;lane<4;++lane)o.source[0].swizzle[lane]=0;
                o.source[1]=rowOperand(yes.rows[slot],b.components);o.source[2]=rowOperand(no.rows[slot],b.components);
                if(!emit(o))return false;
            }else retain(row);
            state.rows[slot]=uint16_t(row);state.defined[slot]=uint8_t(mask);
        }
        release(yes);release(no);return true;
    }
    bool range(unsigned begin,unsigned end,FlowState &state,unsigned guard,unsigned depth) {
        for(unsigned i=begin;i<end;++i) {
            const Operation &o=input.operations[i];
            if(o.opcode==If) {
                if(depth==MaxFlowDepth)return false;
                Operand source=o.source[0];if(!rewrite(source,1,state))return false;
                for(unsigned lane=1;lane<4;++lane)source.swizzle[lane]=source.swizzle[0];
                const unsigned condition=booleanRow();if(condition==MissingRow || !move(condition,source,1))return false;
                FlowState yes,no;copy(yes,state);
                const unsigned yesGuard=pathGuard(guard,condition,false);
                if(yesGuard==MissingRow || !range(i+1,alternates[i]==MissingRow?ends[i]:alternates[i],yes,yesGuard,depth+1))return false;
                drop(yesGuard);copy(no,state);
                if(alternates[i]!=MissingRow) {
                    const unsigned noGuard=pathGuard(guard,condition,true);
                    if(noGuard==MissingRow || !range(alternates[i]+1,ends[i],no,noGuard,depth+1))return false;
                    drop(noGuard);
                }
                if(!join(state,yes,no,condition))return false;
                drop(condition);i=ends[i];
            }else if(o.opcode==Kill) {if(!kill(o,state,guard))return false;}
            else if(o.opcode!=Noop && o.opcode!=Return) {if(!ordinary(o,state))return false;}
        }
        return true;
    }
public:
    FlowLowering(const Program &in,Program &out):input(in),output(out),slots(in.temporaryCount+in.outputCount),failed(false) {
        memset(references,0,sizeof(references));memset(alternates,0xff,sizeof(alternates));memset(ends,0xff,sizeof(ends));
        output.operationCount=0;
    }
    bool run() {
        unsigned stack[MaxFlowDepth],depth=0,previous=0;
        for(unsigned i=0;i<input.operationCount;++i) {
            const Operation &o=input.operations[i];
            const uint32_t known=7U|0x38U|0x3fc0U|0x4000U|(7U<<19);
            if(((o.raw[0]>>3)&7)!=previous || (!i && !(o.raw[0]&0x4000U)) ||
               (o.raw[0]&~known)!=(o.opcode==Texture?0x28000U:0U))return false;
            previous=o.raw[0]&7;
            if(!operationTypes(input,o))return false;
            if(o.opcode==If) {
                if(depth==MaxFlowDepth || o.precision<1 || o.precision>3 ||
                   (o.raw[1]&0x3ff3U)!=(uint32_t(Boolean)<<6))return false;
                stack[depth++]=i;
            }else if(o.opcode==Else) {
                if(!depth || alternates[stack[depth-1]]!=MissingRow || o.precision || (o.raw[1]&0x3fffU))return false;
                alternates[stack[depth-1]]=uint16_t(i);
            }else if(o.opcode==EndIf) {
                if(!depth || o.precision || o.raw[1])return false;
                const unsigned start=stack[--depth],alternate=alternates[start];ends[start]=uint16_t(i);
                if((input.operations[start].raw[1]>>14)!=(alternate==MissingRow?i+1:alternate+1) ||
                   (alternate!=MissingRow && (input.operations[alternate].raw[1]>>14)!=i+1))return false;
            }else if(o.opcode==Noop || o.opcode==Return) {
                if(o.precision || o.raw[1])return false;
            }else if(o.opcode==Kill) {
                if(o.precision || (o.raw[1]&~1U))return false;
            }else if(o.precision<1 || o.precision>3 ||
                o.raw[1]!=(1U|((uint32_t(o.components)-1)<<4)|(uint32_t(o.type)<<6)|(o.saturate?0x800U:0U)))return false;
        }
        if(depth)return false;
        FlowState state;empty(state);
        if(!range(0,input.operationCount,state,MissingRow,0))return false;
        output.allPathsDiscard=state.discarded;
        for(unsigned i=0;i<input.outputCount;++i) {
            const unsigned slot=input.temporaryCount+i,mask=state.defined[slot];if(!mask)continue;
            const Binding &b=input.outputs[i];Operation o;memset(&o,0,sizeof(o));
            o.opcode=Move;o.type=b.type;o.precision=b.precision;o.components=b.components;o.sourceCount=1;
            o.destination=rowOperand(i,b.components,mask);o.destination.bank=Output;
            o.source[0]=rowOperand(state.rows[slot],b.components);if(!emit(o))return false;
        }
        Operation returned;memset(&returned,0,sizeof(returned));returned.opcode=Return;
        if(!emit(returned))return false;
        output.controlFlowLowered=true;
        release(state);return !failed;
    }
};
}
Status lowerControlFlow(Program &p) {
    bool flow=false;
    for(unsigned i=0;i<p.operationCount;++i)
        if(p.operations[i].opcode==If || p.operations[i].opcode==Else ||
           p.operations[i].opcode==EndIf || p.operations[i].opcode==Noop ||
           p.operations[i].opcode==Kill)flow=true;
    if(!flow)return Decoded;
    Program lowered=p;FlowLowering lowering(p,lowered);
    if(!lowering.run())return UnsupportedStream;
    p=lowered;return Decoded;
}
}
