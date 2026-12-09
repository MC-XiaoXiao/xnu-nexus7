/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsImports.h"
#include "Tegra30Surface.h"
#include "Tegra30TextureLayout.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
namespace TegraGraphicsImports {
using namespace TegraGraphicsResources;
static uint32_t hardwareColorFormat(uint32_t format) {
    switch(format) {
    case TegraDisplay::RGB565:return TegraGR3D::RGB565;
    case TegraDisplay::RGBA4444:return TegraGR3D::RGBA4444;
    case TegraDisplay::RGBA5551:return TegraGR3D::RGBA5551;
    case TegraDisplay::RGBA:return TegraGR3D::RGBA8888;
    case TegraDisplay::BGRA:return TegraGR3D::BGRA8888;
    default:return 0;
    }
}
Imports::Imports():leased(false),cacheImages(false),jobImages(0),evictionCursor(0),cacheHits(0),cacheMisses(0),cacheEvictions(0),leasedTarget(MaxResources),outputCompleted(false),leasedOutputs(0),completedOutputs(0),timeSource(0){
    for(unsigned i=0;i<MaxResources;++i) {
        cached[i]=displaySnapshots[i]=false;roles[i]=imageIDs[i]=surfaceUses[i].id=0;surfaceUses[i].backing=0;
    }
}
bool Imports::hasSurfaceUses() const {
    for(unsigned i=0;i<MaxResources;++i)if(surfaceUses[i].id)return true;
    return false;
}
int Imports::empty() const {
    if(leased || hasSurfaceUses())return -1;
    for(unsigned i=0;i<MaxResources;++i)if(!pins[i].descriptor)return i;
    return -1;
}
bool Imports::evict(const Tegra30MC::Operations *live) {
    if(!cacheImages || leased || hasSurfaceUses())return false;
    for(unsigned n=0;n<MaxResources;++n) {
        unsigned i=(evictionCursor+n)%MaxResources;
        if(!cached[i] || (jobImages&(uint64_t(1)<<i)))continue;
        if(!remove(pins[i].iova,live))return false;
        evictionCursor=(i+1)%MaxResources;++cacheEvictions;return true;
    }
    return false;
}
int Imports::available(const Tegra30MC::Operations *live) {
#if TEGRA30_PROFILE
    TimeSample sample(timeSource,timings.available);
#endif
    int slot=empty();
    if(slot<0 && evict(live))slot=empty();
    return slot;
}
bool Imports::reserve(unsigned i,uint32_t &address,const Tegra30MC::Operations *live) {
#if TEGRA30_PROFILE
    TimeSample sample(timeSource,timings.reserve);
#endif
    while(!space.reserve(pins[i].bytes,&pins[i],address))if(!evict(live))return false;
    return true;
}
bool Imports::map(Tegra30SMMU::Domain &domain,unsigned i,uint32_t iova,uint32_t role,const Tegra30MC::Operations *live) {
    TimeSample sample(timeSource,timings.map);
    uint32_t permissions=Tegra30DMA::Read;
    if(role&(Target|Depth|Stencil))permissions|=Tegra30DMA::Write;
    bool mapped=false;
    if(domain.installed) {
        if(live)mapped=Tegra30SurfaceDMA::mapInstalled(domain,*live,pins[i],iova,permissions)==Tegra30SMMU::UpdateApplied;
    } else mapped=Tegra30SurfaceDMA::mapPinned(domain,pins[i],iova,permissions);
    // On quarantine preserve the pin and its domain association. It is not
    // usable and is not registered; only verified recovery may reclaim it.
    if(!mapped){Tegra30SurfaceDMA::unpin(pins[i]);return false;}
    if(!table.add(iova,pins[i].bytes,role,&pins[i])) {
        if(domain.installed && live)Tegra30SurfaceDMA::unmapInstalled(pins[i],*live);
        Tegra30SurfaceDMA::unpin(pins[i]);return false;
    }
    roles[i]=role;return true;
}
bool Imports::importSurface(Tegra30SMMU::Domain &domain,uint32_t id,uint32_t &iova,uint32_t role,const Tegra30MC::Operations *live) {
    return surface(domain,0,id,iova,role,live);
}
bool Imports::importOwnedSurface(Tegra30SMMU::Domain &domain,uintptr_t owner,uint32_t id,uint32_t &iova,uint32_t role,const Tegra30MC::Operations *live) {
    return owner && surface(domain,owner,id,iova,role,live);
}
bool Imports::surface(Tegra30SMMU::Domain &domain,uintptr_t owner,uint32_t id,uint32_t &iova,uint32_t role,const Tegra30MC::Operations *live) {
    if(!role || (role&~(Target|Texture)) || domain.kind!=Tegra30DMA::GR3DNV)return false;
    int slot=available(live);if(slot<0)return false;
    if(!(owner?Tegra30SurfaceDMA::pinOwnedSurface(owner,id,pins[slot]):
         Tegra30SurfaceDMA::pinSurface(id,pins[slot])))return false;
    imageIDs[slot]=id;
    const TegraDisplay::Geometry &g=pins[slot].geometry;
    if(!TegraDisplay::geometry(g) || (g.row&15) || ((role&Texture) && g.row!=TegraTexture::colorRow(g.width,g.elementBytes))) {
        Tegra30SurfaceDMA::unpin(pins[slot]);return false;
    }
    uint32_t allocated=0;
    if(!reserve(slot,allocated,live)){Tegra30SurfaceDMA::unpin(pins[slot]);return false;}
    if(!map(domain,slot,allocated,role,live)) {
        if(!pins[slot].descriptor)space.release(allocated,&pins[slot]);
        return false;
    }
    iova=allocated;return true;
}
bool Imports::describeImage(uint32_t iova,TegraGR3D::Image &out) const {
    for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];
        if(!p.descriptor || (!imageIDs[i] && !displaySnapshots[i]) || p.iova!=iova || !p.domain ||
           !p.domain->installed || !p.domain->nv2Bound || p.domain->updateQuarantined)continue;
        const TegraDisplay::Geometry &g=p.geometry;
        TegraGR3D::Image image={{p.iova,p.bytes},g.width,g.height,g.row,
            hardwareColorFormat(g.format)};
        out=image;return true;
    }
    return false;
}
bool Imports::importLeasedImage(Tegra30SMMU::Domain &domain,const Tegra30SurfaceDMA::Pinned &backing,
                                uint32_t &iova,uint32_t role,const Tegra30MC::Operations *live) {
    if(!role || (role&~(Target|Texture)) || domain.kind!=Tegra30DMA::GR3DNV ||
       !backing.descriptor || !backing.prepared || backing.domain || !backing.surfaceID ||
       !TegraDisplay::geometry(backing.geometry) || backing.bytes!=backing.geometry.bytes ||
       (backing.geometry.row&15) || ((role&Texture) && backing.geometry.row!=TegraTexture::colorRow(backing.geometry.width,backing.geometry.elementBytes)))return false;
    if(leased || hasSurfaceUses() || domain.updateQuarantined)return false;
    if(cacheImages)for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];
        if(cached[i] && roles[i]==role && p.domain==&domain && p.descriptor==backing.descriptor &&
           imageIDs[i]==backing.surfaceID && p.bytes==backing.bytes &&
           !memcmp(&p.geometry,&backing.geometry,sizeof(p.geometry))) {
            jobImages|=uint64_t(1)<<i;++cacheHits;iova=p.iova;return true;
        }
    }
    int slot=available(live);if(slot<0)return false;
    if(cacheImages) {
#if TEGRA30_PROFILE
        TimeSample sample(timeSource,timings.pin);
#endif
        // The pool lease authorizes the request, but may end immediately on
        // completion. Cache ownership must not borrow its page list/lifetime.
        if(!Tegra30SurfaceDMA::pinSurface(backing.surfaceID,pins[slot]))return false;
        if(pins[slot].descriptor!=backing.descriptor || pins[slot].bytes!=backing.bytes ||
           memcmp(&pins[slot].geometry,&backing.geometry,sizeof(backing.geometry))) {
            Tegra30SurfaceDMA::unpin(pins[slot]);return false;
        }
        ++cacheMisses;
    }else if(!Tegra30SurfaceDMA::borrow(backing,pins[slot]))return false;
    pins[slot].geometry=backing.geometry;
    imageIDs[slot]=backing.surfaceID;
    uint32_t allocated=0;
    if(!reserve(slot,allocated,live)){Tegra30SurfaceDMA::unpin(pins[slot]);return false;}
    if(!map(domain,slot,allocated,role,live)) {
        if(!pins[slot].descriptor)space.release(allocated,&pins[slot]);return false;
    }
    cached[slot]=cacheImages;jobImages|=uint64_t(1)<<slot;
    iova=allocated;return true;
}
bool Imports::importVertices(Tegra30SMMU::Domain &domain,IOMemoryDescriptor *descriptor,uint32_t bytes,uint32_t &iova,const Tegra30MC::Operations *live) {
    if(domain.kind!=Tegra30DMA::GR3DNV || leased || hasSurfaceUses() || domain.updateQuarantined)return false;
    if(cacheImages)for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];
        if(cached[i] && roles[i]==Vertex && p.domain==&domain &&
           p.descriptor==descriptor && p.bytes==bytes) {
            jobImages|=uint64_t(1)<<i;iova=p.iova;return true;
        }
    }
    int slot=available(live);if(slot<0 || !Tegra30SurfaceDMA::pin(descriptor,bytes,pins[slot]))return false;
    imageIDs[slot]=0;
    uint32_t allocated=0;
    if(!reserve(slot,allocated,live)){Tegra30SurfaceDMA::unpin(pins[slot]);return false;}
    if(!map(domain,slot,allocated,Vertex,live)) {
        if(!pins[slot].descriptor)space.release(allocated,&pins[slot]);
        return false;
    }
    cached[slot]=cacheImages;jobImages|=uint64_t(1)<<slot;
    iova=allocated;return true;
}
int Imports::image(const TegraGR3D::Image &image,uint32_t role) const {
    for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];
        if(!(roles[i]&role) || (!imageIDs[i] && !displaySnapshots[i]) || !p.descriptor || !p.prepared || !p.domain ||
           !p.domain->installed || !p.domain->nv2Bound || p.domain->updateQuarantined)continue;
        const TegraDisplay::Geometry &g=p.geometry;
        uint32_t format=hardwareColorFormat(g.format);
        if(image.buffer.dma==p.iova && image.buffer.bytes==p.bytes && image.width==g.width &&
           image.height==g.height && image.pitch==g.row && image.format==format)return i;
    }
    return -1;
}
int Imports::vertex(const TegraGR3D::Buffer &buffer) const {
    for(unsigned i=0;i<MaxResources;++i) {
        const Tegra30SurfaceDMA::Pinned &p=pins[i];
        if(roles[i]!=Vertex || !p.descriptor || !p.prepared || !p.domain ||
           !p.domain->installed || !p.domain->nv2Bound || p.domain->updateQuarantined ||
           buffer.dma<p.iova || buffer.bytes>p.bytes)continue;
        if(buffer.bytes>=128 && buffer.dma-p.iova<=p.bytes-buffer.bytes)return i;
    }
    return -1;
}
bool Imports::publish(unsigned i,bool output,bool prepare) {
    TimeSample sample(timeSource,prepare?timings.publish:timings.complete);
    TimeSample detail(prepare?timeSource:0,!imageIDs[i]?timings.publishPrivate:
        output?timings.publishTarget:timings.publishTexture);
    // Image IDs are registry-backed even when this queue pin borrows the
    // pool's registry reference. Vertices have no surface ID. CPU ownership
    // acquisition is serialized by the provider lock through this launch.
    if(imageIDs[i] && !takeSurfaceUse(i,output))return false;
    if(imageIDs[i])return (prepare?
        TegraDisplay::prepareSurfaceGPUBacking(imageIDs[i],pins[i].descriptor):
        TegraDisplay::completeSurfaceGPUBacking(imageIDs[i],pins[i].descriptor))==kIOReturnSuccess;
    // Private vertices/attachments do not participate in IOSurface CPU access
    // intervals, so retain their explicit per-job cache publication.
    return pins[i].descriptor->performOperation(output?kIOMemoryIncoherentIOFlush:kIOMemoryIncoherentIOStore,
        0,pins[i].bytes)==kIOReturnSuccess;
}
bool Imports::takeSurfaceUse(unsigned i,bool output) {
    if(!imageIDs[i] || !pins[i].descriptor)return false;
    // Repeated sampler units and separately imported aliases own one vote
    // for this exact registry/backing pair, not one vote per GL resource ID.
    for(unsigned previous=0;previous<MaxResources;++previous)
        if(surfaceUses[previous].id==imageIDs[i] && surfaceUses[previous].backing==pins[i].descriptor)
            return TegraDisplay::surfaceGPUAccess(imageIDs[i],output)==kIOReturnSuccess;
    if(TegraDisplay::retainSurfaceGPUUse(imageIDs[i],pins[i].descriptor,output)!=kIOReturnSuccess)return false;
    surfaceUses[i].id=imageIDs[i];surfaceUses[i].backing=pins[i].descriptor;return true;
}
bool Imports::releaseSurfaceUses(bool retainedImages) {
    // A vote owns a registry reference independently of the pins below.
    // Its backing pointer stays valid for identity comparison after unpin.
    if(leased)return false;
    for(unsigned i=0;i<MaxResources;++i)if(pins[i].descriptor &&
        (!retainedImages || !cached[i] || !pins[i].domain || pins[i].domain->updateQuarantined))return false;
    for(unsigned i=0;i<MaxResources;++i)if(surfaceUses[i].id) {
        if(!TegraDisplay::releaseSurfaceGPUUse(surfaceUses[i].id,surfaceUses[i].backing))return false;
        surfaceUses[i].id=0;surfaceUses[i].backing=0;
    }
    return true;
}
bool Imports::prepareCopy(const TegraGR3D::CopyQuad &q) {
    if(leased)return false;
    int target=image(q.target,Target),texture=image(q.texture,Texture),vertices=vertex(q.vertices);
    if(target<0 || texture<0 || vertices<0 || !table.beginCopy(q))return false;
    leased=true;leasedTarget=(unsigned)target;outputCompleted=false;
    leasedOutputs=uint64_t(1)<<target;completedOutputs=0;
    if(!publish(target,true) || !publish(texture,false) || !publish(vertices,false))return false;
    OSSynchronizeIO();return true;
}
bool Imports::prepareSourceOver(const TegraGR3D::SourceOverQuad &q) {
    if(leased)return false;
    int target=image(q.source.target,Target),texture=image(q.source.texture,Texture);
    int background=image(q.background,Texture),vertices=vertex(q.source.vertices);
    if(target<0 || texture<0 || background<0 || vertices<0 || !table.beginSourceOver(q))return false;
    leased=true;leasedTarget=(unsigned)target;outputCompleted=false;
    leasedOutputs=uint64_t(1)<<target;completedOutputs=0;
    if(!publish(target,true) || !publish(texture,false) || !publish(background,false) || !publish(vertices,false))return false;
    OSSynchronizeIO();return true;
}
bool Imports::remove(uint32_t iova,const Tegra30MC::Operations *live) {
    if(leased)return false;
    for(unsigned i=0;i<MaxResources;++i)if(pins[i].descriptor && pins[i].domain && pins[i].iova==iova) {
        {
#if TEGRA30_PROFILE
            TimeSample sample(timeSource,timings.removeMap);
#endif
            if(pins[i].domain->installed && (!live || Tegra30SurfaceDMA::unmapInstalled(pins[i],*live)!=Tegra30SMMU::UpdateApplied))return false;
        }
        {
#if TEGRA30_PROFILE
            TimeSample sample(timeSource,timings.removePin);
#endif
            if(!Tegra30SurfaceDMA::unpin(pins[i]))return false;
        }
        if(roles[i])table.remove(iova,&pins[i]);
        space.release(iova,&pins[i]);roles[i]=imageIDs[i]=0;cached[i]=displaySnapshots[i]=false;jobImages&=~(uint64_t(1)<<i);
        for(unsigned remaining=0;remaining<MaxResources;++remaining)if(pins[remaining].descriptor)return true;
        return releaseSurfaceUses();
    }
    return false;
}
bool Imports::releaseAll(const Tegra30MC::Operations *live) {
    TimeSample sample(timeSource,timings.release);
    if(leased)return false;bool good=true;
    for(unsigned i=0;i<MaxResources;++i)if(pins[i].descriptor) {
        if(pins[i].domain){if(!remove(pins[i].iova,live))good=false;}
        else if(!Tegra30SurfaceDMA::unpin(pins[i]))good=false;
        else imageIDs[i]=0;
    }
    if(!good || !releaseSurfaceUses())return false;
    jobImages=0;return true;
}
bool Imports::releaseJob(const Tegra30MC::Operations *live) {
    if(!cacheImages)return releaseAll(live);
    TimeSample sample(timeSource,timings.release);
    if(leased)return false;
    for(unsigned i=0;i<MaxResources;++i)if(pins[i].descriptor && !cached[i]) {
        if(pins[i].domain){if(!remove(pins[i].iova,live))return false;}
        else if(!Tegra30SurfaceDMA::unpin(pins[i]))return false;
        else imageIDs[i]=0;
    }
    if(!releaseSurfaceUses(true))return false;
    jobImages=0;return true;
}
void Imports::retire(){table.retire();leased=false;leasedTarget=MaxResources;outputCompleted=false;leasedOutputs=completedOutputs=0;}
bool Imports::completeOutput() {
    if(!leased || leasedTarget>=MaxResources || !(roles[leasedTarget]&Target) ||
       !pins[leasedTarget].descriptor || (!imageIDs[leasedTarget] && !displaySnapshots[leasedTarget]))return false;
    if(outputCompleted)return true;
    // Publish every writable attachment before exposing completion. Preserve
    // per-output progress so a later cache failure cannot double-publish the
    // color seed on retry. Private depth/stencil buffers have no IOSurface ID.
    for(unsigned i=0;i<MaxResources;++i)if((leasedOutputs&(uint64_t(1)<<i)) && !(completedOutputs&(uint64_t(1)<<i))) {
        if(!(roles[i]&(Target|Depth|Stencil)) || !pins[i].descriptor || !publish(i,true,false))return false;
        if(imageIDs[i] && !TegraDisplay::publishSurfaceGPUWrite(imageIDs[i],pins[i].descriptor))return false;
        completedOutputs|=uint64_t(1)<<i;
    }
    outputCompleted=true;
    OSSynchronizeIO();return true;
}
}
