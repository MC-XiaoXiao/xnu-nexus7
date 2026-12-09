/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceResources.h"
#include "Tegra30TextureLayout.h"
#include "Tegra30Surface.h"
namespace TegraSurfaceResources {
Pool::Pool(uintptr_t owner,uint32_t shareID):task(owner),identity(shareID),nextID(0),allocated(0),references(1){}
Pool::~Pool(){for(unsigned i=0;i<Capacity;++i)if(entries[i].id)dispose(entries[i]);}
bool Pool::retain(){if(!references || references==0xffffffffU)return false;++references;return true;}
void Pool::dropReference(){if(references && !--references)delete this;}
Pool::Entry *Pool::find(uint64_t id) {
    if(!TegraRender::imageResourceID(id))return 0;
    for(unsigned i=0;i<Capacity;++i)if(entries[i].id==id)return &entries[i];
    return 0;
}
bool Pool::hasBackingAlias(const Entry &entry) const {
    if(!entry.pin.descriptor)return false;
    for(unsigned i=0;i<Capacity;++i)if(&entries[i]!=&entry && entries[i].id &&
        entries[i].pin.descriptor==entry.pin.descriptor && entries[i].pin.surfaceID==entry.pin.surfaceID)return true;
    return false;
}
void Pool::dispose(Entry &e) {
    // Pool pins never enter an SMMU domain. Queue mappings retain separate
    // descriptors and a pool reference until their actual retirement.
    uint32_t bytes=e.pin.bytes;
    const bool lastBacking=!hasBackingAlias(e);
    const bool attachment=!e.pin.surfaceID && TegraAttachment::geometry(e.pin.geometry);
    if(!Tegra30SurfaceDMA::unpin(e.pin))return;
    if(lastBacking)allocated-=bytes;
    if(lastBacking && attachment)attachmentAllocated-=bytes;
    e.id=0;e.roles=e.leases=0;e.released=e.poisoned=false;
}
uint32_t Pool::create(const TegraRender::ImportSurface &r,TegraRender::ImageResource &out) {
    using namespace TegraRender;
    if(!task || !identity || identity>0x7fffffffU || !validate(r))return BadArgument;
    if(nextID==0xffffffffU)return NoMemory;
    Entry *e=0;
    for(unsigned i=0;i<Capacity;++i)if(!entries[i].id){e=&entries[i];break;}
    if(!e)return NoMemory;
    if(!Tegra30SurfaceDMA::pinOwnedSurface(task,r.surface,e->pin))return BadArgument;
    const TegraDisplay::Geometry &g=e->pin.geometry;
    if(e->pin.surfaceID!=r.surface || !TegraDisplay::geometry(g) ||
       e->pin.bytes!=g.bytes || (g.row&15) ||
       ((r.roles&ImageTexture) && g.row!=TegraTexture::colorRow(g.width,g.elementBytes))) {
        Tegra30SurfaceDMA::unpin(e->pin);return BadArgument;
    }
    const uint32_t charge=hasBackingAlias(*e)?0:e->pin.bytes;
    if(charge>BudgetBytes-allocated){Tegra30SurfaceDMA::unpin(e->pin);return NoMemory;}
    e->id=0x8000000000000000ULL|((uint64_t)identity<<32)|++nextID;
    e->roles=r.roles;e->leases=0;e->released=e->poisoned=false;allocated+=charge;
    ImageResource reply={Version,r.surface,e->id,g};out=reply;return Success;
}
uint32_t Pool::release(uint64_t id) {
    Entry *e=find(id);if(!e || e->released)return TegraRender::BadArgument;
    e->released=true;if(!e->leases)dispose(*e);return TegraRender::Success;
}
uint32_t Pool::lease(uint64_t id,uint32_t roles,const Tegra30SurfaceDMA::Pinned *&out) {
    Entry *e=find(id);
    if(!e || e->released || e->poisoned || !roles || (roles&~e->roles) || e->leases==0xffffffffU)return TegraRender::BadArgument;
    if(e->pin.surfaceID) {
        IOReturn access=TegraDisplay::surfaceGPUAccess(e->pin.surfaceID,(roles&TegraRender::ImageTarget)!=0);
        if(access!=kIOReturnSuccess)return (uint32_t)access;
    }else if(!TegraAttachment::geometry(e->pin.geometry))return TegraRender::BadArgument;
    ++e->leases;out=&e->pin;return TegraRender::Success;
}
uint32_t Pool::retire(uint64_t id) {
    Entry *e=find(id);if(!e || !e->leases)return TegraRender::BadArgument;
    if(!--e->leases && e->released)dispose(*e);return TegraRender::Success;
}
}
