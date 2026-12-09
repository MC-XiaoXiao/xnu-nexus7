/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30RenderQueue.h"
#include "Tegra30GraphicsResources.h"
#include <IOKit/IOLib.h>
#include <string.h>
namespace TegraRender {
Queue::Queue():channel(0),imports(0),domain(0),vertices(0),batchVertices(0),batchWorkspace(0),batchWorkspaceBytes(0),owner(0),fence(0),
    active(false),submitted(false),drained(false),retireIdleCache(false),resources(0),resourceCount(0),jobDraws(1),timeSource(0),cleanupTicks(0){memset(&mc,0,sizeof(mc));memset(resourceIDs,0,sizeof(resourceIDs));
#if TEGRA30_PROFILE
    memset(batchTicks,0,sizeof(batchTicks));batchAttempts=0;
#endif
}
Queue::~Queue() {
    // This slab contains CPU construction scratch only. GPU command/vertex
    // storage and every retained resource keep their existing drain lifetime.
    if(batchWorkspace)IOFree(batchWorkspace,batchWorkspaceBytes);
}
bool Queue::hardwareReady() const {
    return channel && imports && domain && domain->installed && domain->nv2Bound &&
        !domain->updateQuarantined && mc.read && mc.write && mc.barrier && mc.owns && mc.publishTables;
}
bool Queue::configure(TegraHost1x::Channel &c,TegraGraphicsImports::Imports &i,
                      Tegra30SMMU::Domain &d,const Tegra30MC::Operations &ops) {
    if(active || vertices || channel || !d.installed || !d.nv2Bound || d.updateQuarantined ||
       !ops.read || !ops.write || !ops.barrier || !ops.owns || !ops.publishTables)return false;
    channel=&c;imports=&i;domain=&d;mc=ops;return true;
}
bool Queue::cleanup() {
    TegraGraphicsImports::TimeSample sample(timeSource,cleanupTicks);
    if(imports && !imports->releaseJob(&mc))return false;
    // Idle image imports own registry references, which can also retain a
    // wrapped file's UPL after its task exits. A closed session must not leave
    // those pins waiting for cache pressure or final provider destruction.
    if(retireIdleCache && imports) {
        if(!imports->releaseAll(&mc))return false;
        retireIdleCache=false;
    }
    if(vertices && (!imports || !imports->keepsIdleMappings())){vertices->release();vertices=0;}
    if(batchVertices && (!imports || !imports->keepsIdleMappings())){batchVertices->release();batchVertices=0;}
    if(resources) {
        for(unsigned i=0;i<resourceCount;++i)resources->retire(resourceIDs[i]);
        resourceCount=0;resources->dropReference();resources=0;
    }
    owner=fence=0;active=submitted=drained=false;return true;
}
uint32_t Queue::submit(uint32_t session,uintptr_t task,const Frame &request,Receipt &reply) {
    if(!session || !task || !validate(request))return BadArgument;
    if(active)return Busy;
    if(!hardwareReady())return NotReady;
    uint32_t counter=0;
    // Confirm idle before any PTE mutation; Channel also rechecks immediately
    // before launch. A failed ownership check never authorizes reclamation.
    if(channel->poll(&counter)!=TegraHost1x::Success)return NotReady;
    active=true;owner=session;jobDraws=1;
    return submitImages(task,request,0,0,0,reply);
}
uint32_t Queue::submit(uint32_t session,TegraSurfaceResources::Pool &pool,const ResourceFrame &request,Receipt &reply) {
    return submitResources(session,pool,request,0,0,reply);
}
uint32_t Queue::submit(uint32_t session,TegraSurfaceResources::Pool &pool,const ImageQuad &request,Receipt &reply) {
    if(!validate(request))return BadArgument;
    ResourceFrame frame={Version,Copy,request.target,request.source,0,request.flags,0};
    return submitResources(session,pool,frame,&request,0,reply);
}
uint32_t Queue::submit(uint32_t session,TegraSurfaceResources::Pool &pool,const ImageComposite &request,Receipt &reply) {
    if(!validate(request))return BadArgument;
    ResourceFrame frame={Version,SourceOver,request.quad.target,request.quad.source,request.background,request.quad.flags,0};
    return submitResources(session,pool,frame,&request.quad,&request.opacity,reply);
}
uint32_t Queue::submitResources(uint32_t session,TegraSurfaceResources::Pool &pool,
                               const ResourceFrame &request,const ImageQuad *quad,const uint32_t *opacity,Receipt &reply) {
    if(!session || !validate(request))return BadArgument;
    if(active)return Busy;
    if(!hardwareReady())return NotReady;
    uint32_t counter=0;
    if(channel->poll(&counter)!=TegraHost1x::Success)return NotReady;
    if(!pool.retain())return NoMemory;
    resources=&pool;active=true;owner=session;jobDraws=1;
    const Tegra30SurfaceDMA::Pinned *images[3]={0,0,0};
    const uint64_t ids[3]={request.target,request.source,request.background};
    unsigned count=request.operation==SourceOver?3:2;
    for(unsigned i=0;i<count;++i) {
        if(i==2 && ids[2]==ids[1]){images[2]=images[1];continue;}
        uint32_t status=pool.lease(ids[i],i?ImageTexture:ImageTarget,images[i]);
        if(status!=Success){cleanup();return status;}
        resourceIDs[resourceCount++]=ids[i];
    }
    // Different resource IDs may import the same IOSurface. Reject physical
    // render-target feedback before mapping, not merely token equality.
    for(unsigned i=1;i<count;++i)if(images[0]->surfaceID==images[i]->surfaceID ||
        images[0]->descriptor==images[i]->descriptor){cleanup();return BadArgument;}
    if(quad && (quad->x>images[0]->geometry.width || quad->y>images[0]->geometry.height ||
        quad->width>images[0]->geometry.width-quad->x || quad->height>images[0]->geometry.height-quad->y)) {
        cleanup();return BadArgument;
    }
    if(opacity && (images[2]->geometry.width!=images[0]->geometry.width ||
        images[2]->geometry.height!=images[0]->geometry.height)) {cleanup();return BadArgument;}
    Frame frame={Version,request.operation,images[0]->surfaceID,images[1]->surfaceID,
        count==3?images[2]->surfaceID:0,request.flags,{0,0}};
    return submitImages(0,frame,images,quad,opacity,reply);
}
uint32_t Queue::submitImages(uintptr_t task,const Frame &request,const Tegra30SurfaceDMA::Pinned *const *images,const ImageQuad *quad,const uint32_t *opacity,Receipt &reply) {
    uint32_t target=0,source=0,background=0,vertex=0;
    uint32_t counter=0;
    uint32_t result=BadArgument;
    TegraGR3D::SourceOverQuad q={};
    using namespace TegraGraphicsResources;
    if(!(images?imports->importLeasedImage(*domain,*images[0],target,Target,&mc):
                imports->importOwnedSurface(*domain,task,request.target,target,Target,&mc)) ||
       !(images?imports->importLeasedImage(*domain,*images[1],source,Texture,&mc):
                imports->importOwnedSurface(*domain,task,request.source,source,Texture,&mc)) ||
       !imports->describeImage(target,q.source.target) ||
       !imports->describeImage(source,q.source.texture))goto fail;
    if(request.operation==SourceOver) {
        if(request.background==request.source)background=source;
        else if(!(images?imports->importLeasedImage(*domain,*images[2],background,Texture,&mc):
                           imports->importOwnedSurface(*domain,task,request.background,background,Texture,&mc)))goto fail;
        if(!imports->describeImage(background,q.background))goto fail;
    }
    // The queue is exclusive and its previous job has proven OP_DONE and
    // FIFO drain. Reuse private storage only after that ownership boundary.
    if(!vertices)vertices=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,4096,4096);
    if(!vertices || !vertices->getBytesNoCopy()){result=NoMemory;goto fail;}
    // Separate vec4 position and UV arrays, triangle strip. All bits are exact
    // IEEE754 constants; kernel code never uses floating-point instructions.
    // This is our fixed primitive, not a guessed GLEngine packed vertex layout.
    {
        static const uint32_t canonical[32]={
            0xbf800000,0xbf800000,0,0x3f800000, 0x3f800000,0xbf800000,0,0x3f800000,
            0xbf800000,0x3f800000,0,0x3f800000, 0x3f800000,0x3f800000,0,0x3f800000,
            0,0,0,0x3f800000, 0x3f800000,0,0,0x3f800000,
            0,0x3f800000,0,0x3f800000, 0x3f800000,0x3f800000,0,0x3f800000};
        memset(vertices->getBytesNoCopy(),0,4096);
        if(quad) {
            memcpy(vertices->getBytesNoCopy(),quad->positions,sizeof(quad->positions));
            memcpy((uint8_t *)vertices->getBytesNoCopy()+64,quad->uv,sizeof(quad->uv));
        }else memcpy(vertices->getBytesNoCopy(),canonical,sizeof(canonical));
        if(!quad && (request.flags&(Transpose|FlipX|FlipY))) {
            uint32_t *v=(uint32_t *)vertices->getBytesNoCopy();
            for(unsigned corner=0;corner<4;++corner) {
                uint32_t u=v[16+4*corner],t=v[17+4*corner];
                if(request.flags&Transpose) {uint32_t prior=u;u=t;t=prior;}
                // Canonical coordinates are exactly0/1. No caller-supplied
                // float or GPU command is interpreted at this boundary.
                if(request.flags&FlipX)u=u?0U:0x3f800000U;
                if(request.flags&FlipY)t=t?0U:0x3f800000U;
                v[16+4*corner]=u;v[17+4*corner]=t;
            }
        }
    }
    if(!imports->importVertices(*domain,vertices,4096,vertex,&mc))goto fail;
    q.source.vertices.dma=vertex;q.source.vertices.bytes=128;
    q.source.linearFilter=(request.flags&LinearFilter)!=0;
    q.source.opaqueAlpha=(request.flags&OpaqueTargetAlpha)!=0;
    // Validate geometry without an additional 4 KiB stack packet buffer. The
    // channel builds/checks packets into its private command page at launch.
    if(opacity) {
        TegraGR3D::CompositeQuad composite={q,{quad->x,quad->y,quad->width,quad->height},*opacity};
        if(!TegraGR3D::validateCompositeBindings(composite,0))goto fail;
    }else if(!(request.operation==Copy?TegraGR3D::validateCopyBindings(q.source,0):
         TegraGR3D::validateSourceOverBindings(q,0)))goto fail;
    {
        TegraHost1x::Result launched;
        if(opacity) {
            TegraGR3D::CompositeQuad composite={q,{quad->x,quad->y,quad->width,quad->height},*opacity};
            launched=channel->submitCompositeQuad(composite,&fence);
        }else if(quad) {
            TegraGR3D::ClippedCopyQuad clipped={q.source,{quad->x,quad->y,quad->width,quad->height}};
            launched=channel->submitClippedCopyQuad(clipped,&fence);
        }else launched=request.operation==Copy?
            channel->submitCopyQuad(q.source,&fence):channel->submitSourceOverQuad(q,&fence);
        if(launched!=TegraHost1x::Success) {
            // Publication can acquire a lease even if DMA never launches.
            // Only Channel's stopped/empty idle check permits releasing it.
            if(channel->poll(&counter)==TegraHost1x::Success) {
                if(imports->hasLease())imports->retire();
                cleanup();
            }
            return Error;
        }
    }
    { submitted=true;Receipt receipt={Version,fence};reply=receipt;return Success; }
fail:
    // No launch attempted. releaseAll preserves any MC-quarantined pins and
    // keeps active=true on failure, preventing this queue from being reused.
    cleanup();return result;
}
uint32_t Queue::collect(uint32_t *completed) {
    if(!active)return NotReady;
    if(!submitted) {
        if(imports->hasLease()) {
            uint32_t ignored=0;
            if(channel->poll(&ignored)!=TegraHost1x::Success)return Error;
            imports->retire();
        }
        cleanup();return Error;
    }
    if(!drained) {
        uint32_t observed=0;
        TegraHost1x::Result result=channel->poll(&observed);
        if(result==TegraHost1x::Pending)return Pending;
        if(result!=TegraHost1x::Success || observed!=fence)return Error;
        // A transient output cache failure preserves the fence and all pins;
        // the next finish can retry it without resubmitting GPU commands.
        if(!imports->completeOutput())return Error;
        imports->retire();drained=true;
    }
    uint32_t done=fence;
    if(!cleanup())return Error;
    if(completed)*completed=done;return Success;
}
uint32_t Queue::finish(uint32_t session,uint32_t *completed) {
    if(!session || !completed)return BadArgument;
    if(!active)return NotReady;
    if(owner!=session)return Busy;
    return collect(completed);
}
void Queue::abandon(uint32_t session) {
    if(!session)return;
    if(owns(session))owner=0;
    retireIdleCache=true;
    // The provider lock excludes new submissions. Even an idle software
    // queue must confirm channel idleness before changing live MC mappings.
    // Active jobs keep every pin until collect() completes normal retirement.
    uint32_t ignored=0;
    if(!active && channel && imports &&
       channel->poll(&ignored)==TegraHost1x::Success && imports->releaseAll(&mc))
        retireIdleCache=false;
}
uint32_t Queue::reap(uint32_t *completed) {
    if(!completed)return BadArgument;
    if(!active)return NotReady;
    if(owner)return Busy;
    return collect(completed);
}
uint32_t Queue::poll(uint32_t *completed) {
    if(!completed)return BadArgument;
    return collect(completed);
}
bool Queue::shutdown() {
    if(active) {
        uint32_t completed=0;collect(&completed);
        if(active)return false;
    }
    if(!cleanup() || (imports && !imports->releaseAll(&mc)))return false;
    if(vertices){vertices->release();vertices=0;}
    if(batchVertices){batchVertices->release();batchVertices=0;}
    if(batchWorkspace)IOFree(batchWorkspace,batchWorkspaceBytes);
    batchWorkspace=0;batchWorkspaceBytes=0;
    channel=0;imports=0;domain=0;return true;
}
}
