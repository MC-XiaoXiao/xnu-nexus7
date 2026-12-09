/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsImports.h"
#include "Tegra30GR3DProgram.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <string.h>
namespace TegraGraphicsImports {
bool Imports::importLeasedAttachment(Tegra30SMMU::Domain &domain,const Tegra30SurfaceDMA::Pinned &backing,
    uint32_t &iova,uint32_t role,const Tegra30MC::Operations *live) {
    using namespace TegraGraphicsResources;
    const uint32_t format=role==Depth?TegraAttachment::Depth16:role==Stencil?TegraAttachment::Stencil8:0;
    if(!format || domain.kind!=Tegra30DMA::GR3DNV || !backing.descriptor || !backing.prepared ||
       backing.domain || backing.surfaceID || !TegraAttachment::geometry(backing.geometry) ||
       backing.geometry.format!=format || backing.bytes!=backing.geometry.bytes)return false;
    int slot=available(live);if(slot<0 || !Tegra30SurfaceDMA::borrow(backing,pins[slot]))return false;
    pins[slot].geometry=backing.geometry;imageIDs[slot]=0;
    uint32_t allocated=0;
    if(!reserve(slot,allocated,live)){Tegra30SurfaceDMA::unpin(pins[slot]);return false;}
    if(!map(domain,slot,allocated,role,live)) {
        if(!pins[slot].descriptor)space.release(allocated,&pins[slot]);return false;
    }
    iova=allocated;return true;
}
bool Imports::describeAttachment(uint32_t iova,uint32_t role,TegraGR3D::Image &out) const {
    using namespace TegraGraphicsResources;
    const uint32_t format=role==Depth?TegraAttachment::Depth16:role==Stencil?TegraAttachment::Stencil8:0;
    if(!format)return false;
    for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];const TegraDisplay::Geometry &g=p.geometry;
        if(roles[i]!=role || imageIDs[i] || !p.descriptor || !p.prepared || p.iova!=iova || !p.domain ||
           !p.domain->installed || !p.domain->nv2Bound || p.domain->updateQuarantined ||
           !TegraAttachment::geometry(g) || g.format!=format || g.bytes!=p.bytes)continue;
        TegraGR3D::Image image={{p.iova,p.bytes},g.width,g.height,g.row,role==Depth?11U:3U};out=image;return true;
    }
    return false;
}
int Imports::attachment(const TegraGR3D::Image &image,uint32_t role) const {
    TegraGR3D::Image actual;
    if(!describeAttachment(image.buffer.dma,role,actual) || memcmp(&actual,&image,sizeof(image)))return -1;
    for(unsigned i=0;i<TegraGraphicsResources::MaxResources;++i)
        if(pins[i].descriptor && pins[i].iova==image.buffer.dma && roles[i]==role)return (int)i;
    return -1;
}
bool Imports::prepareProgramCallback(void *context,const TegraGR3D::ProgramQuad &q,const TegraGR3D::ProgramCommandInfo &info,
                                    const TegraGPUProgram::PreparedUpload *compiled) {
    return context && static_cast<Imports *>(context)->prepareProgram(q,info,compiled);
}
bool Imports::prepareProgram(const TegraGR3D::ProgramQuad &q,const TegraGR3D::ProgramCommandInfo &info,
                             const TegraGPUProgram::PreparedUpload *compiled) {
    if(leased)return false;
    int target=image(q.target,TegraGraphicsResources::Target),vertices=vertex(q.vertices),textures[16],depth=-1,stencil=-1;
    if(target<0 || vertices<0 || pins[target].descriptor==pins[vertices].descriptor)return false;
    for(unsigned unit=0;unit<16;++unit)if(info.textureMask&(1U<<unit)) {
        textures[unit]=image(q.textures[unit],TegraGraphicsResources::Texture);
        int texture=textures[unit];
        if(texture<0 || pins[target].descriptor==pins[texture].descriptor ||
           imageIDs[target]==imageIDs[texture])return false;
    }
    if(q.depthStencil.depthTest)depth=attachment(q.depth,TegraGraphicsResources::Depth);
    if(q.depthStencil.stencilTest)stencil=attachment(q.stencil,TegraGraphicsResources::Stencil);
    if((q.depthStencil.depthTest && depth<0) || (q.depthStencil.stencilTest && stencil<0))return false;
    // Independently revalidates the program-derived texture mask before any
    // lease is acquired. An invented info cannot omit a sampled image.
    if(!table.beginProgram(q,info,compiled))return false;
    leased=true;leasedTarget=(unsigned)target;outputCompleted=false;
    leasedOutputs=uint64_t(1)<<target;completedOutputs=0;
    if(depth>=0)leasedOutputs|=uint64_t(1)<<depth;
    if(stencil>=0)leasedOutputs|=uint64_t(1)<<stencil;
    // Cache publication failure retains backing, as on the fixed pipeline.
    // No channel launch follows failure; caller proves drain before retirement.
    if(!publish(target,true))return false;
    {
        TimeSample sample(timeSource,timings.publish);
        TimeSample detail(timeSource,timings.publishPrivate);
        // Both legacy attribute slots and densely packed triangle lists stay
        // within the validated 1 KiB window read by this job; the
        // rest of the pinned page is neither vertex input nor GPU output.
        // vertex() checked the complete view and beginProgram checked the
        // minimum window before acquiring the lease. Preserve interior views.
        const uint32_t offset=q.vertices.dma-pins[vertices].iova;
        if(pins[vertices].descriptor->performOperation(kIOMemoryIncoherentIOStore,
            offset,TegraGR3D::ProgramVertexBytes)!=kIOReturnSuccess)return false;
    }
    if((depth>=0 && !publish(depth,true)) || (stencil>=0 && !publish(stencil,true)))return false;
    for(unsigned unit=0;unit<16;++unit)if(info.textureMask&(1U<<unit))
        if(!publish(textures[unit],false))return false;
    OSSynchronizeIO();return true;
}
}
