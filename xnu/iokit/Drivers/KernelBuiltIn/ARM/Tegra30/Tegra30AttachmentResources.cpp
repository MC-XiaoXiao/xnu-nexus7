/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SurfaceResources.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
namespace TegraSurfaceResources {
uint32_t Pool::attachmentAllocated=0;
uint32_t Pool::create(const TegraAttachment::Allocate &request,TegraRender::ImageResource &out) {
    using namespace TegraRender;
    TegraDisplay::Geometry g;
    if(!task || !identity || identity>0x7fffffffU || !TegraAttachment::layout(request,g))return BadArgument;
    if(nextID==0xffffffffU || g.bytes>BudgetBytes-allocated || g.bytes>BudgetBytes-attachmentAllocated)return NoMemory;
    Entry *e=0;for(unsigned i=0;i<Capacity;++i)if(!entries[i].id){e=&entries[i];break;}
    if(!e)return NoMemory;
    IOBufferMemoryDescriptor *memory=IOBufferMemoryDescriptor::withOptions(kIODirectionInOut,g.bytes,4096);
    if(!memory || !memory->getBytesNoCopy()){if(memory)memory->release();return NoMemory;}
    bzero(memory->getBytesNoCopy(),g.bytes);
    bool pinned=Tegra30SurfaceDMA::pin(memory,g.bytes,e->pin);memory->release();
    if(!pinned)return NoMemory;
    e->pin.geometry=g;
    e->id=0x8000000000000000ULL|((uint64_t)identity<<32)|++nextID;
    e->roles=request.format==TegraAttachment::Depth16?ImageDepth:ImageStencil;
    e->leases=0;e->released=e->poisoned=false;allocated+=g.bytes;attachmentAllocated+=g.bytes;
    ImageResource reply={Version,0,e->id,g};out=reply;return Success;
}
uint32_t Pool::clear(const TegraAttachment::Clear &request) {
    using namespace TegraRender;
    if(!TegraAttachment::validate(request))return BadArgument;
    Entry *e=find(request.resource);
    if(!e || e->released || e->poisoned || e->pin.surfaceID || !TegraAttachment::geometry(e->pin.geometry))return BadArgument;
    if(e->leases || e->pin.domain)return Busy;
    const TegraDisplay::Geometry &g=e->pin.geometry;
    if(request.x>g.width || request.y>g.height || request.width>g.width-request.x || request.height>g.height-request.y ||
       (g.format==TegraAttachment::Depth16?(request.mask && request.mask!=65535):
           (request.value>255 || request.mask>255)))return BadArgument;
    if(!request.mask)return Success;
    IOBufferMemoryDescriptor *memory=OSDynamicCast(IOBufferMemoryDescriptor,e->pin.descriptor);
    if(!memory || !memory->getBytesNoCopy())return Error;
    // No task mapping exists. Only the provider's drained GPU may have written
    // this backing; invalidate before a masked CPU read/modify/write.
    if(memory->performOperation(kIOMemoryIncoherentIOFlush,0,g.bytes)!=kIOReturnSuccess) {
        e->poisoned=true;return Error;
    }
    uint8_t *base=(uint8_t *)memory->getBytesNoCopy();
    for(uint32_t y=request.y;y<request.y+request.height;++y) {
        uint8_t *row=base+y*g.row;
        if(g.format==TegraAttachment::Depth16) {
            uint16_t *pixels=(uint16_t *)row;
            for(uint32_t x=request.x;x<request.x+request.width;++x)pixels[x]=(uint16_t)request.value;
        }else for(uint32_t x=request.x;x<request.x+request.width;++x)
            row[x]=(uint8_t)((row[x]&~request.mask)|(request.value&request.mask));
    }
    if(memory->performOperation(kIOMemoryIncoherentIOStore,0,g.bytes)!=kIOReturnSuccess) {
        e->poisoned=true;return Error;
    }
    OSSynchronizeIO();return Success;
}
}
