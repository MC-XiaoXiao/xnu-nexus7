/* SPDX-License-Identifier: BSD-2-Clause
 * Native boundary: 10B329 GLEngine pipeline creation 0x32518f5c and SGX
 * PP handoff helper 0x3017a820. No SGX compiler implementation is copied.
 */
#include "Tegra30GLDShader.h"
#include "Tegra30VPE.h"
#include <string.h>
#ifdef __APPLE__
#include <stdio.h>
#include <stdlib.h>
extern "C" void *glpPPShaderLinearizeEx(const void *,uint32_t,const uint32_t *);
extern "C" void glpFreePPShaderLinearize(void *);
#endif
namespace TegraGLDShader {
bool copyActiveProgram(const Program &source,Program &destination) {
    namespace V=TegraGLDVertex;namespace F=TegraGLDFragment;
    if(source.stage==0) {
        const V::Program &s=source.code.vertex;
        if(s.instructionCount>V::MaxInstructions || s.parameterCount>V::MaxParameters || s.outputCount>V::MaxOutputs)return false;
        V::Program &d=destination.code.vertex;
        memcpy(&d,&s,__builtin_offsetof(V::Program,words));
        memcpy(d.words,s.words,s.instructionCount*sizeof(s.words[0]));
        memcpy(d.parameters,s.parameters,s.parameterCount*sizeof(s.parameters[0]));
        memcpy(d.outputs,s.outputs,s.outputCount*sizeof(s.outputs[0]));
    }else if(source.stage==4) {
        const F::Program &s=source.code.fragment;
        if(s.batchCount>F::MaxBatches || s.mfuCount>F::MaxBatches || s.aluCount>F::MaxBatches ||
           s.uniformCount>F::MaxUniforms || s.samplerCount>F::MaxSamplers || s.attributeCount>F::MaxAttributes)return false;
        F::Program &d=destination.code.fragment;
        memcpy(&d,&s,__builtin_offsetof(F::Program,batches));
        memcpy(d.batches,s.batches,s.batchCount*sizeof(s.batches[0]));
        memcpy(d.mfu,s.mfu,s.mfuCount*sizeof(s.mfu[0]));
        memcpy(d.alu,s.alu,s.aluCount*sizeof(s.alu[0]));
        memcpy(d.uniforms,s.uniforms,s.uniformCount*sizeof(s.uniforms[0]));
        memcpy(d.samplers,s.samplers,s.samplerCount*sizeof(s.samplers[0]));
        memcpy(d.attributes,s.attributes,s.attributeCount*sizeof(s.attributes[0]));
    }else return false;
    destination.stage=source.stage;return true;
}
void initializeClearPrograms(Program &vertex,Program &fragment) {
    memset(&vertex,0,sizeof(vertex));memset(&fragment,0,sizeof(fragment));fragment.stage=4;
    TegraGLDVertex::Program &v=vertex.code.vertex;
    v.instructionCount=1;v.attributeMask=1;v.outputCount=1;v.arithmeticPrecision=32;
    v.outputs[0].semantic=1;v.outputs[0].components=4;v.outputs[0].minimumPrecision=1;
    TegraGLDVPE::Instruction move={};move.opcode=TegraGLDVPE::Move;
    move.destination=TegraGLDVPE::Discard;move.writeMask=15;move.flags=TegraGLDVPE::End;
    move.source[0].bank=TegraGLDVPE::Attribute;move.source[0].swizzle=0xe4;
    (void)TegraGLDVPE::encode(move,v.words[0]);
    TegraGLDFragment::initializeColorProgram(fragment.code.fragment);
}
static uint32_t word(const void *p,unsigned offset) {
    const uint8_t *b=static_cast<const uint8_t *>(p)+offset;
    return uint32_t(b[0])|(uint32_t(b[1])<<8)|(uint32_t(b[2])<<16)|(uint32_t(b[3])<<24);
}
static bool envelope(const void *p,uint16_t type,size_t &bytes) {
    // The engine/native linearizer contract supplies a readable raw PP. Bound
    // its declared envelope; the native linearizer handles raw opcodes such as
    // matrix operations that are absent from the lowered backend subset.
    if(!p || word(p,0)!=type)return false;
    const uint32_t tokens=word(p,24);
    if(tokens<18 || tokens>0x10000)return false;
    bytes=size_t(tokens)*8;return true;
}
Status bindUniforms(const Program &program,const void *vectors,size_t bytes,UniformBindings &output,bool activeOnly) {
    if(bytes>1024U*16 || (bytes&15) || (bytes && !vectors))return InvalidUniforms;
    const size_t count=bytes/16;
    UniformBindings pending;
    pending.stage=program.stage;pending.vertexCount=pending.fragmentCount=pending.samplerCount=0;
    memset(pending.samplerUnits,0,sizeof(pending.samplerUnits));
    if(program.stage==0) {
        const TegraGLDVertex::Program &p=program.code.vertex;
        if(p.parameterCount>TegraGLDVertex::MaxParameters)return ResourceLimit;
        pending.vertexCount=p.parameterCount;
        memset(pending.vertex,0,p.parameterCount*sizeof(pending.vertex[0]));
        for(unsigned i=0;i<p.parameterCount;++i) {
            const TegraGLDVertex::Parameter &b=p.parameters[i];
            const bool constant=(b.constant&TegraGLDVertex::Constant)!=0;
            const bool boolean=(b.constant&TegraGLDVertex::Boolean)!=0;
            if((b.constant&~TegraGLDVertex::ParameterFlagMask) || !b.components || b.components>4 ||
               b.minimumPrecision<1 || b.minimumPrecision>3 || (!constant && b.index>=count))return InvalidUniforms;
            for(unsigned lane=0;lane<b.components;++lane) {
                uint32_t bits=constant?b.value[lane]:word(vectors,16*b.index+4*lane);
                // GLE's boolean uniform words are integer truth values/masks,
                // not float bits. Own a fresh normalized value each draw.
                if(boolean && !constant)bits=bits?0x3f800000U:0U;
                if((bits&0x7f800000U)==0x7f800000U ||
                   (boolean && bits && bits!=0x3f800000U))return InvalidUniforms;
                pending.vertex[i][lane]=bits;
            }
        }
    } else if(program.stage==4) {
        const TegraGLDFragment::Program &p=program.code.fragment;
        if(p.uniformCount>TegraGLDFragment::MaxUniforms || p.samplerCount>TegraGLDFragment::MaxSamplers)return ResourceLimit;
        pending.fragmentCount=p.uniformCount;pending.samplerCount=p.samplerCount;
        for(unsigned i=0;i<p.uniformCount;++i) {
            const TegraGLDFragment::Uniform &b=p.uniforms[i];
            const bool constant=(b.constant&TegraGLDFragment::Constant)!=0;
            const bool boolean=(b.constant&TegraGLDFragment::Boolean)!=0;
            if((b.constant&~TegraGLDFragment::UniformFlagMask) || b.component>3 ||
               b.minimumPrecision<(boolean?1U:2U) || b.minimumPrecision>3)return InvalidUniforms;
            if(constant) {
                const unsigned exponent=(b.bits>>13)&63;
                if((b.bits&~0xfffffU) || (!exponent && b.bits) || exponent==63 ||
                   (boolean && b.bits && b.bits!=TegraGLDFragment::BooleanOne))return InvalidUniforms;
                pending.fragment[i]=b.bits;
            } else {
                if(b.index>=count)return InvalidUniforms;
                const uint32_t bits=word(vectors,16*b.index+4*b.component);
                if(boolean)pending.fragment[i]=bits?TegraGLDFragment::BooleanOne:0U;
                else if(!TegraGLDFragment::encodeFP20(bits,pending.fragment[i]))return InvalidUniforms;
            }
        }
        for(unsigned i=0;i<p.samplerCount;++i) {
            const TegraGLDFragment::Sampler &b=p.samplers[i];
            if(b.unit!=i || b.index>=count)return InvalidUniforms;
            const uint32_t unit=word(vectors,16*b.index);
            if(unit>=TegraGLDFragment::MaxSamplers)return InvalidUniforms;
            pending.samplerUnits[i]=unit;
        }
    } else return InvalidDescriptor;
    // Publish only after every value has passed validation. This also keeps
    // source/output overlap and failure preservation identical to the full
    // binding API, while draw storage avoids maximum-sized inactive copies.
    if(!activeOnly)memset(&output,0,sizeof(output));
    memcpy(&output,&pending,__builtin_offsetof(UniformBindings,vertex));
    memcpy(output.vertex,pending.vertex,pending.vertexCount*sizeof(pending.vertex[0]));
    memcpy(output.fragment,pending.fragment,pending.fragmentCount*sizeof(pending.fragment[0]));
    memcpy(output.samplerUnits,pending.samplerUnits,sizeof(pending.samplerUnits));
    return Compiled;
}
Status sourceSize(const Descriptor &descriptor,size_t &output) {
    if((descriptor.type!=0x8b31U || descriptor.stage!=0) &&
       (descriptor.type!=0x8b30U || descriptor.stage!=4))return InvalidDescriptor;
    size_t bytes=0;if(!envelope(descriptor.rawPP,descriptor.type,bytes) ||
       (uintptr_t)descriptor.rawPP>~uintptr_t(0)-bytes)return InvalidPP;
    output=bytes;return Compiled;
}
Status compile(const Descriptor &descriptor,const Runtime &runtime,Program &output) {
    size_t bytes=0;Status source=sourceSize(descriptor,bytes);if(source!=Compiled)return source;
    if(!runtime.linearize || !runtime.release)return InvalidDescriptor;
    const uint32_t configuration[6]={0,1,20,150,400,0};
    void *linear=runtime.linearize(descriptor.rawPP,0x62cbU,configuration);
    if(!linear)return NoMemory;
    Program program;memset(&program,0,sizeof(program));program.stage=descriptor.stage;
    Status result=InvalidPP;
    unsigned backendStatus=0;
    if(envelope(linear,descriptor.type,bytes)) {
        if(descriptor.stage==0) {
            const TegraGLDVertex::Status status=TegraGLDVertex::compileGLES2(linear,bytes,program.code.vertex);
            backendStatus=status;
            result=status==TegraGLDVertex::Compiled?Compiled:status==TegraGLDVertex::InvalidPP?InvalidPP:
                status==TegraGLDVertex::ResourceLimit?ResourceLimit:UnsupportedPP;
        } else {
            const TegraGLDFragment::Status status=TegraGLDFragment::compileGLES2(linear,bytes,program.code.fragment);
            backendStatus=status;
            result=status==TegraGLDFragment::Compiled?Compiled:status==TegraGLDFragment::InvalidPP?InvalidPP:
                status==TegraGLDFragment::ResourceLimit?ResourceLimit:UnsupportedPP;
        }
    }
#ifdef __APPLE__
    if((result==UnsupportedPP || result==ResourceLimit) && bytes<=0x10000 && getenv("NEXUS7_GL_TRACE")) {
        static unsigned count;static uint32_t hashes[8];uint32_t hash=2166136261U;
        for(size_t i=0;i<bytes;++i)hash=(hash^((const uint8_t *)linear)[i])*16777619U;
        bool seen=false;for(unsigned i=0;i<count;++i)seen|=hashes[i]==hash;
        if(!seen && count<8) {
            const unsigned id=count;hashes[count++]=hash;
            fprintf(stderr,"[tegra-gld] PP_BEGIN id=%u stage=%u bytes=%lu backend=%u hash=%08x\n",id,descriptor.stage,(unsigned long)bytes,backendStatus,hash);
            for(size_t offset=0;offset<bytes;offset+=16)
                fprintf(stderr,"[tegra-gld] PP_DATA id=%u offset=%lu words=%08x,%08x,%08x,%08x\n",id,(unsigned long)offset,
                    word(linear,offset),offset+4<bytes?word(linear,offset+4):0,
                    offset+8<bytes?word(linear,offset+8):0,offset+12<bytes?word(linear,offset+12):0);
            fprintf(stderr,"[tegra-gld] PP_END id=%u\n",id);
        }
    }
#else
    (void)backendStatus;
#endif
    runtime.release(linear);
    if(result==Compiled)output=program;
    return result;
}
Status compileNative(const Descriptor &descriptor,Program &output) {
#ifdef __APPLE__
    const Runtime runtime={glpPPShaderLinearizeEx,glpFreePPShaderLinearize};
    return compile(descriptor,runtime,output);
#else
    (void)descriptor;(void)output;return UnsupportedPP;
#endif
}
}
