/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_WIRE_H
#define TEGRA30_PROGRAM_WIRE_H
#include "Tegra30RenderProgram.h"
#include <string.h>
namespace TegraRender {
// Lossless encoding of the existing owned snapshot, small enough for IOKit's
// in-band input. Large/dense programs retain the original OOL ABI. Tokens are
// word counts: bit31 selects zero words, otherwise literal words follow. No
// offsets, pointers or executable GPU packets are introduced by this format.
enum { ProgramWireMagic=0x4e375043U,ProgramWireVersion=1,ProgramWireBytes=4096 };
inline bool programWireShape(size_t bytes) {
    return bytes>=20 && bytes<=ProgramWireBytes && !(bytes&3U);
}
inline bool programWireZeroLine(const unsigned char *source) {
#if defined(__arm__) && defined(__ARM_NEON__) && !defined(KERNEL)
    // Userland only: reduce the eight words in the SIMD bank instead of
    // extracting eight lanes to ARM registers. VLD1 accepts word alignment.
    // The caller proves all 32 bytes are within the immutable frame.
    uint32_t any;
    __asm__("vld1.32 {d0-d3}, [%1]\n\t"
            "vorr q0, q0, q1\n\t"
            "vpmax.u32 d0, d0, d1\n\t"
            "vpmax.u32 d0, d0, d0\n\t"
            "vmov %0, s0"
            : "=r"(any) : "r"(source) : "d0", "d1", "d2", "d3", "memory");
    return any==0;
#else
    uint32_t block[8];memcpy(block,source,sizeof(block));
    return !(block[0]|block[1]|block[2]|block[3]|block[4]|block[5]|block[6]|block[7]);
#endif
}
inline bool programWireZeroBlock(const unsigned char *source) {
#if defined(__arm__) && defined(__ARM_NEON__) && !defined(KERNEL)
    // Reduce 128 bytes before transferring one result back to ARM. Only
    // caller-saved SIMD registers are touched; word alignment is sufficient.
    uint32_t any;
    const unsigned char *at=source;
    __asm__("vld1.32 {d0-d3}, [%1]!\n\t"
            "vorr q0, q0, q1\n\t"
            "vld1.32 {d2-d5}, [%1]!\n\t"
            "vorr q0, q0, q1\n\t"
            "vorr q0, q0, q2\n\t"
            "vld1.32 {d2-d5}, [%1]!\n\t"
            "vorr q0, q0, q1\n\t"
            "vorr q0, q0, q2\n\t"
            "vld1.32 {d2-d5}, [%1]!\n\t"
            "vorr q0, q0, q1\n\t"
            "vorr q0, q0, q2\n\t"
            "vpmax.u32 d0, d0, d1\n\t"
            "vpmax.u32 d0, d0, d0\n\t"
            "vmov %0, s0"
            : "=r"(any), "+r"(at) : : "d0", "d1", "d2", "d3", "d4", "d5", "memory");
    return any==0;
#else
    uint32_t block[32];memcpy(block,source,sizeof(block));
    uint32_t any=0;for(unsigned i=0;i<32;++i)any|=block[i];
    return any==0;
#endif
}
inline size_t packProgram(const ProgramFrame &frame,uint32_t out[ProgramWireBytes/4]) {
    const unsigned words=sizeof(frame)/4,capacity=ProgramWireBytes/4;
    const unsigned char *source=(const unsigned char *)&frame;
    unsigned at=0,used=4;
    while(at<words) {
        uint32_t value;memcpy(&value,source+4*at,4);
        const bool zero=value==0;const unsigned start=at++;
        // Shader snapshots contain long unused, zero-filled array tails.
        // Skip a whole cache line per iteration without changing the lossless
        // token format, alignment requirements or dense-program fallback.
        if(zero && at+8<=words && programWireZeroLine(source+4*at)) {
            at+=8;
            while(at+32<=words && programWireZeroBlock(source+4*at))at+=32;
            while(at+8<=words && programWireZeroLine(source+4*at))at+=8;
        }
        while(at<words) {
            memcpy(&value,source+4*at,4);
            if((value==0)!=zero)break;
            ++at;
        }
        const unsigned count=at-start,needed=zero?1:1+count;
        if(needed>capacity-used)return 0;
        out[used++]=(zero?0x80000000U:0U)|count;
        if(!zero){memcpy(out+used,source+4*start,count*4);used+=count;}
    }
    out[0]=ProgramWireMagic;out[1]=ProgramWireVersion;
    out[2]=sizeof(frame);out[3]=used*4;return used*4;
}
// The native producer has already compiled bounded, owned stages. Preserve
// every field consumed by the independent kernel validator and normalize
// unused array tails to zero, using the same version-1 token format. This
// avoids scanning the maximum-sized shader arrays on every small UI draw.
// packProgram remains the lossless encoder for arbitrary snapshot bytes.
class ActiveProgramWriter {
    uint32_t *out;
    unsigned used,words,zeroToken,literalToken;
    bool valid;
public:
    explicit ActiveProgramWriter(uint32_t *p):out(p),used(4),words(0),zeroToken(0),literalToken(0),valid(true){}
    void zero(size_t bytes) {
        const unsigned count=unsigned(bytes/4);if(!valid || !count)return;
        literalToken=0;
        if(zeroToken)out[zeroToken]+=count;
        else if(used<ProgramWireBytes/4){zeroToken=used;out[used++]=0x80000000U|count;}
        else {valid=false;return;}
        words+=count;
    }
    void literal(const unsigned char *source,unsigned count) {
        if(!valid || !count)return;
        if(!literalToken) {
            if(used==ProgramWireBytes/4){valid=false;return;}
            literalToken=used;out[used++]=0;
        }
        if(count>ProgramWireBytes/4-used){valid=false;return;}
        zeroToken=0;out[literalToken]+=count;
        memcpy(out+used,source,4*count);used+=count;words+=count;
    }
    void data(const void *input,size_t bytes) {
        const unsigned char *source=(const unsigned char *)input;
        unsigned at=0,n=unsigned(bytes/4);
        while(valid && at<n) {
            // Active shader/state arrays contain many isolated zero words.
            // Encode those with adjacent literals rather than branching and
            // copying at every transition. Only whole zero cache lines need
            // tokens; inactive maximum-size tails use zero() directly.
            const unsigned begin=at;
            const bool empty=at+8<=n && programWireZeroLine(source+4*at);
            if(at+8<=n) {
                at+=8;
                while(at+8<=n && programWireZeroLine(source+4*at)==empty)at+=8;
                if(!empty && at+8>n)at=n;
            }else at=n;
            const unsigned count=at-begin;
            if(empty)zero(count*4);
            else literal(source+4*begin,count);
        }
    }
    void array(const void *input,unsigned count,unsigned capacity,size_t stride) {
        data(input,count*stride);zero((capacity-count)*stride);
    }
    size_t finish() {
        if(!valid || words!=sizeof(ProgramFrame)/4)return 0;
        out[0]=ProgramWireMagic;out[1]=ProgramWireVersion;
        out[2]=sizeof(ProgramFrame);out[3]=used*4;return used*4;
    }
};
inline size_t packActiveProgram(const ProgramFrame &f,uint32_t out[ProgramWireBytes/4],bool omitCode=false) {
    namespace V=TegraGLDVertex;namespace F=TegraGLDFragment;namespace S=TegraGLDShader;
    const V::Program &v=f.vertex.code.vertex;const F::Program &p=f.fragment.code.fragment;
    if(f.vertex.stage || f.fragment.stage!=4 || v.instructionCount>V::MaxInstructions ||
       v.parameterCount>V::MaxParameters || v.outputCount>V::MaxOutputs ||
       p.batchCount>F::MaxBatches || p.mfuCount>F::MaxBatches || p.aluCount>F::MaxBatches ||
       p.uniformCount>F::MaxUniforms || p.samplerCount>F::MaxSamplers || p.attributeCount>F::MaxAttributes)return 0;
    const S::UniformBindings *u[2]={&f.vertexUniforms,&f.fragmentUniforms};
    for(unsigned i=0;i<2;++i)if(u[i]->vertexCount>V::MaxParameters ||
       u[i]->fragmentCount>F::MaxUniforms || u[i]->samplerCount>F::MaxSamplers)return 0;
    ActiveProgramWriter w(out);
    w.data(&f,__builtin_offsetof(ProgramFrame,vertex));
    if(omitCode)w.zero(2*sizeof(S::Program));
    else {
    w.data(&f.vertex,4+__builtin_offsetof(V::Program,words));
    w.array(v.words,v.instructionCount,V::MaxInstructions,sizeof(v.words[0]));
    w.array(v.parameters,v.parameterCount,V::MaxParameters,sizeof(v.parameters[0]));
    w.array(v.outputs,v.outputCount,V::MaxOutputs,sizeof(v.outputs[0]));
    w.data(&f.fragment,4+__builtin_offsetof(F::Program,batches));
    w.array(p.batches,p.batchCount,F::MaxBatches,sizeof(p.batches[0]));
    w.array(p.mfu,p.mfuCount,F::MaxBatches,sizeof(p.mfu[0]));
    w.array(p.alu,p.aluCount,F::MaxBatches,sizeof(p.alu[0]));
    w.array(p.uniforms,p.uniformCount,F::MaxUniforms,sizeof(p.uniforms[0]));
    w.array(p.samplers,p.samplerCount,F::MaxSamplers,sizeof(p.samplers[0]));
    w.array(p.attributes,p.attributeCount,F::MaxAttributes,sizeof(p.attributes[0]));
    w.zero(sizeof(S::Program)-4-sizeof(p));
    }
    for(unsigned i=0;i<2;++i) {
        w.data(u[i],__builtin_offsetof(S::UniformBindings,vertex));
        w.array(u[i]->vertex,u[i]->vertexCount,V::MaxParameters,sizeof(u[i]->vertex[0]));
        w.array(u[i]->fragment,u[i]->fragmentCount,F::MaxUniforms,sizeof(u[i]->fragment[0]));
        // Preserve all sampler words, including the cache's exact comparison.
        w.data(u[i]->samplerUnits,sizeof(u[i]->samplerUnits));
    }
    const size_t tail=__builtin_offsetof(ProgramFrame,attributes);
    w.data((const unsigned char *)&f+tail,sizeof(f)-tail);
    return w.finish();
}
// Input is an immutable kernel IPC copy. On failure output is unspecified
// and must never be submitted. The normal semantic/ISA validator still runs
// on every reconstructed frame before any resource is mapped or GPU launched.
struct ProgramWireReuse {
    // A successful lossless decode leaves every byte outside these literal
    // spans zero. Reusing that exact owned allocation only needs to erase
    // those spans, rather than the maximum-sized shader-array tails.
    struct Span {uint16_t word,count;};
    Span spans[ProgramWireBytes/8];
    unsigned count;
    bool valid;
    ProgramWireReuse():count(0),valid(false){}
    void invalidate(){valid=false;}
    void clear(ProgramFrame &frame) {
        unsigned char *destination=(unsigned char *)&frame;
        if(valid)for(unsigned i=0;i<count;++i)memset(destination+4*spans[i].word,0,4*spans[i].count);
        else memset(destination,0,sizeof(frame));
        count=0;valid=false;
    }
    bool literal(unsigned word,unsigned length) {
        if(count>=ProgramWireBytes/8 || word>0xffffU || length>0xffffU)return false;
        spans[count].word=(uint16_t)word;spans[count++].count=(uint16_t)length;return true;
    }
};
inline bool unpackProgram(const void *input,size_t bytes,ProgramFrame &frame,ProgramWireReuse *reuse=0) {
    if(!input || !programWireShape(bytes))return false;
    const unsigned char *source=(const unsigned char *)input;
    uint32_t header[4];memcpy(header,source,sizeof(header));
    if(header[0]!=ProgramWireMagic || header[1]!=ProgramWireVersion ||
       header[2]!=sizeof(frame) || header[3]!=bytes)return false;
    if(reuse)reuse->clear(frame);
    unsigned char *destination=(unsigned char *)&frame;
    unsigned at=4,used=0,words=sizeof(frame)/4;
    while(at<bytes/4) {
        uint32_t token;memcpy(&token,source+4*at++,4);
        const unsigned count=token&0x7fffffffU;
        if(!count || count>words-used)return false;
        if(token&0x80000000U){if(!reuse)memset(destination+4*used,0,4*count);}
        else {
            if(count>bytes/4-at)return false;
            if(reuse && !reuse->literal(used,count))return false;
            memcpy(destination+4*used,source+4*at,4*count);at+=count;
        }
        used+=count;
    }
    if(reuse)reuse->valid=used==words;
    return used==words;
}
}
#endif
