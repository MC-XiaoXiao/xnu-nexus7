/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GPUCommandMemory.h"
#include "Tegra30GPUBufferCacheProof.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
extern "C" {
struct pmap;
extern struct pmap *kernel_pmap;
unsigned int pmap_cache_attributes(uint32_t);
vm_offset_t pmap_pte(struct pmap *,vm_offset_t);
vm_offset_t ml_static_ptovirt(vm_offset_t);
}
namespace TegraGPUCommandMemory {
namespace {
bool verify(IOBufferMemoryDescriptor &memory,IOMemoryMap &mapping,uint32_t bytes) {
    using namespace TegraGPUBufferCacheProof;
    const vm_offset_t original=(vm_offset_t)memory.getBytesNoCopy(),mapped=(vm_offset_t)mapping.getAddress();
    for(uint32_t offset=0;offset<bytes;offset+=4096) {
        IOByteCount span=0;const addr64_t pa=memory.getPhysicalSegment(offset,&span,kIOMemoryMapperNone);
        if(!pa || (pa&4095U) || pa>0xfffff000ULL || span<4096)return false;
        const unsigned mode=pmap_cache_attributes((uint32_t)(pa>>12));
        const volatile uint32_t *cpu=(volatile uint32_t *)pmap_pte(kernel_pmap,original+offset),
            *view=(volatile uint32_t *)pmap_pte(kernel_pmap,mapped+offset),
            *linear=(volatile uint32_t *)pmap_pte(kernel_pmap,ml_static_ptovirt((vm_offset_t)pa));
        if(!cpu || !view || !linear || !aliases((uint32_t)pa,mode,WriteCombined,*cpu,*linear) ||
           !aliases((uint32_t)pa,mode,WriteCombined,*view,*linear)) {
            IOLog("[gpu-command-memory] proof failed offset=%u mode=%u cpu=%x view=%x linear=%x\n",
                offset,mode,cpu?*cpu:0,view?*view:0,linear?*linear:0);
            return false;
        }
    }
    return true;
}
}
bool initialize(IOBufferMemoryDescriptor *memory,IOMemoryMap *mapping,uint32_t bytes) {
    if(!memory || !mapping || !bytes || bytes>65536 || (bytes&4095U) ||
       memory->getLength()!=bytes || mapping->getLength()!=bytes ||
       !memory->getBytesNoCopy() || !mapping->getAddress() || !verify(*memory,*mapping,bytes))return false;
    // Retire any old dirty cache lines created during allocation before any
    // new command bytes use NC mappings. Failures never authorize a launch.
    if(memory->performOperation(kIOMemoryIncoherentIOFlush,0,bytes)!=kIOReturnSuccess)return false;
    OSSynchronizeIO();
    if(!verify(*memory,*mapping,bytes))return false;
    IOLog("[gpu-command-memory] private NC CPU/view/linear aliases verified pages=%u initial-cache-flush=PASS\n",bytes/4096);
    return true;
}
}
