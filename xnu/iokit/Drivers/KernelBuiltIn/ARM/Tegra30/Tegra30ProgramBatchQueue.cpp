/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30RenderQueue.h"
#include "Tegra30ProgramInput.h"
#include "Tegra30ProgramBatch.h"
#if TEGRA30_COMPACT_VERTEX_WINDOWS
#include "Tegra30BatchVertexPacking.h"
#endif
#include <IOKit/IOLib.h>
#include <string.h>
namespace TegraSurfaceResources {
uint32_t Pool::leaseRetained(uint64_t id,uint32_t roles,const Tegra30SurfaceDMA::Pinned *&out) {
    Entry *e=find(id);
    if(!e || !e->leases || e->poisoned || !roles || (roles&~e->roles) || e->leases==0xffffffffU)
        return TegraRender::BadArgument;
    ++e->leases;out=&e->pin;return TegraRender::Success;
}
}
namespace TegraRender {
namespace {
#if TEGRA30_PROFILE
class BatchTiming {
    TegraGraphicsImports::TimeSource source;uint64_t *ticks,last;unsigned part;
public:
    BatchTiming(TegraGraphicsImports::TimeSource clock,uint64_t *totals):source(clock),ticks(totals),last(clock?clock():0),part(0){}
    void next(unsigned next) {
        if(source){const uint64_t now=source();ticks[part]+=now-last;last=now;}part=next;
    }
    ~BatchTiming(){if(source)ticks[part]+=source()-last;}
};
#endif
struct BatchLease {
    uint64_t id;uint32_t roles,mapped;
    const Tegra30SurfaceDMA::Pinned *image;
};
struct BatchWorkspace {
    const ProgramFrame *frames[TegraGR3D::MaxProgramBatchDraws];
    TegraGR3D::ProgramQuad quads[TegraGR3D::MaxProgramBatchDraws];
    TegraGR3D::ProgramBatchItem items[TegraGR3D::MaxProgramBatchDraws];
    BatchLease leases[64];unsigned count;
#if TEGRA30_COMPACT_VERTEX_WINDOWS
    TegraBatchVertices::Layout vertexLayout;
#endif
    uint32_t vertexOffset(unsigned i) const {
#if TEGRA30_COMPACT_VERTEX_WINDOWS
        return vertexLayout.offsets[i];
#else
        return i*TegraGR3D::ProgramVertexBytes;
#endif
    }
    uint32_t vertexExtent(uint32_t draws) const {
#if TEGRA30_COMPACT_VERTEX_WINDOWS
        (void)draws;return vertexLayout.bytes;
#else
        return draws*TegraGR3D::ProgramVertexBytes;
#endif
    }
    static void *operator new(size_t bytes) throw(){return IOMalloc(bytes);}
    static void operator delete(void *p){if(p)IOFree(p,sizeof(BatchWorkspace));}
    void reset() {count=0;memset(frames,0,sizeof(frames));memset(quads,0,sizeof(quads));memset(leases,0,sizeof(leases));}
    int entry(uint64_t id,uint32_t role) {
        for(unsigned i=0;i<count;++i)if(leases[i].id==id){leases[i].roles|=role;return i;}
        if(count==64)return -1;
        const unsigned at=count++;leases[at].id=id;leases[at].roles=role;return at;
    }
    const BatchLease *find(uint64_t id) const {
        for(unsigned i=0;i<count;++i)if(leases[i].id==id)return &leases[i];return 0;
    }
};
}
uint32_t Queue::submitProgramBatch(uint32_t session,TegraSurfaceResources::Pool &pool,
                                  const ProgramInput *const *inputs,uint32_t count,Receipt &reply) {
    return submitProgramBatchChecked(session,pool,inputs,count,reply,false);
}
uint32_t Queue::submitProgramBatchChecked(uint32_t session,TegraSurfaceResources::Pool &pool,
                                  const ProgramInput *const *inputs,uint32_t count,Receipt &reply,bool retained) {
    using namespace TegraGR3D;
    if(!session || !inputs || !count || count>MaxProgramBatchDraws)return BadArgument;
#if TEGRA30_PROFILE
    BatchTiming timing(timeSource,batchTicks);++batchAttempts;
#endif
    if(active)return Busy;
    if(!hardwareReady())return NotReady;
    uint32_t counter=0;
    if(channel->poll(&counter)!=TegraHost1x::Success)return NotReady;
    if(!programBatchCounterRange(counter,count))return BadArgument;
#if TEGRA30_PROFILE
    timing.next(1);
#endif
    if(!batchWorkspace) {
        batchWorkspace=new BatchWorkspace;if(!batchWorkspace)return NoMemory;
        batchWorkspaceBytes=sizeof(BatchWorkspace);
    }
    // No pointer in this construction workspace is submitted to DMA. The
    // owned command/vertex buffers and queue leases retain GPU lifetimes.
    BatchWorkspace &work=*static_cast<BatchWorkspace *>(batchWorkspace);work.reset();
    // Resolve the complete immutable input/resource set before taking any
    // lease or changing an MC mapping. ProgramInput owns all validated bytes.
    for(uint32_t i=0;i<count;++i) {
        if(!inputs[i] || !inputs[i]->get())return BadArgument;
        const ProgramFrame &f=*inputs[i]->get();work.frames[i]=&f;
        const TegraGPUProgram::Layout &layout=inputs[i]->validatedLayout;
        if(work.entry(f.target,ImageTarget)<0)return BadArgument;
        for(unsigned slot=0;slot<16;++slot)if(layout.samplerMask&(1U<<slot)) {
            const unsigned unit=f.fragmentUniforms.samplerUnits[slot];
            if(unit>=16 || work.entry(f.textures[unit],ImageTexture)<0)return BadArgument;
        }
        if(f.depthStencil.depthTest && work.entry(f.depth,ImageDepth)<0)return BadArgument;
        if(f.depthStencil.stencilTest && work.entry(f.stencil,ImageStencil)<0)return BadArgument;
    }
#if TEGRA30_COMPACT_VERTEX_WINDOWS
    {
        TegraBatchVertices::Draw draws[MaxProgramBatchDraws];
        for(uint32_t i=0;i<count;++i){draws[i].flags=work.frames[i]->flags;draws[i].attributeMask=inputs[i]->validatedLayout.attributeMask;}
        if(!TegraBatchVertices::compact(draws,count,work.vertexLayout))return BadArgument;
    }
#endif
    if(!pool.retain())return NoMemory;
    resources=&pool;active=true;owner=session;jobDraws=count;
    uint32_t result=BadArgument,vertexIOVA=0;
    // One pool lease per distinct ID retains its exact combined roles until
    // the final batch fence, including release/close of the client endpoint.
    for(unsigned i=0;i<work.count;++i) {
        BatchLease &lease=work.leases[i];result=retained?pool.leaseRetained(lease.id,lease.roles,lease.image):
            pool.lease(lease.id,lease.roles,lease.image);
        if(result!=Success)goto fail;
        resourceIDs[resourceCount++]=lease.id;
    }
#if TEGRA30_PROFILE
    timing.next(2);
#endif
    result=BadArgument;
    for(unsigned i=0;i<work.count;++i) {
        BatchLease &lease=work.leases[i];
        if(lease.roles&(ImageDepth|ImageStencil)) {
            if(lease.roles!=ImageDepth && lease.roles!=ImageStencil)goto fail;
            if(!imports->importLeasedAttachment(*domain,*lease.image,lease.mapped,
                lease.roles==ImageDepth?TegraGraphicsResources::Depth:TegraGraphicsResources::Stencil,&mc))goto fail;
        }else {
            const uint32_t roles=(lease.roles&ImageTarget?TegraGraphicsResources::Target:0U)|
                (lease.roles&ImageTexture?TegraGraphicsResources::Texture:0U);
            // Distinct resource IDs keep distinct leases; exact backing/role
            // aliases share the same map within this batch.
            unsigned previous=0;
            for(;previous<i;++previous)if(work.leases[previous].roles==lease.roles &&
                work.leases[previous].image->descriptor==lease.image->descriptor &&
                work.leases[previous].image->surfaceID==lease.image->surfaceID)break;
            if(previous<i)lease.mapped=work.leases[previous].mapped;
            else if(!imports->importLeasedImage(*domain,*lease.image,lease.mapped,roles,&mc))goto fail;
        }
    }
#if TEGRA30_PROFILE
    timing.next(3);
#endif
    if(!batchVertices)batchVertices=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,
        MaxProgramBatchDraws*ProgramVertexBytes,4096);
    if(!batchVertices || !batchVertices->getBytesNoCopy()){result=NoMemory;goto fail;}
    // Only accepted draws bind a vertex window. Keep the reusable slab fully
    // pinned, but do not dirty unused windows on a partial batch.
    memset(batchVertices->getBytesNoCopy(),0,work.vertexExtent(count));
    for(uint32_t i=0;i<count;++i) {
        const ProgramFrame &f=*work.frames[i];const uint32_t mask=inputs[i]->validatedLayout.attributeMask;
        uint32_t mode=0,verticesCount=0;if(!decodeProgramPrimitive(f.flags,mode,verticesCount))goto fail;
        for(unsigned slot=0;slot<16;++slot)if(mask&(1U<<slot)) {
            const unsigned offset=4*programAttributeWordOffset(f.flags,mask,slot);
            memcpy((uint8_t *)batchVertices->getBytesNoCopy()+work.vertexOffset(i)+offset,
                (const uint8_t *)f.attributes+offset,verticesCount*16);
        }
    }
    if(!imports->importVertices(*domain,batchVertices,MaxProgramBatchDraws*ProgramVertexBytes,vertexIOVA,&mc))goto fail;
#if TEGRA30_PROFILE
    timing.next(4);
#endif
    for(uint32_t i=0;i<count;++i) {
        const ProgramFrame &f=*work.frames[i];ProgramQuad &q=work.quads[i];
        const BatchLease *target=work.find(f.target);
        if(!target || !imports->describeImage(target->mapped,q.target))goto fail;
        if(f.x>q.target.width || f.y>q.target.height || f.width>q.target.width-f.x || f.height>q.target.height-f.y)goto fail;
        for(unsigned slot=0;slot<16;++slot)if(inputs[i]->validatedLayout.samplerMask&(1U<<slot)) {
            const unsigned unit=f.fragmentUniforms.samplerUnits[slot];const BatchLease *texture=work.find(f.textures[unit]);
            if(!texture || !imports->describeImage(texture->mapped,q.textures[unit]))goto fail;
            q.textureMask|=1U<<unit;
        }
        q.vertices.dma=vertexIOVA+work.vertexOffset(i);q.vertices.bytes=ProgramVertexBytes;
        q.flags=f.flags;q.linearMask=f.linearMask&q.textureMask;q.magLinearMask=f.magLinearMask;
        q.samplerMips=f.samplerMips;
        q.clip.x=f.x;q.clip.y=f.y;q.clip.width=f.width;q.clip.height=f.height;
        q.vertex=&f.vertex;q.fragment=&f.fragment;q.vertexUniforms=&f.vertexUniforms;q.fragmentUniforms=&f.fragmentUniforms;
        memcpy(q.viewport,f.viewport,sizeof(q.viewport));memcpy(q.samplerWrap,f.samplerWrap,sizeof(q.samplerWrap));
        memcpy(q.depthRange,f.depthRange,sizeof(q.depthRange));q.depthStencil=f.depthStencil;
        memcpy(q.polygonOffset,f.polygonOffset,sizeof(q.polygonOffset));
        for(unsigned attachment=0;attachment<2;++attachment) {
            const uint64_t id=attachment?f.stencil:f.depth;if(!id)continue;
            const BatchLease *lease=work.find(id);Image &image=attachment?q.stencil:q.depth;
            if(!lease || !imports->describeAttachment(lease->mapped,
                attachment?TegraGraphicsResources::Stencil:TegraGraphicsResources::Depth,image) ||
                image.width!=q.target.width || image.height!=q.target.height)goto fail;
        }
        work.items[i].quad=&q;work.items[i].compiled=inputs[i]->prepared();
    }
#if TEGRA30_PROFILE
    timing.next(5);
#endif
    {
        TegraHost1x::ProgramBatchPreparation preparation={imports,TegraGraphicsImports::Imports::prepareProgramBatchCallback};
        if(channel->submitProgramBatch(work.items,count,preparation,&fence)!=TegraHost1x::Success) {
            // Failed publication can hold all batch leases. Only a stopped,
            // drained channel permits cleanup; a live/faulted DMA keeps them.
            if(channel->poll(&counter)==TegraHost1x::Success) {
                if(imports->hasLease())imports->retire();cleanup();
            }
            return Error;
        }
    }
    submitted=true;{Receipt receipt={Version,fence};reply=receipt;}return Success;
fail:
    cleanup();return result;
}
}
