/* SPDX-License-Identifier: BSD-2-Clause
 * Tegra30 register/ISA layouts from Grate
 * ce8c4d2c62880ee5ffab90fd5f4c0554d4dbcc6d, tgr_3d.xml.h,
 * vpe_vliw.h, fragment_asm.h and grate-3d.c. Explicit field checks.
 */
#include "Tegra30GPUProgram.h"
#include "Tegra30VPE.h"
#include <string.h>
namespace TegraGPUProgram {
namespace VP=TegraGLDVPE;
namespace V=TegraGLDVertex;
namespace F=TegraGLDFragment;
namespace S=TegraGLDShader;
static bool finite(uint32_t n) {return (n&0x7f800000U)!=0x7f800000U;}
static bool fp20(uint32_t n) {unsigned e=(n>>13)&63;return !(n&~0xfffffU) && (!n || (e && e!=63));}
static Status vertexUniforms(const V::Program &p,const S::UniformBindings &u) {
    if(p.parameterCount>V::MaxParameters)return InvalidProgram;
    if(u.stage || u.vertexCount!=p.parameterCount || u.fragmentCount || u.samplerCount)return InvalidUniforms;
    for(unsigned i=0;i<p.parameterCount;++i) {
        const V::Parameter &b=p.parameters[i];
        if((b.constant&~V::ParameterFlagMask) || b.index>=1024 || !b.components || b.components>4 ||
           b.minimumPrecision<1 || b.minimumPrecision>3)return InvalidProgram;
        for(unsigned lane=0;lane<4;++lane) {
            uint32_t bits=u.vertex[i][lane];
            if(!finite(bits) || (lane>=b.components && bits) ||
               ((b.constant&V::Constant) && lane<b.components && bits!=b.value[lane]) ||
               ((b.constant&V::Boolean) && bits && bits!=0x3f800000U))return InvalidUniforms;
        }
    }
    return Valid;
}
static Status vertex(const V::Program &p,const S::UniformBindings &u,Layout &l) {
    if(!p.instructionCount || p.instructionCount>V::MaxInstructions || p.attributeMask>0xffff ||
       p.parameterCount>V::MaxParameters || p.temporaryCount>32 ||
       !p.outputCount || p.outputCount>V::MaxOutputs || p.arithmeticPrecision!=32)return InvalidProgram;
    Status status=vertexUniforms(p,u);if(status!=Valid)return status;
    uint8_t components[16]={0},written[16]={0},defined[32]={0},conditionDefined=0;
    for(unsigned i=0;i<p.outputCount;++i) {
        const V::Output &o=p.outputs[i];
        if(!o.components || o.components>4 || o.minimumPrecision<1 || o.minimumPrecision>3 ||
           o.exportIndex>=16 || components[o.exportIndex])return InvalidProgram;
        if(o.semantic==1) {if(o.index || o.exportIndex || o.components!=4)return InvalidProgram;}
        else if((o.semantic!=6 && o.semantic!=9) || o.index>=8 || o.exportIndex!=7+o.index)return InvalidProgram;
        components[o.exportIndex]=uint8_t(o.components);l.vertexOutputMask|=1U<<o.exportIndex;
    }
    if(!components[0])return InvalidProgram;
    for(unsigned i=0;i<p.instructionCount;++i) {
        VP::Instruction in;
        if(VP::decode(p.words[i],in)!=VP::Encoded || bool(in.flags&VP::End)!=(i+1==p.instructionCount))return InvalidProgram;
        unsigned sources;
        switch(in.opcode) {
            case VP::Move:case VP::Fraction:case VP::Floor:
            case VP::Reciprocal:case VP::ReciprocalSquareRoot:case VP::Log2:case VP::Exp2:sources=1;break;
            case VP::Multiply:case VP::Add:case VP::Minimum:case VP::Maximum:case VP::Dot3:case VP::Dot4:
            case VP::LessThan:case VP::GreaterEqual:case VP::Equal:case VP::GreaterThan:
            case VP::LessEqual:case VP::NotEqual:sources=2;break;
            case VP::MultiplyAdd:sources=3;break;
            default:return InvalidProgram;
        }
        if(in.exportIndex==VP::NoExport) {
            if(in.destination>=p.temporaryCount)return InvalidProgram;
        } else if(in.destination!=VP::Discard || !components[in.exportIndex] ||
                  (in.writeMask&~((1U<<components[in.exportIndex])-1)))return InvalidProgram;
        if(in.flags&(VP::IfPositive|VP::IfZero)) {
            // An inactive predicate cannot initialize a temporary. The
            // compiler primes its selection scratch with the SLT mask first.
            if((conditionDefined&in.writeMask)!=in.writeMask ||
               (defined[in.destination]&in.writeMask)!=in.writeMask)return InvalidProgram;
        }
        const unsigned readMask=VP::isScalarMath(in.opcode)?1U:
            in.opcode==VP::Dot3?7U:in.opcode==VP::Dot4?15U:in.writeMask;
        for(unsigned j=0;j<sources;++j) {
            const VP::Source &s=in.source[j];unsigned available=15;
            if(s.bank==VP::Temporary) {
                if(s.index>=p.temporaryCount)return InvalidProgram;available=defined[s.index];
            } else if(s.bank==VP::Attribute) {
                if(!(p.attributeMask&(1U<<s.index)))return InvalidProgram;l.attributeMask|=1U<<s.index;
            } else {
                if(s.index>=p.parameterCount)return InvalidProgram;
                // Reserved spill loads copy all four lanes, including the
                // zero-filled tail already checked in the owned binding.
            }
            for(unsigned lane=0;lane<4;++lane)
                if((readMask&(1U<<lane)) && !(available&(1U<<((s.swizzle>>(2*lane))&3))))return InvalidProgram;
        }
        if(in.flags&VP::WriteCondition)conditionDefined=uint8_t(in.writeMask);
        if(in.exportIndex==VP::NoExport) {
            if(!(in.flags&(VP::IfPositive|VP::IfZero)))defined[in.destination]|=uint8_t(in.writeMask);
        }
        else written[in.exportIndex]|=uint8_t(in.writeMask);
    }
    for(unsigned i=0;i<16;++i)if(components[i] && written[i]!=((1U<<components[i])-1))return InvalidProgram;
    return Valid;
}
static uint32_t operand(uint64_t inst,unsigned shift) {return uint32_t((inst>>shift)&0x1fffU);}
static uint64_t opaqueAlphaStore(unsigned destination) {
    return (uint64_t(0x7e8U)<<32)|(uint64_t(0x7e8U)<<19)|(uint64_t(0x7c8U)<<6)|
        (uint64_t(2)<<45)|(uint64_t(destination)<<47)|(uint64_t(1)<<56);
}
static bool source(uint32_t value,const F::Program &p,const uint8_t *defined) {
    // Operand bit0 and bit4 are unsupported scaling/encoding controls.
    if(value&0x11U)return false;
    unsigned reg=value>>6,high=(value>>5)&1,fixed=(value>>3)&1;
    // Exact #0/#1/-#1 only; absolute and negative-zero controls are excluded.
    if(reg==31)return fixed && !(value&4U) && (!(value&2U) || high);
    if(reg>=32)return reg<32+p.uniformCount && !fixed && !high;
    if(reg>=4 && (reg<16 || reg>=16+p.temporaryScalars))return false;
    // 4 means an initialized FP20 value; low bits mean initialized FX10 halves.
    return fixed?(defined[reg]&(1U<<high))!=0:(!high && defined[reg]==4);
}
static bool arithmetic(const uint32_t *words,const F::Program &p,uint8_t *defined,bool store,unsigned storeBase=2) {
    const uint64_t mask=(uint64_t(0x1fff)<<32)|(uint64_t(0x1fff)<<19)|(uint64_t(0x1fff)<<6)|
        (uint64_t(3)<<45)|(uint64_t(127)<<47)|(uint64_t(3)<<54)|(uint64_t(1)<<56)|(uint64_t(3)<<62);
    const unsigned packetBase=(words[0]>>15)&127U;
    bool packetPack=!store && (packetBase==0 || packetBase==2);
    for(unsigned lane=0;lane<4 && packetPack;++lane) {
        const uint64_t inst=(uint64_t(words[2*lane])<<32)|words[2*lane+1];
        if(((inst>>47)&127U)!=packetBase+lane/2 || ((inst>>45)&3U)!=(1U<<(lane&1)) ||
           bool(inst&(uint64_t(1)<<56))!=(packetBase==0) || (inst>>62) || ((inst>>54)&3U))packetPack=false;
    }
    uint8_t before[32];memcpy(before,defined,sizeof(before));
    const unsigned packBase=store?storeBase:packetBase;
    if(store || packetPack)defined[packBase]=defined[packBase+1]=0;
    for(unsigned lane=0;lane<4;++lane) {
        const uint64_t inst=(uint64_t(words[2*lane])<<32)|words[2*lane+1];
        if(!store && words[2*lane]==0x000f87c8U && words[2*lane+1]==0x3e41f200U)continue;
        unsigned destination=unsigned((inst>>47)&127),writeMask=unsigned((inst>>45)&3);
        const unsigned opcode=unsigned(inst>>62);
        const unsigned condition=unsigned((inst>>54)&3U);
        // Canonical componentwise MIN/MAX use exact one in rB. CMP selects
        // rB or rC with implicit rD=one; explicit rD controls remain outside
        // the allowed mask. Stores stay MAD/MOV and target reads use their
        // separate exact-word whitelist.
        if((store && (opcode || condition)) || ((opcode==1 || opcode==2) && operand(inst,19)!=0x7e8U))return false;
        // Result classification is limited to unsaturated MAD(A,#1,C),
        // covering unary zero tests and comparison differences. Exact one
        // in B excludes arbitrary products; normal operand checks bound A/C.
        // All scaling, accumulation, special condition banks and DW/kill
        // condition writes remain excluded from this canonical subset.
        if(condition && (opcode || writeMask!=3 || (inst&(uint64_t(1)<<56)) ||
           operand(inst,19)!=0x7e8U))return false;
        const uint8_t *inputs=(store || packetPack)?before:defined;
        if((inst&~mask) || !source(operand(inst,32),p,inputs) ||
           !source(operand(inst,19),p,inputs) || !source(operand(inst,6),p,inputs))return false;
        if(destination==76) {
            // Sticky KILL is a side effect, never a temporary definition.
            // CMP(A,#1,#0) tests a negative source. MAD(A,B,#0) gates an
            // already classified sign with the normalized active path, or
            // directly writes an unconditional-discard path predicate.
            // Both sources were bounded/defined above. Neither form may
            // classify, saturate, read a target, or write inside a DW store.
            if(store || (opcode!=0 && opcode!=3) || condition || writeMask!=3 ||
               (inst&(uint64_t(1)<<56)) || operand(inst,6)!=0x7c8U ||
               (opcode==3 && operand(inst,19)!=0x7e8U))return false;
            continue;
        }
        if(store || packetPack) {
            if(destination!=packBase+lane/2 || writeMask!=(1U<<(lane&1)) ||
               ((store || packBase==0) && !(inst&(uint64_t(1)<<56))))return false;
            // Packing r0..r3 in place may preserve the other FX10 half, but
            // must never destroy an FP20 source needed by a later scalar.
            for(unsigned next=lane+1;next<4;++next) {
                const uint64_t later=(uint64_t(words[2*next])<<32)|words[2*next+1];
                for(unsigned s=0;s<3;++s) {
                    const uint32_t value=operand(later,s==0?32:s==1?19:6);
                    if((value>>6)!=destination)continue;
                    if(!(value&8U) || (writeMask&(1U<<((value>>5)&1U))))return false;
                }
            }
            defined[destination]|=uint8_t(writeMask);
        } else {
            if(writeMask!=3 || (destination!=0 && destination!=1 &&
               (destination<16 || destination>=16+p.temporaryScalars)))return false;
            defined[destination]=4;
        }
    }
    return true;
}
static bool targetArithmetic(const uint32_t *words,const uint8_t *defined) {
    if(defined[0]!=3 || defined[1]!=3 || defined[2]!=3 || defined[3]!=3)return false;
    for(unsigned lane=0;lane<4;++lane) {
        const uint32_t a=((2+lane/2)<<6)|((lane&1)<<5)|0xaU; // -dst FX10
        const uint32_t b=0x78U; // source r1.h minus one
        const uint32_t c=((lane/2)<<6)|((lane&1)<<5)|8U;
        const uint64_t expected=(uint64_t(a)<<32)|(uint64_t(b)<<19)|(uint64_t(c)<<6)|
            (uint64_t(1U<<(lane&1))<<45)|(uint64_t(lane/2)<<47)|(uint64_t(1)<<56);
        const uint64_t moveControl=(uint64_t(0x7e8U)<<19)|(uint64_t(0x7c8U)<<6)|
            (uint64_t(1U<<(lane&1))<<45)|(uint64_t(lane/2)<<47)|(uint64_t(1)<<56);
        const uint64_t copySource=(uint64_t(c)<<32)|moveControl;
        const uint64_t keepTarget=(uint64_t(((2+lane/2)<<6)|((lane&1)<<5)|8U)<<32)|moveControl;
        const uint64_t instruction=(uint64_t(words[2*lane])<<32)|words[2*lane+1];
        const uint64_t sourceAlpha=expected|0x15U; // rD = unmodified source alpha
        const uint32_t destination=((2+lane/2)<<6)|((lane&1)<<5)|8U;
        const uint64_t control=(uint64_t(1U<<(lane&1))<<45)|(uint64_t(lane/2)<<47)|(uint64_t(1)<<56);
        const uint64_t add=(uint64_t(destination)<<32)|(uint64_t(0x7e8U)<<19)|(uint64_t(c)<<6)|control;
        const uint64_t subtract=(uint64_t(c)<<32)|(uint64_t(0x7e8U)<<19)|(uint64_t(destination|2U)<<6)|control;
        const uint64_t reverseSubtract=(uint64_t(destination)<<32)|(uint64_t(0x7e8U)<<19)|(uint64_t(c|2U)<<6)|control;
        const uint64_t alphaAdd=(uint64_t(c)<<32)|(uint64_t(0x68U)<<19)|(uint64_t(destination)<<6)|control;
        const uint64_t screen=(uint64_t(a)<<32)|(uint64_t(c|0x10U)<<19)|(uint64_t(c)<<6)|control;
        const uint64_t destinationOver=(uint64_t(c|2U)<<32)|(uint64_t(0xf8U)<<19)|(uint64_t(destination)<<6)|control;
        const uint64_t sourceIn=(uint64_t(c)<<32)|(uint64_t(0xe8U)<<19)|(uint64_t(0x7c8U)<<6)|control;
        const uint64_t sourceOut=(uint64_t(c|2U)<<32)|(uint64_t(0xf8U)<<19)|(uint64_t(0x7c8U)<<6)|control;
        const uint64_t destinationIn=(uint64_t(destination)<<32)|(uint64_t(0x68U)<<19)|(uint64_t(0x7c8U)<<6)|control;
        const uint64_t destinationOut=(uint64_t(a)<<32)|(uint64_t(0x78U)<<19)|(uint64_t(0x7c8U)<<6)|control;
        const uint64_t clear=(uint64_t(0x7c8U)<<32)|moveControl;
        const uint64_t multiply=(uint64_t(c)<<32)|(uint64_t(destination)<<19)|(uint64_t(0x7c8U)<<6)|control;
        const uint64_t extrema=(uint64_t(c)<<32)|(uint64_t(0x7e8U)<<19)|(uint64_t(destination)<<6)|control;
        const uint64_t minimum=extrema|(uint64_t(1)<<62),maximum=extrema|(uint64_t(2)<<62);
        if(lane==3 && instruction==opaqueAlphaStore(1))continue;
        // Whitelist only these exact operations on the current target pixel.
        // No arbitrary PSEQ address/register operation is accepted.
        if(instruction!=expected && instruction!=sourceAlpha && instruction!=copySource && instruction!=keepTarget &&
           instruction!=add && instruction!=subtract && instruction!=reverseSubtract &&
           instruction!=alphaAdd && instruction!=screen && instruction!=destinationOver &&
           instruction!=sourceIn && instruction!=sourceOut && instruction!=destinationIn && instruction!=destinationOut &&
           instruction!=clear && instruction!=multiply && instruction!=minimum && instruction!=maximum)return false;
    }
    return true;
}
static bool targetValue(uint32_t value,const F::Program &p,bool scratch,bool minusOne) {
    if((value&1U) || (!minusOne && (value&16U)))return false;
    const unsigned reg=value>>6,high=(value>>5)&1U,fixed=(value>>3)&1U;
    if(reg==31)return fixed && !(value&4U) && (!(value&2U) || high);
    if(reg<4)return fixed; // initialized FX10 source/authorized target pixel.
    if(reg>=32)return reg<32+p.uniformCount && !fixed && !high && !(value&16U);
    return scratch && reg>=16 && reg<20 && !fixed && !high && !(value&16U);
}
static bool generalTargetOutput(const uint32_t *last,const F::Program &p) {
    const uint64_t mask=(uint64_t(0x1fff)<<32)|(uint64_t(0x1fff)<<19)|(uint64_t(0x1fff)<<6)|
        (uint64_t(3)<<45)|(uint64_t(31)<<47)|(uint64_t(1)<<56)|(uint64_t(3)<<62);
    for(unsigned lane=0;lane<4;++lane) {
        const uint64_t output=(uint64_t(last[2*lane])<<32)|last[2*lane+1];
        const unsigned opcode=unsigned(output>>62);
        if((output&~mask) || opcode==3 || ((output>>47)&31U)!=lane/2 ||
           ((output>>45)&3U)!=(1U<<(lane&1)) || !(output&(uint64_t(1)<<56)) ||
           ((opcode==1 || opcode==2) && operand(output,19)!=0x7e8U) ||
           !targetValue(operand(output,32),p,true,false) ||
           !targetValue(operand(output,19),p,true,true) ||
           !targetValue(operand(output,6),p,true,false))return false;
    }
    return true;
}
static bool targetProducts(const uint32_t *first,const F::Program &p,bool scratch) {
    const uint64_t mask=(uint64_t(0x1fff)<<32)|(uint64_t(0x1fff)<<19)|(uint64_t(0x1fff)<<6)|
        (uint64_t(3)<<45)|(uint64_t(31)<<47);
    for(unsigned lane=0;lane<4;++lane) {
        const uint64_t product=(uint64_t(first[2*lane])<<32)|first[2*lane+1];
        if((product&~mask) || ((product>>47)&31U)!=16+lane || ((product>>45)&3U)!=3 ||
           operand(product,6)!=0x7c8U || !targetValue(operand(product,32),p,false,false) ||
           !targetValue(operand(product,19),p,scratch,true))return false;
    }
    return true;
}
static bool generalTargetPair(const uint32_t *first,const uint32_t *last,const F::Program &p) {
    return targetProducts(first,p,false) && generalTargetOutput(last,p);
}
static bool saturatedTargetPrefix(const uint32_t (*groups)[8],const F::Program &p) {
    for(unsigned lane=0;lane<4;++lane) {
        const uint64_t control=(uint64_t(3)<<45)|(uint64_t(16+lane)<<47);
        const uint64_t complement=(uint64_t(0xeaU)<<32)|(uint64_t(0x7e8U)<<19)|
            (uint64_t(0x7e8U)<<6)|control; //1-Da in FP20 g0..g3.
        const uint64_t minimum=(uint64_t(0x68U)<<32)|(uint64_t(0x7e8U)<<19)|
            (uint64_t((16+lane)<<6)<<6)|control|(uint64_t(1)<<62);
        const uint64_t first=(uint64_t(groups[0][2*lane])<<32)|groups[0][2*lane+1];
        const uint64_t second=(uint64_t(groups[1][2*lane])<<32)|groups[1][2*lane+1];
        if(first!=complement || second!=minimum)return false;
    }
    return targetProducts(groups[2],p,true);
}
static bool targetPairArithmetic(const uint32_t *first,const uint32_t *last,const uint8_t *defined,const F::Program &p) {
    if(defined[0]!=3 || defined[1]!=3 || defined[2]!=3 || defined[3]!=3)return false;
    if(generalTargetPair(first,last,p))return true;
    for(unsigned lane=0;lane<4;++lane) {
        const uint32_t source=((lane/2)<<6)|((lane&1)<<5)|8U;
        const uint32_t destination=((2+lane/2)<<6)|((lane&1)<<5)|8U;
        const uint32_t scratch=(16+lane)<<6;
        const uint64_t productControl=(uint64_t(3)<<45)|(uint64_t(16+lane)<<47);
        const uint64_t outputControl=(uint64_t(1U<<(lane&1))<<45)|
            (uint64_t(lane/2)<<47)|(uint64_t(1)<<56);
        const uint64_t sourceOut=(uint64_t(source|2U)<<32)|(uint64_t(0xf8U)<<19)|
            (uint64_t(0x7c8U)<<6)|productControl;
        const uint64_t destinationOut=(uint64_t(destination|2U)<<32)|(uint64_t(0x78U)<<19)|
            (uint64_t(0x7c8U)<<6)|productControl;
        const uint64_t sourceIn=(uint64_t(source)<<32)|(uint64_t(0xe8U)<<19)|
            (uint64_t(scratch)<<6)|outputControl;
        const uint64_t destinationIn=(uint64_t(destination)<<32)|(uint64_t(0x68U)<<19)|
            (uint64_t(scratch)<<6)|outputControl;
        const uint64_t sourceOutSum=(uint64_t(source|2U)<<32)|(uint64_t(0xf8U)<<19)|
            (uint64_t(scratch)<<6)|outputControl;
        const uint64_t multiplySum=(uint64_t(source)<<32)|(uint64_t(destination)<<19)|
            (uint64_t(scratch)<<6)|outputControl;
        const uint64_t sourceSum=(uint64_t(source)<<32)|(uint64_t(0x7e8U)<<19)|
            (uint64_t(scratch)<<6)|outputControl;
        const uint64_t moveControl=(uint64_t(0x7e8U)<<19)|(uint64_t(0x7c8U)<<6)|outputControl;
        const uint64_t copySource=(uint64_t(source)<<32)|moveControl;
        const uint64_t keepTarget=(uint64_t(destination)<<32)|moveControl;
        const uint64_t product=(uint64_t(first[2*lane])<<32)|first[2*lane+1];
        const uint64_t output=(uint64_t(last[2*lane])<<32)|last[2*lane+1];
        // Exactly atop, xor and destination-color multiply-over, plus alpha/color-mask
        // copies. Scratch lives only in this final execution after PSEQ;
        // neither group may change addressing, uniforms or texture state.
        if(product!=sourceOut && product!=destinationOut)return false;
        if(output==copySource || output==keepTarget || (lane==3 && output==opaqueAlphaStore(1)))continue;
        if(product==sourceOut && output==destinationIn)continue;
        if(product==destinationOut && (output==sourceIn || output==sourceOutSum || output==multiplySum ||
            (lane==3 && output==sourceSum)))continue;
        return false;
    }
    return true;
}
static Status fragmentUniforms(const F::Program &p,const S::UniformBindings &u) {
    if(p.uniformCount>F::MaxUniforms || p.samplerCount>F::MaxSamplers)return InvalidProgram;
    if(u.stage!=4 || u.vertexCount || u.fragmentCount!=p.uniformCount || u.samplerCount!=p.samplerCount)return InvalidUniforms;
    for(unsigned i=0;i<p.uniformCount;++i) {
        const F::Uniform &b=p.uniforms[i];
        const bool boolean=(b.constant&F::Boolean)!=0;
        if((b.constant&~F::UniformFlagMask) || b.index>=1024 || b.component>3 ||
           b.minimumPrecision<(boolean?1U:2U) || b.minimumPrecision>3)return InvalidProgram;
        if(!fp20(u.fragment[i]) || ((b.constant&F::Constant) && u.fragment[i]!=b.bits) ||
           (boolean && u.fragment[i] && u.fragment[i]!=F::BooleanOne))return InvalidUniforms;
    }
    for(unsigned i=0;i<p.samplerCount;++i) {
        if(p.samplers[i].unit!=i || p.samplers[i].index>=1024)return InvalidProgram;
        if(u.samplerUnits[i]>=F::MaxSamplers)return InvalidUniforms;
    }
    return Valid;
}
static Status fragment(const F::Program &p,const S::UniformBindings &u,Layout &l) {
    if(!p.batchCount || p.batchCount>F::MaxBatches || p.mfuCount>F::MaxBatches ||
       !p.aluCount || p.aluCount>F::MaxBatches ||
       p.uniformCount>F::MaxUniforms || p.samplerCount>F::MaxSamplers ||
       p.attributeCount>F::MaxAttributes || p.temporaryScalars<4 || p.temporaryScalars>8)return InvalidProgram;
    const bool deferred=p.batchCount>=2 && !p.batches[p.batchCount-1].pseq &&
        p.batches[p.batchCount-2].pseq==0x0081000aU;
    const bool targetRead=deferred || p.batches[p.batchCount-1].pseq==0x0081000aU;
    if(p.pseqToDW!=(targetRead?p.batchCount:p.batchCount-1) ||
       (targetRead && p.batchCount<(deferred?3U:2U)))return InvalidProgram;
    Status status=fragmentUniforms(p,u);if(status!=Valid)return status;
    uint32_t attributeMask=0;
    for(unsigned i=0;i<p.attributeCount;++i) {
        const F::Attribute &a=p.attributes[i];
        const bool packed=(a.tram&F::InterpolationFX10ZW)!=0;
        if((a.tram&~F::InterpolationFX10ZW)!=i || a.index>=8 || !a.components || a.components>4 || a.minimumPrecision<1 ||
           (packed && (a.components!=4 || a.minimumPrecision!=3)) ||
           a.minimumPrecision>3 || (attributeMask&(1U<<a.index)))return InvalidProgram;
        attributeMask|=1U<<a.index;
    }
    uint8_t defined[32]={0};unsigned mfu=0,alu=0;bool exponentPending=false;
    for(unsigned i=0;i<p.batchCount;++i) {
        const F::Batch &b=p.batches[i];const bool last=i+1==p.batchCount;
        if(exponentPending && !b.mfuSchedule)return InvalidProgram;
        const bool targetStore=targetRead && last;
        const bool targetFetch=targetRead && i+(deferred?2U:1U)==p.batchCount;
        const bool pack=targetRead && i+(deferred?3U:2U)==p.batchCount;
        if(b.pseq!=(targetFetch?0x0081000aU:0) || b.complement ||
           b.dw!=(last?(targetRead?0x20005U:0x28005U):0))return InvalidProgram;
        if((pack || targetStore || targetFetch) && (b.mfuSchedule || b.texture || !b.aluSchedule))return InvalidProgram;
        if(targetFetch)defined[2]=defined[3]=3; // only authorized current rt1 pixel
        if(b.mfuSchedule) {
            if(mfu>=p.mfuCount || b.mfuSchedule!=((mfu<<2)|1) || b.texture || b.aluSchedule || b.dw)return InvalidProgram;
            const uint64_t inst=(uint64_t(p.mfu[mfu][0])<<32)|p.mfu[mfu][1];bool found=false;
            const bool finishExponent=inst==(uint64_t(4)<<54);
            if(exponentPending!=finishExponent)return InvalidProgram;
            if(inst==(uint64_t(1)<<54) || inst==(uint64_t(2)<<54) || inst==(uint64_t(3)<<54) ||
               finishExponent || inst==(uint64_t(5)<<54) || inst==(uint64_t(8)<<54) || inst==(uint64_t(9)<<54)) {
                // Canonical SFU r0, no TRAM/MUL/reserved fields. Input
                // must already have a validated FP20 value.
                if(defined[0]!=4)return InvalidProgram;
                // PREEX2 must be followed immediately by standalone EX2,
                // with no ALU/TEX/interpolation/store allowed in between.
                exponentPending=inst==(uint64_t(9)<<54);
                found=true;
            }
            for(unsigned j=0;!found && j<p.attributeCount;++j) {
                const F::Attribute &a=p.attributes[j];
                const bool packed=(a.tram&F::InterpolationFX10ZW)!=0;
                uint64_t canonical=(uint64_t(4)<<58)|(uint64_t(1)<<54)|(uint64_t(0x1ca)<<43)|(uint64_t(0x1ba)<<32);
                if(packed)for(unsigned lane=2;lane<4;++lane)canonical|=uint64_t((j<<3)|4)<<(7*lane);
                else for(unsigned lane=0;lane<a.components;++lane)canonical|=uint64_t((j<<3)|2)<<(7*lane);
                if(inst==canonical) {
                    // IPL NOP lanes preserve this pixel's packet contents.
                    if(packed)defined[2]=defined[3]=3;
                    else for(unsigned lane=0;lane<a.components;++lane)defined[lane]=4;
                    found=true;break;
                }
            }
            if(!found)return InvalidProgram;++mfu;
        }
        if(b.texture) {
            const unsigned unit=b.texture&15;
            const unsigned destination=(b.texture&0x20U)?2U:0U;
            if((b.texture&~0x2fU)!=0x400U || unit>=p.samplerCount || defined[0]!=4 || defined[1]!=4 ||
               b.mfuSchedule || !b.aluSchedule || last)return InvalidProgram;
            l.samplerMask|=1U<<unit;defined[destination]=defined[destination+1]=3;
        }
        if(b.aluSchedule) {
            unsigned count=b.aluSchedule&3U;
            if(alu>=p.aluCount || b.aluSchedule!=((alu<<2)|count) ||
               (count!=1 && !(targetStore && !deferred && count==2) && !(targetFetch && deferred && count==3)) ||
               count>p.aluCount-alu)return InvalidProgram;
            if(targetStore) {
                if(deferred) {
                    if(count!=1 || defined[16]!=4 || defined[17]!=4 || defined[18]!=4 || defined[19]!=4 ||
                       !generalTargetOutput(p.alu[alu],p))return InvalidProgram;
                }else if(count==2) {if(!targetPairArithmetic(p.alu[alu],p.alu[alu+1],defined,p))return InvalidProgram;}
                else if(!targetArithmetic(p.alu[alu],defined))return InvalidProgram;
            }else if(targetFetch) {
                if(count!=3 || defined[0]!=3 || defined[1]!=3 || !saturatedTargetPrefix(p.alu+alu,p))return InvalidProgram;
                defined[16]=defined[17]=defined[18]=defined[19]=4;
            }else if(!arithmetic(p.alu[alu],p,defined,last || pack,pack?0:2))return InvalidProgram;
            alu+=count;
        } else if(!b.mfuSchedule || last)return InvalidProgram;
    }
    const unsigned result=targetRead?0:2;
    return !exponentPending && mfu==p.mfuCount && alu==p.aluCount && defined[result]==3 && defined[result+1]==3?Valid:InvalidProgram;
}
static bool link(const V::Program &v,const F::Program &f,Layout &l,uint32_t *words) {
    for(unsigned i=0;i<f.attributeCount;++i) {
        const F::Attribute &a=f.attributes[i];const V::Output *output=0;
        for(unsigned j=0;j<v.outputCount;++j)if((v.outputs[j].semantic==6 || v.outputs[j].semantic==9) && v.outputs[j].index==a.index)output=&v.outputs[j];
        if(!output || output->components<a.components)return false;
        unsigned rank=0;for(unsigned bit=0;bit<output->exportIndex;++bit)if(l.vertexOutputMask&(1U<<bit))++rank;
        words[2*i]=(rank<<3)|(i<<9);words[2*i+1]=0x3210;
        if(a.tram&F::InterpolationFX10ZW)words[2*i+1]=0xb7a6U;
        else for(unsigned lane=0;lane<a.components;++lane)words[2*i+1]|=3U<<(4*lane+2);
    }
    l.linkCount=f.attributeCount?f.attributeCount:1;l.tramRows=l.linkCount;
    if(!f.attributeCount){words[0]=0;words[1]=0x3210;}
    return true;
}
class Writer {
public:
    uint32_t *words;unsigned count;
    Writer(uint32_t *p):words(p),count(0){}
    void put(uint32_t word) {if(words)words[count]=word;++count;}
    void imm(unsigned reg,unsigned value) {put(0x40000000U|(reg<<16)|value);}
    void incr(unsigned reg,unsigned n) {put(0x10000000U|(reg<<16)|n);}
    void nonincr(unsigned reg,unsigned n) {put(0x20000000U|(reg<<16)|n);}
    void one(unsigned reg,uint32_t value) {incr(reg,1);put(value);}
};
struct FragmentSchedule {
    F::Batch batches[F::MaxBatches];
    unsigned count;
    static unsigned rowWrites(const F::Program &p,const F::Batch &b) {
        unsigned rows=0;
        for(unsigned i=0;i<(b.aluSchedule&3U);++i)for(unsigned lane=0;lane<4;++lane) {
            const uint32_t *w=p.alu[(b.aluSchedule>>2)+i]+2*lane;
            const uint64_t inst=(uint64_t(w[0])<<32)|w[1];const unsigned destination=(inst>>47)&127U;
            if(destination<4 && ((inst>>45)&3U))rows|=1U<<destination;
        }
        return rows;
    }
    static unsigned rowReads(const F::Program &p,const F::Batch &b) {
        unsigned rows=0;
        for(unsigned i=0;i<(b.aluSchedule&3U);++i)for(unsigned lane=0;lane<4;++lane) {
            const uint32_t *w=p.alu[(b.aluSchedule>>2)+i]+2*lane;
            const uint64_t inst=(uint64_t(w[0])<<32)|w[1];
            for(unsigned s=0;s<3;++s) {unsigned reg=operand(inst,s==0?32:s==1?19:6)>>6;if(reg<4)rows|=1U<<reg;}
        }
        return rows;
    }
    explicit FragmentSchedule(const F::Program &p):count(0) {
        for(unsigned i=0;i<p.batchCount;++i) {
            const F::Batch &b=p.batches[i];
            F::Batch *previous=count?&batches[count-1]:0;
            // Preserve the pipeline order PSEQ -> MFU -> TEX -> ALU -> DW.
            // In particular, a later MFU or texture lookup cannot move ahead
            // of an ALU operation that prepared its input. Adjacent ALU
            // packets can execute together (at most three per EXEC), keeping
            // their intermediate registers in the same ALU invocation.
            const unsigned before=previous?(previous->aluSchedule&3U):0;
            const unsigned after=b.aluSchedule&3U;
            const bool merge=previous && !previous->dw && !b.pseq && !b.mfuSchedule &&
                (!b.texture || (!previous->texture && !previous->aluSchedule)) &&
                !(rowWrites(p,*previous)&rowReads(p,b)) &&
                before+after<=3 &&
                (!before || !after || (previous->aluSchedule>>2)+before==(b.aluSchedule>>2));
            if(!merge) {batches[count++]=b;continue;}
            previous->texture|=b.texture;
            if(after)previous->aluSchedule=before?
                (previous->aluSchedule&~3U)|(before+after):b.aluSchedule;
            previous->dw=b.dw;
        }
    }
};
static unsigned emit(const V::Program &v,const F::Program &f,const S::UniformBindings &vu,
                     const S::UniformBindings &fu,const Layout &l,const uint32_t *links,uint32_t *words,
                     unsigned *vertexOffset=0,unsigned *fragmentOffset=0) {
    Writer w(words);const FragmentSchedule scheduled(f);
    if(vertexOffset)*vertexOffset=0;if(fragmentOffset)*fragmentOffset=0;
    w.one(0x120,(l.attributeMask<<16)|l.vertexOutputMask);
    w.one(0x343,(0x2e38U<<18)|((l.linkCount-1)<<5)); // no culling, CCW.
    // One pixel-packet row; dependent ALU packets share one invocation.
    w.one(0xe20,0x4a000000U);w.one(0x501,0x223212cfU);
    const unsigned toDW=scheduled.count-(f.pseqToDW==f.batchCount?0U:1U);
    w.one(0x520,0x20006000U|scheduled.count);w.one(0x546,toDW<<6);
    // Rows are validated in [1,8]. Avoid an ARM compiler-runtime division
    // dependency in this shared kernel/user boundary.
    static const unsigned div64[]={0,64,32,21,16,12,10,9,8};
    w.one(0xe21,(l.tramRows<<8)|div64[l.tramRows]);
    w.imm(0x205,0);w.imm(0xe22,0);w.imm(0x603,0);w.imm(0x803,0);
    if(v.parameterCount) {
        w.imm(0x207,0);w.nonincr(0x208,4*v.parameterCount);
        if(vertexOffset)*vertexOffset=w.count;
        for(unsigned i=0;i<v.parameterCount;++i)for(unsigned j=0;j<4;++j)w.put(vu.vertex[i][j]);
    }
    if(f.uniformCount) {
        w.incr(0x820,f.uniformCount);
        if(fragmentOffset)*fragmentOffset=w.count;
        for(unsigned i=0;i<f.uniformCount;++i)w.put(fu.fragment[i]);
    }
    w.nonincr(0x206,4*v.instructionCount);
    for(unsigned i=0;i<v.instructionCount;++i)for(unsigned j=0;j<4;++j)w.put(v.words[i][j]);
    w.nonincr(0x541,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].pseq);
    w.imm(0x500,0);
    w.nonincr(0x601,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].mfuSchedule);
    if(f.mfuCount) {
        w.nonincr(0x604,2*f.mfuCount);
        for(unsigned i=0;i<f.mfuCount;++i)for(unsigned j=0;j<2;++j)w.put(f.mfu[i][j]);
    }
    w.nonincr(0x701,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].texture);
    w.nonincr(0x801,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].aluSchedule);
    w.nonincr(0x804,8*f.aluCount);
    for(unsigned i=0;i<f.aluCount;++i)for(unsigned j=0;j<8;++j)w.put(f.alu[i][j]);
    w.nonincr(0x806,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].complement);
    w.nonincr(0x901,scheduled.count);for(unsigned i=0;i<scheduled.count;++i)w.put(scheduled.batches[i].dw);
    w.incr(0x300,2*l.linkCount);for(unsigned i=0;i<2*l.linkCount;++i)w.put(links[i]);
    return w.count;
}
static Status inspect(const S::Program &vp,const S::Program &fp,const S::UniformBindings &vu,
                      const S::UniformBindings &fu,Layout &l,uint32_t *links) {
    if(vp.stage || fp.stage!=4)return InvalidProgram;
    memset(&l,0,sizeof(l));Status s=vertex(vp.code.vertex,vu,l);if(s!=Valid)return s;
    s=fragment(fp.code.fragment,fu,l);if(s!=Valid)return s;
    if(!link(vp.code.vertex,fp.code.fragment,l,links))return InvalidProgram;
    l.wordCount=emit(vp.code.vertex,fp.code.fragment,vu,fu,l,links,0);
    return l.wordCount<=MaxUploadWords?Valid:NoSpace;
}
static bool overlaps(const void *a,size_t bytes,const void *b,size_t otherBytes) {
    uintptr_t first=reinterpret_cast<uintptr_t>(a),second=reinterpret_cast<uintptr_t>(b);
    const uintptr_t maximum=~uintptr_t(0);
    if(first>maximum-bytes || second>maximum-otherBytes)return true;
    return first<second+otherBytes && second<first+bytes;
}
static bool outputAliases(const S::Program &vp,const S::Program &fp,const S::UniformBindings &vu,
                          const S::UniformBindings &fu,const Layout &output) {
    return overlaps(&output,sizeof(output),&vp,sizeof(vp)) || overlaps(&output,sizeof(output),&fp,sizeof(fp)) ||
        overlaps(&output,sizeof(output),&vu,sizeof(vu)) || overlaps(&output,sizeof(output),&fu,sizeof(fu));
}
Status validate(const S::Program &vp,const S::Program &fp,const S::UniformBindings &vu,
                const S::UniformBindings &fu,Layout &output) {
    Layout l;uint32_t links[2*F::MaxAttributes];Status s=inspect(vp,fp,vu,fu,l,links);
    if(s!=Valid)return s;if(outputAliases(vp,fp,vu,fu,output))return InvalidStorage;
    output=l;return Valid;
}
Status upload(const S::Program &vp,const S::Program &fp,const S::UniformBindings &vu,
              const S::UniformBindings &fu,uint32_t *words,size_t capacity,Layout &output) {
    Layout l;uint32_t links[2*F::MaxAttributes];Status s=inspect(vp,fp,vu,fu,l,links);if(s!=Valid)return s;
    if(!words || capacity<l.wordCount)return NoSpace;
    size_t bytes=4*l.wordCount;
    if((reinterpret_cast<uintptr_t>(words)&3) || overlaps(words,bytes,&vp,sizeof(vp)) ||
       overlaps(words,bytes,&fp,sizeof(fp)) || overlaps(words,bytes,&vu,sizeof(vu)) ||
       overlaps(words,bytes,&fu,sizeof(fu)) || overlaps(words,bytes,&output,sizeof(output)) ||
       outputAliases(vp,fp,vu,fu,output))return InvalidStorage;
    emit(vp.code.vertex,fp.code.fragment,vu,fu,l,links,words);output=l;return Valid;
}
// Compare every field consumed by inspect/emit, using counts from the
// independently validated owned snapshots. Unused array tails never enter a
// hardware packet. Header/count changes miss before any variable-size read.
static bool sameVertex(const V::Program &a,const V::Program &b) {
    return !memcmp(&a,&b,__builtin_offsetof(V::Program,words)) &&
        !memcmp(a.words,b.words,b.instructionCount*sizeof(b.words[0])) &&
        !memcmp(a.parameters,b.parameters,b.parameterCount*sizeof(b.parameters[0])) &&
        !memcmp(a.outputs,b.outputs,b.outputCount*sizeof(b.outputs[0]));
}
static bool sameFragment(const F::Program &a,const F::Program &b) {
    return !memcmp(&a,&b,__builtin_offsetof(F::Program,batches)) &&
        !memcmp(a.batches,b.batches,b.batchCount*sizeof(b.batches[0])) &&
        !memcmp(a.mfu,b.mfu,b.mfuCount*sizeof(b.mfu[0])) &&
        !memcmp(a.alu,b.alu,b.aluCount*sizeof(b.alu[0])) &&
        !memcmp(a.uniforms,b.uniforms,b.uniformCount*sizeof(b.uniforms[0])) &&
        !memcmp(a.samplers,b.samplers,b.samplerCount*sizeof(b.samplers[0])) &&
        !memcmp(a.attributes,b.attributes,b.attributeCount*sizeof(b.attributes[0]));
}
static void copyVertexCode(S::Program &out,const S::Program &in) {
    out.stage=in.stage;V::Program &a=out.code.vertex;const V::Program &b=in.code.vertex;
    memcpy(&a,&b,__builtin_offsetof(V::Program,words));
    memcpy(a.words,b.words,b.instructionCount*sizeof(b.words[0]));
    memcpy(a.parameters,b.parameters,b.parameterCount*sizeof(b.parameters[0]));
    memcpy(a.outputs,b.outputs,b.outputCount*sizeof(b.outputs[0]));
}
static void copyFragmentCode(S::Program &out,const S::Program &in) {
    out.stage=in.stage;F::Program &a=out.code.fragment;const F::Program &b=in.code.fragment;
    memcpy(&a,&b,__builtin_offsetof(F::Program,batches));
    memcpy(a.batches,b.batches,b.batchCount*sizeof(b.batches[0]));
    memcpy(a.mfu,b.mfu,b.mfuCount*sizeof(b.mfu[0]));
    memcpy(a.alu,b.alu,b.aluCount*sizeof(b.alu[0]));
    memcpy(a.uniforms,b.uniforms,b.uniformCount*sizeof(b.uniforms[0]));
    memcpy(a.samplers,b.samplers,b.samplerCount*sizeof(b.samplers[0]));
    memcpy(a.attributes,b.attributes,b.attributeCount*sizeof(b.attributes[0]));
}
bool PreparedUpload::matchesCode(const S::Program &vp,const S::Program &fp) const {
    return cachedCode && vp.stage==0 && fp.stage==4 &&
        sameVertex(vp.code.vertex,vertexSnapshot.code.vertex) &&
        sameFragment(fp.code.fragment,fragmentSnapshot.code.fragment);
}
bool sameCode(const S::Program &vp,const S::Program &fp,const S::Program &otherVP,const S::Program &otherFP) {
    return vp.stage==0 && otherVP.stage==0 && fp.stage==4 && otherFP.stage==4 &&
        sameVertex(vp.code.vertex,otherVP.code.vertex) && sameFragment(fp.code.fragment,otherFP.code.fragment);
}
Status PreparedUpload::prepareRegistered(const PreparedUpload &source,const S::UniformBindings &vu,
                                         const S::UniformBindings &fu) {
    if(!source.ready || !source.cachedCode || overlaps(this,sizeof(*this),&source,sizeof(source)) ||
       overlaps(this,sizeof(*this),&vu,sizeof(vu)) || overlaps(this,sizeof(*this),&fu,sizeof(fu)))return InvalidStorage;
    ready=reused=false;cachedCode=false;
    Status result=vertexUniforms(source.vertexSnapshot.code.vertex,vu);if(result!=Valid)return result;
    result=fragmentUniforms(source.fragmentSnapshot.code.fragment,fu);if(result!=Valid)return result;
    layout=source.layout;vertexUniformOffset=source.vertexUniformOffset;fragmentUniformOffset=source.fragmentUniformOffset;
    memcpy(words,source.words,layout.wordCount*sizeof(words[0]));
    if(vu.vertexCount)memcpy(words+vertexUniformOffset,vu.vertex,vu.vertexCount*sizeof(vu.vertex[0]));
    if(fu.fragmentCount)memcpy(words+fragmentUniformOffset,fu.fragment,fu.fragmentCount*sizeof(fu.fragment[0]));
    samplerCount=fu.samplerCount;memcpy(units,fu.samplerUnits,sizeof(units));ready=reused=true;return Valid;
}
bool PreparedUpload::reuseCode(const PreparedUpload &source,const S::Program &vp,const S::Program &fp) {
    if(matchesCode(vp,fp))return true;
    if(!source.matchesCode(vp,fp) || overlaps(this,sizeof(*this),&source,sizeof(source)) ||
       overlaps(this,sizeof(*this),&vp,sizeof(vp)) || overlaps(this,sizeof(*this),&fp,sizeof(fp)))return false;
    layout=source.layout;memcpy(words,source.words,layout.wordCount*sizeof(words[0]));
    vertexUniformOffset=source.vertexUniformOffset;fragmentUniformOffset=source.fragmentUniformOffset;
    copyVertexCode(vertexSnapshot,source.vertexSnapshot);copyFragmentCode(fragmentSnapshot,source.fragmentSnapshot);
    ready=reused=false;cachedCode=true;return true;
}
Status PreparedUpload::prepare(const S::Program &vp,const S::Program &fp,
                              const S::UniformBindings &vu,const S::UniformBindings &fu) {
    if(overlaps(this,sizeof(*this),&vp,sizeof(vp)) || overlaps(this,sizeof(*this),&fp,sizeof(fp)) ||
       overlaps(this,sizeof(*this),&vu,sizeof(vu)) || overlaps(this,sizeof(*this),&fu,sizeof(fu)))return InvalidStorage;
    ready=reused=false;
    if(matchesCode(vp,fp)) {
        // Only generated data words are replaced. The immutable instruction
        // template, register whitelist and linkage were proved on the miss.
        // Each draw still validates all current values and sampler units.
        Status result=vertexUniforms(vp.code.vertex,vu);if(result!=Valid)return result;
        result=fragmentUniforms(fp.code.fragment,fu);if(result!=Valid)return result;
        if(vu.vertexCount)memcpy(words+vertexUniformOffset,vu.vertex,vu.vertexCount*sizeof(vu.vertex[0]));
        if(fu.fragmentCount)memcpy(words+fragmentUniformOffset,fu.fragment,fu.fragmentCount*sizeof(fu.fragment[0]));
        reused=true;
    }else {
        Layout checked;uint32_t links[2*F::MaxAttributes];
        Status result=inspect(vp,fp,vu,fu,checked,links);if(result!=Valid)return result;
        emit(vp.code.vertex,fp.code.fragment,vu,fu,checked,links,words,
             &vertexUniformOffset,&fragmentUniformOffset);
        // Maximum-size inactive tails are never read by code matching or
        // emitted to the GPU. Keep only validated active arrays hot in cache.
        layout=checked;copyVertexCode(vertexSnapshot,vp);copyFragmentCode(fragmentSnapshot,fp);cachedCode=true;
    }
    samplerCount=fu.samplerCount;memcpy(units,fu.samplerUnits,sizeof(units));
    ready=true;return Valid;
}
bool PreparedUpload::information(Layout &output) const {
    if(!ready || overlaps(this,sizeof(*this),&output,sizeof(output)))return false;
    output=layout;return true;
}
bool PreparedUpload::matchesSamplers(const S::UniformBindings &bindings) const {
    return ready && bindings.stage==4 && bindings.samplerCount==samplerCount &&
        !memcmp(units,bindings.samplerUnits,sizeof(units));
}
Status PreparedUpload::copy(uint32_t *destination,size_t capacity,Layout &output) const {
    if(!ready)return InvalidProgram;
    if(!destination || capacity<layout.wordCount)return NoSpace;
    const size_t bytes=4*layout.wordCount;
    if((reinterpret_cast<uintptr_t>(destination)&3) || overlaps(this,sizeof(*this),destination,bytes) ||
       overlaps(this,sizeof(*this),&output,sizeof(output)) || overlaps(destination,bytes,&output,sizeof(output)))return InvalidStorage;
    memcpy(destination,words,bytes);output=layout;return Valid;
}
}
