/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BRCM_SDIO_CHIP_H
#define BRCM_SDIO_CHIP_H
#include "BrcmSDIOProtocol.h"
namespace BrcmSDIO {
struct Core {uint32_t base,wrapper;unsigned revision;Core():base(0),wrapper(0),revision(0){}};
// Bus read32/write32/memory return false on transport errors, never fabricated
// register values. EROM and bank enumeration have explicit upper bounds.
template<class Bus> class Chip {
    Bus &bus;
    bool legalCore(uint32_t address){return address>=0x18000000 && address<0x19000000 && !(address&4095);}
    bool descriptor(unsigned &index,uint32_t &value) {
        if(index>=1024 || !bus.read32(eromAddress+4*index,value))return false;
        ++index;lastDescriptor=value;if(traceCount<64)trace[traceCount++]=value;return true;
    }
public:
    Core cpuCore,ram,sdio,radio;unsigned revision,ramSize;
    uint32_t chipID,eromAddress,lastDescriptor,trace[64];unsigned traceCount;
    explicit Chip(Bus &b):bus(b),revision(0),ramSize(0),chipID(0),eromAddress(0),lastDescriptor(0),traceCount(0){}
    bool discover() {
        chipID=eromAddress=lastDescriptor=0;traceCount=0;
        if(!bus.read32(0x18000000,chipID) || (chipID&0xffff)!=0x4330 || (chipID>>28)!=1 ||
           !bus.read32(0x180000fc,eromAddress) || !legalCore(eromAddress))return false;
        revision=(chipID>>16)&15;Core current;unsigned component=0;bool info=false,ended=false;
        for(unsigned i=0;i<1024;) {
            uint32_t d;if(!descriptor(i,d))return false;
            if((d&15)==15){ended=true;break;}
            if(!(d&1))continue;
            unsigned type=(d&15)&~8U;
            if(type==1) {
                if(!info){component=(d>>8)&0xfff;current=Core();info=true;}
                else {current.revision=d>>24;info=false;}
            }else if(type==5 && !info) {
                // Address and size extension words are data, not new DMP
                // descriptors. SOCRAM also describes its large RAM aperture;
                // only the small register/wrapper regions belong in Core.
                uint32_t high=0,size=0;
                if((d&8) && !descriptor(i,high))return false;
                unsigned sizeType=(d>>4)&3;
                if(sizeType==3) {
                    if(!descriptor(i,size))return false;
                    if((size&8) && !descriptor(i,size))return false;
                }
                if(high || sizeType>=2)continue;
                uint32_t address=d&0xfffff000;if(!legalCore(address))continue;
                unsigned kind=(d>>6)&3;
                if(kind==0 && !current.base)current.base=address;
                if(kind>=2 && !current.wrapper)current.wrapper=address;
                if(current.base && current.wrapper) {
                    Core *target=component==0x82a?&cpuCore:component==0x80e?&ram:component==0x829?&sdio:component==0x812?&radio:0;
                    if(target && !target->base)*target=current;
                }
            }
        }
        return ended && !info && cpuCore.base && ram.base && sdio.base && radio.base;
    }
    bool disable(const Core &core,unsigned flags=0) {
        uint32_t v;
        if(!core.wrapper || !bus.write32(core.wrapper+0x408,3|flags) || !bus.read32(core.wrapper+0x408,v) ||
           !bus.write32(core.wrapper+0x800,1))return false;
        bus.delayUS(10);
        for(unsigned i=0;i<50;++i){if(!bus.read32(core.wrapper+0x800,v))return false;if(v&1)return true;bus.delayUS(10);}
        return false;
    }
    bool reset(const Core &core,unsigned flags=0) {
        if(!disable(core,flags))return false;
        uint32_t v;for(unsigned i=0;i<50;++i) {
            if(!bus.write32(core.wrapper+0x800,0) || !bus.read32(core.wrapper+0x800,v))return false;
            if(!(v&1))return bus.write32(core.wrapper+0x408,1|flags) && bus.read32(core.wrapper+0x408,v);
            bus.delayUS(50);
        }return false;
    }
    bool passive() {
        if(!disable(cpuCore) || !reset(radio,12) || !reset(ram))return false;
        uint32_t info;if(!bus.read32(ram.base,info))return false;
        unsigned banks=(info>>4)&15;ramSize=0;
        if(!banks || banks>16)return false;
        if(ram.revision<=7 || ram.revision==12) {
            unsigned bankShift=(info&15)+14,last=(info>>20)&15;
            if(bankShift>20 || last>7)return false;
            ramSize=(banks-(last?1:0))*(1U<<bankShift);
            if(last)ramSize+=1U<<(last+13);
        }else for(unsigned i=0;i<banks;++i) {
            uint32_t bank;if(!bus.write32(ram.base+0x10,i) || !bus.read32(ram.base+0x40,bank))return false;
            ramSize+=((bank&0x7f)+1)*8192;
        }
        return ramSize>=128*1024 && ramSize<=1024*1024;
    }
    bool upload(const uint8_t *firmware,unsigned firmwareSize,const uint8_t *variables,unsigned variableSize) {
        if(!firmware || !variables || !firmwareSize || !variableSize || (variableSize&3) ||
           variableSize>16384 || !ramSize || variableSize+4>=ramSize || firmwareSize>ramSize-variableSize-4)return false;
        uint32_t variableAddress=ramSize-variableSize-4;
        uint8_t zero[4]={0,0,0,0};
        if(!bus.memory(true,ramSize-4,zero,4) ||
           !bus.memory(true,0,const_cast<uint8_t *>(firmware),firmwareSize) ||
           !bus.memory(true,variableAddress,const_cast<uint8_t *>(variables),variableSize))return false;
        uint8_t token[4];unsigned words=variableSize/4;put32(token,words|((~words&0xffff)<<16));
        return bus.memory(true,ramSize-4,token,4) && bus.write32(sdio.base+0x20,0xffffffff) && reset(cpuCore);
    }
};
}
#endif
