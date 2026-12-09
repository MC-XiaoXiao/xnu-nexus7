/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30DisplaySnapshot.h"
#include <string.h>
namespace TegraGraphicsImports {
bool Imports::importDisplaySnapshot(Tegra30SMMU::Domain &domain,IOMemoryDescriptor *memory,
    const TegraDisplay::Geometry &geometry,uint32_t &out,const Tegra30MC::Operations *live) {
    if(leased || hasSurfaceUses() || domain.kind!=Tegra30DMA::GR3DNV ||
       !memory || !TegraDisplay::geometry(geometry) || geometry.format!=TegraDisplay::BGRA ||
       geometry.row!=geometry.width*4 || memory->getLength()<geometry.bytes)return false;
    int slot=available(live);if(slot<0 || !Tegra30SurfaceDMA::pin(memory,geometry.bytes,pins[slot]))return false;
    pins[slot].geometry=geometry;imageIDs[slot]=0;displaySnapshots[slot]=true;cached[slot]=false;
    uint32_t address=0;
    if(!reserve(slot,address,live)){Tegra30SurfaceDMA::unpin(pins[slot]);displaySnapshots[slot]=false;return false;}
    if(!map(domain,slot,address,TegraGraphicsResources::Target,live)) {
        if(!pins[slot].descriptor){space.release(address,&pins[slot]);displaySnapshots[slot]=false;}
        return false;
    }
    // Retire this private target on each completed copy. An idle pin must not
    // hide a DC retain from the LCD's immutable snapshot/spare-buffer policy.
    jobImages|=uint64_t(1)<<slot;out=address;return true;
}
bool Imports::importDisplaySource(Tegra30SMMU::Domain &domain,uint32_t id,IOMemoryDescriptor *expected,
    uint32_t &out,const Tegra30MC::Operations *live) {
    if(!id || !expected || leased || hasSurfaceUses() || domain.updateQuarantined)return false;
    if(cacheImages)for(unsigned i=0;i<TegraGraphicsResources::MaxResources;++i)
        if(cached[i] && (roles[i]&TegraGraphicsResources::Texture) && pins[i].domain==&domain &&
           pins[i].descriptor==expected && imageIDs[i]==id) {
            jobImages|=uint64_t(1)<<i;++cacheHits;out=pins[i].iova;return true;
        }
    uint32_t address=0;if(!surface(domain,0,id,address,TegraGraphicsResources::Texture,live))return false;
    for(unsigned i=0;i<TegraGraphicsResources::MaxResources;++i)if(pins[i].descriptor && pins[i].iova==address) {
        if(pins[i].descriptor!=expected){remove(address,live);return false;}
        cached[i]=cacheImages;jobImages|=uint64_t(1)<<i;++cacheMisses;out=address;return true;
    }
    return false;
}
}
namespace TegraDisplaySnapshot {
uint32_t Copy::begin(TegraGraphicsImports::Imports &imports,TegraHost1x::Channel &channel,
    Tegra30SMMU::Domain &domain,const Tegra30MC::Operations &mc,uint32_t source,
    IOMemoryDescriptor *expected,IOBufferMemoryDescriptor *target,const TegraDisplay::Geometry &geometry) {
    using namespace TegraRender;
    if(active || imports.hasLease())return Busy;
    uint32_t counter=0;if(channel.poll(&counter)!=TegraHost1x::Success)return Busy;
    if(!vertices) {
        vertices=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,4096,4096);
        if(!vertices || !vertices->getBytesNoCopy())return NoMemory;
        static const uint32_t data[32]={
            0xbf800000,0xbf800000,0,0x3f800000,0x3f800000,0xbf800000,0,0x3f800000,
            0xbf800000,0x3f800000,0,0x3f800000,0x3f800000,0x3f800000,0,0x3f800000,
            0,0,0,0x3f800000,0x3f800000,0,0,0x3f800000,
            0,0x3f800000,0,0x3f800000,0x3f800000,0x3f800000,0,0x3f800000};
        memset(vertices->getBytesNoCopy(),0,4096);memcpy(vertices->getBytesNoCopy(),data,sizeof(data));
    }
    uint32_t dst=0,src=0,vertex=0;TegraGR3D::CopyQuad quad={};
    if(!imports.importDisplaySource(domain,source,expected,src,&mc) ||
       !imports.importDisplaySnapshot(domain,target,geometry,dst,&mc) ||
       !imports.importVertices(domain,vertices,4096,vertex,&mc) ||
       !imports.describeImage(dst,quad.target) || !imports.describeImage(src,quad.texture) ||
       quad.texture.width!=geometry.width || quad.texture.height!=geometry.height) {
        if(!imports.releaseJob(&mc))active=true;return Error;
    }
    quad.vertices.dma=vertex;quad.vertices.bytes=128;
    // Preserve alpha as well as color. Retained planes may later be reused
    // with another background, and cannot be flattened to opaque here.
    if(channel.submitCopyQuad(quad,&fence)!=TegraHost1x::Success) {
        if(channel.poll(&counter)!=TegraHost1x::Success){active=true;return Error;}
        if(imports.hasLease())imports.retire();
        if(!imports.releaseJob(&mc))active=true;return Error;
    }
    active=true;return Success;
}
uint32_t Copy::poll(TegraGraphicsImports::Imports &imports,TegraHost1x::Channel &channel,
    const Tegra30MC::Operations &mc,uint32_t &completed) {
    using namespace TegraRender;
    if(!active)return NotReady;
    uint32_t observed=0;TegraHost1x::Result result=channel.poll(&observed);
    if(result==TegraHost1x::Pending)return Pending;
    if(result!=TegraHost1x::Success || observed!=fence)return Error;
    if(!imports.completeOutput())return Error;
    imports.retire();
    if(!imports.releaseJob(&mc))return Error;
    active=false;completed=observed;return Success;
}
}
