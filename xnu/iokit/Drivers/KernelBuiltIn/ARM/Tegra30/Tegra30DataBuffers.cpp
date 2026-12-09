/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30DataBuffers.h"
#include "Tegra30GraphicsRequest.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <string.h>
namespace TegraDataBuffers {
Pool::Pool():nextID(0),allocated(0){memset(buffers,0,sizeof(buffers));}
Pool::~Pool(){
    // A destroying session cannot prove an in-flight GPU has stopped. Preserve
    // backing if the caller failed to drain/retire; eventual recovery needs a
    // persistent quarantine owner before this pool is allowed on GPU paths.
    for(unsigned i=0;i<MaxBuffers;++i)if(!buffers[i].leases)dispose(buffers[i]);
}
void Pool::dispose(Buffer &b) {
    if(b.dataMap)b.dataMap->release();if(b.sysMap)b.sysMap->release();if(b.sharedMap)b.sharedMap->release();
    if(b.data)b.data->release();if(b.sysmem)b.sysmem->release();if(b.shared)b.shared->release();
    memset(&b,0,sizeof(b));
}
IOReturn Pool::create(task_t owner,const TegraGraphics::RequestDataBuffer &request,TegraGraphics::DataBufferRecord &reply) {
    TegraGraphicsRequest::Validated v;
    if(!owner || !TegraGraphicsRequest::validate(request,v))return kIOReturnBadArgument;
    if(v.mappedBytes>BudgetBytes-allocated || nextID==0xffffffffU)return kIOReturnNoResources;
    unsigned slot=MaxBuffers;
    for(unsigned i=0;i<MaxBuffers;++i)if(!buffers[i].id){slot=i;break;}
    if(slot==MaxBuffers)return kIOReturnNoResources;
    Buffer b={};b.bytes=v.mappedBytes;
    const IOOptionBits flags=kIODirectionInOut|kIOMemoryKernelUserShared;
    b.data=IOBufferMemoryDescriptor::withOptions(flags,b.bytes,4096);
    b.sysmem=IOBufferMemoryDescriptor::withOptions(flags,4096,4096);
    b.shared=IOBufferMemoryDescriptor::withOptions(flags,4096,4096);
    if(!b.data || !b.sysmem || !b.shared || !b.data->getBytesNoCopy() ||
       !b.sysmem->getBytesNoCopy() || !b.shared->getBytesNoCopy()){dispose(b);return kIOReturnNoMemory;}
    memset(b.data->getBytesNoCopy(),0,b.bytes);memset(b.sysmem->getBytesNoCopy(),0,4096);
    memset(b.shared->getBytesNoCopy(),0,4096);
    b.id=nextID+1;
    ((TegraGraphics::ResourceSysMem *)b.sysmem->getBytesNoCopy())->identifier=b.id;
    // Native ResourceCreateDataBuffer increments the initially zero shared
    // refcount. Kernel release never uses its mutable value as ownership proof.
    const IOOptionBits mapping=kIOMapAnywhere|kIOMapCopybackCache;
    b.dataMap=b.data->createMappingInTask(owner,0,mapping);
    b.sysMap=b.sysmem->createMappingInTask(owner,0,mapping|kIOMapReadOnly);
    b.sharedMap=b.shared->createMappingInTask(owner,0,mapping);
    if(!b.dataMap || !b.sysMap || !b.sharedMap){dispose(b);return kIOReturnNoMemory;}
    TegraGraphics::DataBufferRecord record={b.dataMap->getAddress(),b.bytes,
        b.sysMap->getAddress(),b.sharedMap->getAddress(),0};
    unsigned char wire[16+sizeof(record)]={0};memcpy(wire+16,&record,sizeof(record));
    if(!TegraGraphicsRequest::validateReply(wire,1,0,0x40000000U)){dispose(b);return kIOReturnNoMemory;}
    // Publish metadata before reporting the task mappings to Apple GLD.
    OSSynchronizeIO();buffers[slot]=b;nextID=b.id;allocated+=b.bytes;reply=record;return kIOReturnSuccess;
}
IOReturn Pool::release(uint64_t id) {
    if(!id || id>0xffffffffULL)return kIOReturnBadArgument;
    for(unsigned i=0;i<MaxBuffers;++i)if(buffers[i].id==id) {
        if(buffers[i].releaseRequested)return kIOReturnNotFound;
        buffers[i].releaseRequested=true;
        if(!buffers[i].leases){allocated-=buffers[i].bytes;dispose(buffers[i]);}
        return kIOReturnSuccess;
    }
    return kIOReturnNotFound;
}
IOReturn Pool::lease(uint64_t id,IOBufferMemoryDescriptor **data,uint32_t *bytes) {
    if(!id || id>0xffffffffULL || !data || !bytes)return kIOReturnBadArgument;
    for(unsigned i=0;i<MaxBuffers;++i)if(buffers[i].id==id) {
        Buffer &b=buffers[i];
        if(b.releaseRequested)return kIOReturnNotFound;
        if(b.leases==0xffffffffU)return kIOReturnNoResources;
        ++b.leases;*data=b.data;*bytes=b.bytes;return kIOReturnSuccess;
    }
    return kIOReturnNotFound;
}
IOReturn Pool::retire(uint64_t id) {
    if(!id || id>0xffffffffULL)return kIOReturnBadArgument;
    for(unsigned i=0;i<MaxBuffers;++i)if(buffers[i].id==id) {
        Buffer &b=buffers[i];if(!b.leases)return kIOReturnBadArgument;
        --b.leases;
        if(!b.leases && b.releaseRequested){allocated-=b.bytes;dispose(b);}
        return kIOReturnSuccess;
    }
    return kIOReturnNotFound;
}

}
