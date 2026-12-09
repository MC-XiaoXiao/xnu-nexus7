/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30ProgramMergeProfile.h"
#include "Tegra30ProgramBatchWire.h"
#include <string.h>
#if KERNEL
#include <sys/sysctl.h>
SYSCTL_DECL(_debug);
#endif
namespace TegraMergeProfile {
namespace {
bool uniforms(const TegraGLDShader::UniformBindings &a,const TegraGLDShader::UniformBindings &b) {
    if(a.stage!=b.stage || a.vertexCount!=b.vertexCount || a.fragmentCount!=b.fragmentCount || a.samplerCount!=b.samplerCount ||
       a.vertexCount>TegraGLDVertex::MaxParameters || a.fragmentCount>TegraGLDFragment::MaxUniforms ||
       a.samplerCount>TegraGLDFragment::MaxSamplers)return false;
    return !memcmp(a.vertex,b.vertex,a.vertexCount*sizeof(a.vertex[0])) &&
        !memcmp(a.fragment,b.fragment,a.fragmentCount*sizeof(a.fragment[0])) &&
        !memcmp(a.samplerUnits,b.samplerUnits,sizeof(a.samplerUnits));
}
unsigned listCount(uint32_t flags) {
    uint32_t mode=0,count=0;if(!TegraRender::decodeProgramPrimitive(flags,mode,count))return 0;
    return mode==4?count:(count==4?6:3);
}
#if KERNEL
Counts total={};
#define MERGE_COUNTER(field) \
static SYSCTL_UINT(_debug,OID_AUTO,tegra_merge_input_##field,CTLFLAG_RD|CTLFLAG_NOAUTO|CTLFLAG_LOCKED,&total.field,0,"Validated catalog input merge estimate, including admission retries")
MERGE_COUNTER(draws);MERGE_COUNTER(pairs);MERGE_COUNTER(code);
MERGE_COUNTER(state);MERGE_COUNTER(uniforms);MERGE_COUNTER(eligible);
#endif
}
Counts inspect(const TegraRender::ProgramFrame *const *frames,const uint64_t *codes,const uint32_t *masks,unsigned count) {
    using namespace TegraRender;Counts c={};
    if(!frames || !codes || !masks || !count || count>ProgramBatchDrawLimit)return c;
    for(unsigned i=0;i<count;++i)if(!frames[i] || !codes[i] || (masks[i]&~0xffffU))return Counts();
    c.draws=count;
    const uint32_t geometry=ProgramTriangleList|ProgramTriangleFan|ProgramThreeVertices|ProgramPackedList|ProgramVertexCountMask;
    for(unsigned i=1;i<count;++i) {
        ++c.pairs;
        if(codes[i-1]!=codes[i] || masks[i-1]!=masks[i])continue;
        ++c.code;
        const ProgramFrame &a=*frames[i-1],&b=*frames[i];
        const size_t head=__builtin_offsetof(ProgramFrame,vertex)-__builtin_offsetof(ProgramFrame,target);
        const size_t tail=sizeof(ProgramFrame)-__builtin_offsetof(ProgramFrame,viewport);
        if(a.version!=b.version || (a.flags&~geometry)!=(b.flags&~geometry) ||
           memcmp(&a.target,&b.target,head) || memcmp(a.viewport,b.viewport,tail))continue;
        ++c.state;
        if(!uniforms(a.vertexUniforms,b.vertexUniforms) || !uniforms(a.fragmentUniforms,b.fragmentUniforms))continue;
        ++c.uniforms;
        const unsigned na=listCount(a.flags),nb=listCount(b.flags);
        if(na && nb && na+nb<=programListCapacity(masks[i]))++c.eligible;
    }
    return c;
}
void record(const Counts &c) {
#if KERNEL
    static bool registered=false;
    if(!registered) {
#define REGISTER(field) sysctl_register_oid(&sysctl__debug_tegra_merge_input_##field)
        REGISTER(draws);REGISTER(pairs);REGISTER(code);REGISTER(state);REGISTER(uniforms);REGISTER(eligible);
        registered=true;
    }
    total.draws+=c.draws;total.pairs+=c.pairs;total.code+=c.code;
    total.state+=c.state;total.uniforms+=c.uniforms;total.eligible+=c.eligible;
#else
    (void)c;
#endif
}
}
