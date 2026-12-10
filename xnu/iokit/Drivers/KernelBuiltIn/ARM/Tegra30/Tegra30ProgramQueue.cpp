/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30RenderQueue.h"
#include "Tegra30RenderProgram.h"
#include "Tegra30ProgramInput.h"
#include "Tegra30GR3DProgram.h"
#include <string.h>
namespace TegraRender {
uint32_t Queue::submitProgram(uint32_t session,TegraSurfaceResources::Pool &pool,
                              const ProgramFrame &request,Receipt &reply) {
    TegraGPUProgram::Layout layout;
    if(validateProgramFrame(request,layout)!=Success)return BadArgument;
    return submitProgramChecked(session,pool,request,layout,reply);
}
uint32_t Queue::submitProgram(uint32_t session,TegraSurfaceResources::Pool &pool,
                              const ProgramInput &input,Receipt &reply) {
    if(!input.acquired || !input.storage)return BadArgument;
    return submitProgramChecked(session,pool,*input.get(),input.validatedLayout,reply,input.prepared());
}
uint32_t Queue::submitProgramChecked(uint32_t session,TegraSurfaceResources::Pool &pool,
                                    const ProgramFrame &request,const TegraGPUProgram::Layout &layout,Receipt &reply,
                                    const TegraGPUProgram::PreparedUpload *compiled) {
    uint32_t mode,count;
    if(!session || !decodeProgramPrimitive(request.flags,mode,count))return BadArgument;
    if(active)return Busy;
    if(!hardwareReady())return NotReady;
    uint32_t counter=0;
    if(channel->poll(&counter)!=TegraHost1x::Success)return NotReady;
    if(!pool.retain())return NoMemory;
    resources=&pool;active=true;owner=session;jobDraws=1;
    const Tegra30SurfaceDMA::Pinned *images[19]={0};
    uint32_t mapped[19]={0},units[16]={0},needed=0,result=BadArgument,depthIndex=0,stencilIndex=0;
    TegraGR3D::ProgramQuad q;memset(&q,0,sizeof(q));
    result=pool.lease(request.target,ImageTarget,images[0]);
    if(result!=Success)goto fail;
    resourceIDs[resourceCount++]=request.target;
    for(unsigned slot=0;slot<16;++slot)if(layout.samplerMask&(1U<<slot))
        needed|=1U<<request.fragmentUniforms.samplerUnits[slot];
    for(unsigned unit=0;unit<16;++unit)if(needed&(1U<<unit)) {
        unsigned index=1;
        for(;index<resourceCount;++index)if(resourceIDs[index]==request.textures[unit])break;
        if(index==resourceCount) {
            result=pool.lease(request.textures[unit],ImageTexture,images[index]);
            if(result!=Success)goto fail;
            resourceIDs[resourceCount++]=request.textures[unit];
        }
        units[unit]=index;
        if(images[0]->surfaceID==images[index]->surfaceID || images[0]->descriptor==images[index]->descriptor) {
            result=BadArgument;goto fail;
        }
    }
    result=BadArgument;
    if(request.x>images[0]->geometry.width || request.y>images[0]->geometry.height ||
       request.width>images[0]->geometry.width-request.x || request.height>images[0]->geometry.height-request.y)goto fail;
    for(unsigned i=0;i<resourceCount;++i) {
        unsigned alias=i;
        // Keep every distinct resource lease, but map a sampled backing once
        // even when multiple GL texture objects alias that IOSurface. Target
        // feedback was rejected above before reaching this mapping pass.
        for(unsigned previous=1;previous<i;++previous)
            if(images[previous]->descriptor==images[i]->descriptor &&
               images[previous]->surfaceID==images[i]->surfaceID){alias=previous;break;}
        if(alias!=i)mapped[i]=mapped[alias];
        else if(!imports->importLeasedImage(*domain,*images[i],mapped[i],
            i?TegraGraphicsResources::Texture:TegraGraphicsResources::Target,&mc))goto fail;
    }
    // Private attachments are distinct pool allocations, never IOSurface
    // aliases. Retain their exact role and geometry before mapping anything
    // into a writable depth/stencil render-target slot.
    if(request.depthStencil.depthTest) {
        depthIndex=resourceCount;
        result=pool.lease(request.depth,ImageDepth,images[depthIndex]);if(result!=Success)goto fail;
        resourceIDs[resourceCount++]=request.depth;
    }
    if(request.depthStencil.stencilTest) {
        stencilIndex=resourceCount;
        result=pool.lease(request.stencil,ImageStencil,images[stencilIndex]);if(result!=Success)goto fail;
        resourceIDs[resourceCount++]=request.stencil;
    }
    result=BadArgument;
    for(unsigned i=0;i<2;++i) {
        const unsigned index=i?stencilIndex:depthIndex;if(!index)continue;
        const uint32_t role=i?TegraGraphicsResources::Stencil:TegraGraphicsResources::Depth;
        const TegraDisplay::Geometry &g=images[index]->geometry;
        if(g.width!=images[0]->geometry.width || g.height!=images[0]->geometry.height ||
           !imports->importLeasedAttachment(*domain,*images[index],mapped[index],role,&mc) ||
           !imports->describeAttachment(mapped[index],role,i?q.stencil:q.depth))goto fail;
    }
    if(!imports->describeImage(mapped[0],q.target))goto fail;
    for(unsigned unit=0;unit<16;++unit)if(needed&(1U<<unit))
        if(!imports->describeImage(mapped[units[unit]],q.textures[unit]))goto fail;
    if(!vertices)vertices=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,4096,4096);
    if(!vertices || !vertices->getBytesNoCopy()){result=NoMemory;goto fail;}
    memset(vertices->getBytesNoCopy(),0,TegraGR3D::ProgramVertexBytes);
    for(unsigned slot=0;slot<16;++slot)if(layout.attributeMask&(1U<<slot)) {
        const unsigned offset=4*programAttributeWordOffset(request.flags,layout.attributeMask,slot);
        memcpy((uint8_t *)vertices->getBytesNoCopy()+offset,(const uint8_t *)request.attributes+offset,count*16);
    }
    if(!imports->importVertices(*domain,vertices,4096,q.vertices.dma,&mc))goto fail;
    q.vertices.bytes=4096;q.textureMask=needed;q.linearMask=request.linearMask&needed;
    q.flags=request.flags;
    memcpy(q.viewport,request.viewport,sizeof(q.viewport));
    memcpy(q.samplerWrap,request.samplerWrap,sizeof(q.samplerWrap));
    q.magLinearMask=request.magLinearMask;
    q.samplerMips=request.samplerMips;
    memcpy(q.depthRange,request.depthRange,sizeof(q.depthRange));
    q.depthStencil=request.depthStencil;
    memcpy(q.polygonOffset,request.polygonOffset,sizeof(q.polygonOffset));
    q.clip.x=request.x;q.clip.y=request.y;q.clip.width=request.width;q.clip.height=request.height;
    q.vertex=&request.vertex;q.fragment=&request.fragment;
    q.vertexUniforms=&request.vertexUniforms;q.fragmentUniforms=&request.fragmentUniforms;
    {
        TegraHost1x::ProgramPreparation prepare={imports,TegraGraphicsImports::Imports::prepareProgramCallback,compiled};
        if(channel->submitProgramQuad(q,prepare,&fence)!=TegraHost1x::Success) {
            // Cache publication may have acquired a lease without launching.
            // Only the existing stopped/drained check authorizes retirement.
            if(channel->poll(&counter)==TegraHost1x::Success) {
                if(imports->hasLease())imports->retire();
                cleanup();
            }
            return Error;
        }
    }
    // Command storage and vertex backing now own all submitted bytes. None
    // of the temporary views into request survive this call.
    submitted=true;{Receipt receipt={Version,fence};reply=receipt;}return Success;
fail:
    cleanup();return result;
}
}
