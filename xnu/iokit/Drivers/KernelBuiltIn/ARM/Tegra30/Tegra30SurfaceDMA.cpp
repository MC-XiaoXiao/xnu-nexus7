/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceDMA.h"
#include "Tegra30Surface.h"
#include "Tegra30SMMUDomain.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
namespace Tegra30SurfaceDMA {
bool pin(IOMemoryDescriptor *descriptor,uint32_t bytes,Pinned &out) {
    if(out.descriptor || !descriptor || !bytes || (bytes&4095) ||
       bytes>MaxPages*PageBytes)return false;
    if(descriptor->getLength()<bytes || descriptor->prepare(kIODirectionInOut)!=kIOReturnSuccess)return false;
    uint32_t count=bytes/PageBytes;
    uint64_t *pages=(uint64_t *)IOMalloc(count*sizeof(uint64_t));
    if(!pages){descriptor->complete(kIODirectionInOut);return false;}
    for(uint32_t i=0;i<count;) {
        IOByteCount segment=0;
        // Request the physical backing, bypassing any platform IOMapper.
        // A prepared descriptor's segment already proves the contiguous run.
        // Querying every page separately repeats the descriptor's segment
        // walk; full-screen contiguous LCD snapshots need only one query.
        addr64_t address=descriptor->getPhysicalSegment(i*PageBytes,&segment,kIOMemoryMapperNone);
        const uint32_t remaining=count-i;
        const uint32_t run=segment/PageBytes>=remaining?remaining:(uint32_t)(segment/PageBytes);
        if(!address || (address&4095) || segment<PageBytes ||
           address>0x100000000ULL-(uint64_t)run*PageBytes) {
            IOFree(pages,count*sizeof(uint64_t));descriptor->complete(kIODirectionInOut);return false;
        }
        for(uint32_t page=0;page<run;++page)pages[i+page]=address+(uint64_t)page*PageBytes;
        i+=run;
    }
    descriptor->retain();
    out.descriptor=descriptor;out.pages=pages;out.count=count;out.bytes=bytes;out.prepared=true;return true;
}
bool borrow(const Pinned &source,Pinned &out) {
    if(out.descriptor || !source.descriptor || !source.prepared || source.domain || source.origin ||
       !source.pages || !source.count || source.count>MaxPages ||
       source.bytes!=source.count*PageBytes || source.borrowers==0xffffffffU)return false;
    source.descriptor->retain();++source.borrowers;
    out.descriptor=source.descriptor;out.pages=source.pages;out.count=source.count;
    out.bytes=source.bytes;out.prepared=true;out.origin=&source;return true;
}
static bool pinSurfaceForTask(uintptr_t owner,uint32_t id,Pinned &out) {
    TegraDisplay::SurfaceState &state=TegraDisplay::surfaceState;
    if(!id || !state.lock || out.descriptor)return false;
    IOLockLock(state.lock);
    TegraDisplay::Surface *s=state.ready?state.find(id):0;
    bool ok=s && (!owner || state.access.allows(owner,id)) &&
        s->references!=0xffffffffU && pin(s->pixels,s->g.bytes,out);
    if(ok) { ++s->references;out.surfaceID=id;out.geometry=s->g; }
    IOLockUnlock(state.lock);return ok;
}
bool pinSurface(uint32_t id,Pinned &out){return pinSurfaceForTask(0,id,out);}
bool pinOwnedSurface(uintptr_t owner,uint32_t id,Pinned &out) {
    return owner && pinSurfaceForTask(owner,id,out);
}
bool mapPinned(Tegra30SMMU::Domain &domain,Pinned &resource,
               uint32_t iova,uint32_t permissions) {
    if(!resource.prepared || resource.domain || !resource.descriptor || !resource.pages || !resource.count ||
       resource.count>MaxPages ||
       resource.bytes!=resource.count*PageBytes || (iova&4095) ||
       iova>Tegra30SMMU::AddressBytes-resource.count*PageBytes)return false;
    if(!Tegra30SMMU::map(domain,iova,resource.pages,resource.count,permissions))return false;
    resource.domain=&domain;resource.iova=iova;resource.permissions=permissions;
    return true;
}
Tegra30SMMU::UpdateResult mapInstalled(Tegra30SMMU::Domain &domain,const Tegra30MC::Operations &ops,
                                    Pinned &resource,uint32_t iova,uint32_t permissions) {
    if(!resource.prepared || resource.domain || !resource.descriptor || !resource.pages || !resource.count ||
       resource.count>MaxPages || resource.bytes!=resource.count*PageBytes || (iova&4095) ||
       iova>Tegra30SMMU::AddressBytes-resource.count*PageBytes)return Tegra30SMMU::UpdateRejected;
    Tegra30SMMU::UpdateResult result=Tegra30MC::update(domain,ops,iova,resource.pages,resource.count,permissions,false);
    if(result!=Tegra30SMMU::UpdateRejected) {
        resource.domain=&domain;resource.iova=iova;resource.permissions=permissions;
    }
    return result;
}
Tegra30SMMU::UpdateResult unmapInstalled(Pinned &resource,const Tegra30MC::Operations &ops) {
    if(!resource.domain || !resource.prepared || !resource.descriptor || !resource.pages || !resource.count)
        return Tegra30SMMU::UpdateRejected;
    Tegra30SMMU::UpdateResult result=Tegra30MC::update(*resource.domain,ops,resource.iova,
        resource.pages,resource.count,resource.permissions,true);
    if(result==Tegra30SMMU::UpdateApplied){resource.domain=0;resource.iova=0;resource.permissions=0;}
    return result;
}
bool unpin(Pinned &p) {
    if(!p.descriptor)return true;
    if(p.borrowers)return false;
    if(p.domain && !Tegra30SMMU::unmap(*p.domain,p.iova,p.pages,p.count,p.permissions))return false;
    if(p.origin) {
        if(!p.origin->borrowers)return false;
        --p.origin->borrowers;p.origin=0;
    }else {
        if(p.prepared)p.descriptor->complete(kIODirectionInOut);
        if(p.pages)IOFree(p.pages,p.count*sizeof(uint64_t));
    }
    p.descriptor->release();
    if(p.surfaceID) {
        TegraDisplay::SurfaceState &state=TegraDisplay::surfaceState;
        IOLockLock(state.lock);state.drop(p.surfaceID);IOLockUnlock(state.lock);
    }
    p.surfaceID=0;
    p.domain=0;p.iova=0;p.permissions=0;
    p.descriptor=0;p.pages=0;p.count=0;p.bytes=0;p.prepared=false;
    return true;
}
}
