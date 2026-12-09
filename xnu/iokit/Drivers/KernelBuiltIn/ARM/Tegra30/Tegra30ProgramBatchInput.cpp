/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30ProgramBatchInput.h"
#include "Tegra30ProgramBatchWire.h"
#include "Tegra30ProgramCatalogWire.h"
#include "Tegra30ProgramCatalog.h"
#if TEGRA30_PROGRAM_MERGE_PROFILE && TEGRA30_PROFILE
#include "Tegra30ProgramMergeProfile.h"
#endif
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
namespace TegraRender {
namespace {
struct PacketPhase {
    uint64_t (*source)();uint64_t &total,start;
    PacketPhase(uint64_t (*clock)(),uint64_t &ticks):source(clock),total(ticks),start(clock?clock():0){}
    ~PacketPhase(){if(source)total+=source()-start;}
};
}
class ProgramBatchInput::Storage {
public:
    ProgramInput inputs[ProgramBatchDrawLimit];
    const ProgramInput *items[ProgramBatchDrawLimit];
    Storage(){for(unsigned i=0;i<ProgramBatchDrawLimit;++i)items[i]=&inputs[i];}
    static void *operator new(size_t bytes) throw(){return IOMalloc(bytes);}
    static void operator delete(void *p){if(p)IOFree(p,sizeof(Storage));}
};
bool programBatchInputShape(const void *data,size_t bytes,IOMemoryDescriptor *descriptor,bool catalog) {
    const size_t length=descriptor?(size_t)descriptor->getLength():bytes;
    const bool valid=catalog?programCatalogWireShape(length):programBatchWireShape(length);
    return valid && (descriptor?!bytes:data!=0);
}
ProgramBatchInput::~ProgramBatchInput(){delete storage;if(wire)IOFree(wire,wireCapacity);}
const ProgramInput *const *ProgramBatchInput::items() const {return acquired?storage->items:0;}
ProgramInput *ProgramBatchInput::item(uint32_t index) {return acquired && index<count?&storage->inputs[index]:0;}
uint32_t ProgramBatchInput::acquire(const void *data,size_t bytes,IOMemoryDescriptor *descriptor,const ProgramCatalog *catalog) {
    if(acquired)return Busy;
    if(!programBatchInputShape(data,bytes,descriptor,catalog!=0))return BadArgument;
    count=0;
    const size_t inputBytes=descriptor?(size_t)descriptor->getLength():bytes;
    {
        PacketPhase phase(timeSource,timings.allocation);
        if(inputBytes>wireCapacity) {
            size_t capacity=wireCapacity?wireCapacity:4096;
            while(capacity<inputBytes)capacity=capacity>ProgramBatchWireBytes/2?ProgramBatchWireBytes:capacity*2;
            void *replacement=IOMalloc(capacity);if(!replacement)return NoMemory;
            if(wire)IOFree(wire,wireCapacity);
            wire=replacement;wireCapacity=capacity;
        }
    }
    // Serialized CPU-only scratch. Every request replaces its exact byte
    // range before validation; no accepted draw borrows this packet buffer.
    void *snapshot=wire;
    timings.bytes+=inputBytes;
    uint32_t result=Error;
    if(descriptor) {
        IOReturn prepared;
        {PacketPhase phase(timeSource,timings.prepare);prepared=descriptor->prepare(kIODirectionOut);}
        if(prepared!=kIOReturnSuccess)return Error;
        size_t copied;
        {PacketPhase phase(timeSource,timings.copy);copied=descriptor->readBytes(0,snapshot,inputBytes);}
        bool completed;
        {PacketPhase phase(timeSource,timings.complete);completed=descriptor->complete(kIODirectionOut)==kIOReturnSuccess;}
        if(copied!=inputBytes || !completed)return Error;
    }else {PacketPhase phase(timeSource,timings.copy);memcpy(snapshot,data,inputBytes);}
    PacketPhase decode(timeSource,timings.decode);
    ProgramBatchLayout layout;
#if TEGRA30_PROGRAM_CATALOG
    uint64_t codes[ProgramBatchDrawLimit]={0};
#endif
    if(catalog) {
#if TEGRA30_PROGRAM_CATALOG
        if(!decodeCatalogBatch(snapshot,inputBytes,layout,codes))return BadArgument;
        for(unsigned i=0;i<layout.count;++i)if(!catalog->find(codes[i]))return BadArgument;
#else
        return BadArgument;
#endif
    }else if(!decodeProgramBatch(snapshot,inputBytes,layout))return BadArgument;
    if(!storage)storage=new Storage;
    if(!storage)return NoMemory;
    for(uint32_t i=0;i<layout.count;++i) {
        storage->inputs[i].recycle();
        const void *record=static_cast<const uint8_t *>(snapshot)+layout.offsets[i];
#if TEGRA30_PROGRAM_CATALOG
        if(catalog)result=storage->inputs[i].acquireRegistered(record,layout.bytes[i],*catalog->find(codes[i]));
        else
#endif
        result=storage->inputs[i].acquire(record,layout.bytes[i],0,storage->items,ProgramBatchDrawLimit);
        if(result!=Success)break;
        storage->items[i]=&storage->inputs[i];
    }
    if(result!=Success)return result;
#if TEGRA30_PROGRAM_MERGE_PROFILE && TEGRA30_PROFILE && TEGRA30_PROGRAM_CATALOG
    if(catalog) {
        const ProgramFrame *frames[ProgramBatchDrawLimit];uint32_t masks[ProgramBatchDrawLimit];
        for(unsigned i=0;i<layout.count;++i){frames[i]=storage->inputs[i].get();masks[i]=storage->inputs[i].validatedLayout.attributeMask;}
        TegraMergeProfile::record(TegraMergeProfile::inspect(frames,codes,masks,layout.count));
    }
#endif
    count=layout.count;acquired=true;return Success;
}
}
