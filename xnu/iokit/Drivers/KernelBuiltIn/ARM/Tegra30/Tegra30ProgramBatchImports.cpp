/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsImports.h"
#include "Tegra30ProgramBatch.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
namespace TegraGraphicsImports {
bool Imports::prepareProgramBatchCallback(void *context,const TegraGR3D::ProgramBatchItem *items,
                                          uint32_t count,const TegraGR3D::ProgramBatchInfo &info) {
    return context && static_cast<Imports *>(context)->prepareProgramBatch(items,count,info);
}
bool Imports::prepareProgramBatch(const TegraGR3D::ProgramBatchItem *items,uint32_t count,
                                  const TegraGR3D::ProgramBatchInfo &info) {
    using namespace TegraGraphicsResources;
    if(leased || !items || !count || count>TegraGR3D::MaxProgramBatchDraws || info.drawCount!=count)return false;
    uint64_t outputs=0,inputs=0,vertexPins=0;unsigned firstTarget=MaxResources;
    uint32_t vertexFirst[MaxResources],vertexLast[MaxResources]={0};
    for(unsigned i=0;i<MaxResources;++i)vertexFirst[i]=0xffffffffU;
    for(uint32_t draw=0;draw<count;++draw) {
        if(!items[draw].quad)return false;
        const TegraGR3D::ProgramQuad &q=*items[draw].quad;
        TegraGR3D::ProgramCommandInfo checked;
        if(TegraGR3D::measureProgramQuad(q,31,checked,items[draw].compiled)!=TegraGR3D::ProgramReady)return false;
        const int target=image(q.target,Target),vertices=vertex(q.vertices);
        if(target<0 || vertices<0 || pins[target].descriptor==pins[vertices].descriptor)return false;
        const uint32_t offset=q.vertices.dma-pins[vertices].iova;
        if(offset>pins[vertices].bytes || TegraGR3D::ProgramVertexBytes>pins[vertices].bytes-offset)return false;
        if(offset<vertexFirst[vertices])vertexFirst[vertices]=offset;
        const uint32_t end=offset+TegraGR3D::ProgramVertexBytes;
        if(end>vertexLast[vertices])vertexLast[vertices]=end;
        if(firstTarget==MaxResources)firstTarget=(unsigned)target;
        outputs|=uint64_t(1)<<target;vertexPins|=uint64_t(1)<<vertices;
        for(unsigned unit=0;unit<16;++unit)if(checked.textureMask&(1U<<unit)) {
            const int texture=image(q.textures[unit],Texture);
            if(texture<0 || pins[target].descriptor==pins[texture].descriptor || imageIDs[target]==imageIDs[texture])return false;
            inputs|=uint64_t(1)<<texture;
        }
        if(q.depthStencil.depthTest) {
            const int depth=attachment(q.depth,Depth);if(depth<0)return false;
            outputs|=uint64_t(1)<<depth;
        }
        if(q.depthStencil.stencilTest) {
            const int stencil=attachment(q.stencil,Stencil);if(stencil<0)return false;
            outputs|=uint64_t(1)<<stencil;
        }
    }
    // A later draw must not overwrite any earlier/later draw's immutable
    // vertex bytes through an image alias, even when its own views differ.
    for(unsigned v=0;v<MaxResources;++v)if(vertexPins&(uint64_t(1)<<v))
        for(unsigned i=0;i<MaxResources;++i)if(((outputs|inputs)&(uint64_t(1)<<i)) &&
            pins[v].descriptor==pins[i].descriptor)return false;
    if(!table.beginProgramBatch(items,count,info))return false;
    leased=true;leasedTarget=firstTarget;outputCompleted=false;completedOutputs=0;leasedOutputs=0;
    uint64_t published=0;
    // Several GL resource IDs/mappings may refer to one IOSurface. Publish
    // and later advance its modification seed once for the complete batch.
    for(unsigned i=0;i<MaxResources;++i)if(outputs&(uint64_t(1)<<i)) {
        bool alias=false;
        for(unsigned previous=0;previous<i;++previous)if((leasedOutputs&(uint64_t(1)<<previous)) &&
            pins[previous].descriptor==pins[i].descriptor && imageIDs[previous]==imageIDs[i]){alias=true;break;}
        if(!alias)leasedOutputs|=uint64_t(1)<<i;
    }
    for(unsigned i=0;i<MaxResources;++i)if(leasedOutputs&(uint64_t(1)<<i)) {
        if(!publish(i,true))return false;
        published|=uint64_t(1)<<i;
    }
    for(unsigned i=0;i<MaxResources;++i)if(inputs&(uint64_t(1)<<i)) {
        bool alias=false;
        for(unsigned previous=0;previous<MaxResources;++previous)if((published&(uint64_t(1)<<previous)) &&
            pins[previous].descriptor==pins[i].descriptor && imageIDs[previous]==imageIDs[i]){alias=true;break;}
        if(!alias) {
            if(!publish(i,false))return false;
            published|=uint64_t(1)<<i;
        }
    }
    for(unsigned i=0;i<MaxResources;++i)if(vertexPins&(uint64_t(1)<<i)) {
        TimeSample sample(timeSource,timings.publish);TimeSample detail(timeSource,timings.publishPrivate);
        // Publish the union of this backing's bound windows once. In a partial
        // batch the unused part of the reusable slab is not GPU input.
        if(pins[i].descriptor->performOperation(kIOMemoryIncoherentIOStore,
            vertexFirst[i],vertexLast[i]-vertexFirst[i])!=kIOReturnSuccess)return false;
    }
    OSSynchronizeIO();return true;
}
}
