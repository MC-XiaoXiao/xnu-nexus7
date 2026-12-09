/* Validate physical continuity across descriptor/UPL segment boundaries. */
#ifndef LCD_SCANOUT_MEMORY_H
#define LCD_SCANOUT_MEMORY_H
#include <stdint.h>
namespace LCD {
// A descriptor becomes reusable only after a confirmed replacement latch or
// controller reset. Failed activation retains both possible DMA sources.
template<class Memory,class Direction=unsigned> class ScanoutLease {
    Memory *active,*pending;
    bool fault;
    static bool drop(Memory *&memory,Direction direction) {
        if(!memory)return true;
        if(memory->complete(direction))return false;
        memory->release();memory=0;return true;
    }
public:
    ScanoutLease():active(0),pending(0),fault(false) {}
    Memory *current() const {return active;}
    bool contains(Memory *memory) const {return memory && (active==memory || pending==memory);}
    bool failed() const {return fault;}
    bool begin(Memory *memory,Direction direction) {
        if(!memory || fault || pending)return false;
        if(memory==active)return true;
        memory->retain();
        if(memory->prepare(direction)) {memory->release();return false;}
        pending=memory;return true;
    }
    bool cancel(Direction direction) {
        if(fault)return false;
        if(!drop(pending,direction)) {fault=true;return false;}
        return true;
    }
    void activationFailed() {fault=true;}
    bool commit(Direction direction) {
        if(fault)return false;
        if(!pending)return !fault;
        Memory *old=active;active=pending;pending=old;
        return cancel(direction);
    }
    bool release(bool stopped,Direction direction) {
        if(!stopped) {fault=true;return false;}
        const bool first=drop(pending,direction),second=drop(active,direction);
        fault=!(first && second);return !fault;
    }
};
template<class Segments> bool contiguousScanout(Segments &memory,uint32_t bytes,
    uint32_t ramBase,uint32_t ramBytes,uint32_t &base) {
    if(!bytes || !ramBytes)return false;
    uint32_t offset=0;
    uint64_t first=0;
    while(offset<bytes) {
        uint32_t length=0;
        uint64_t address=memory.segment(offset,length);
        if(!address || !length || length>bytes-offset)return false;
        if(!offset) {
            first=address;
            uint64_t end=first+bytes;
            if((first&4095) || first<ramBase || end<first ||
               end>(uint64_t)ramBase+ramBytes || end>0x100000000ULL)return false;
        } else if(address!=first+offset)return false;
        offset+=length;
    }
    base=(uint32_t)first;
    return true;
}
}
#endif
