/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef SDHCI_PROTOCOL_H
#define SDHCI_PROTOCOL_H
#include "SDIOProtocol.h"
namespace SDIO {
enum Result {Success,Invalid,Timeout,IOError,CardError};
// R supplies ordered, width-correct MMIO and delayMicroseconds. Shared by the
// production host and offline register model; no platform or board switches.
template<class R> class SDHCI {
    R &r;
    Result wait32(unsigned address,uint32_t mask,uint32_t expected,unsigned us) {
        for(unsigned elapsed=0;elapsed<us;elapsed+=10) {
            if((r.read32(address)&mask)==expected)return Success;r.delayMicroseconds(10);
        }return Timeout;
    }
    Result status(uint32_t bit) {
        for(unsigned i=0;i<10000;++i) {
            uint32_t s=r.read32(0x30);
            lastInterrupt=s;
            if(s&0xffff8000U)return (s&0x00110000U)?Timeout:IOError;
            if(s&bit){r.write32(0x30,bit);return Success;}
            r.delayMicroseconds(10);
        }return Timeout;
    }
public:
    uint32_t lastInterrupt,lastResponse;
    explicit SDHCI(R &registers):r(registers),lastInterrupt(0),lastResponse(0){}
    bool recover() {
        r.write8(0x2f,6);
        for(unsigned i=0;i<1000;++i){if(!(r.read8(0x2f)&6)){r.write32(0x30,0xffffffff);return true;}r.delayMicroseconds(10);}
        return false;
    }
    Result command(unsigned index,uint32_t argument,unsigned flags,uint32_t &response) {
        lastInterrupt=lastResponse=0;
        if(index>63)return Invalid;
        Result v=wait32(0x24,(flags&0x20)?3:1,0,100000);
        if(v!=Success){recover();return v;}
        r.write32(0x30,0xffffffff);r.write32(8,argument);r.write16(0x0e,(index<<8)|flags);
        v=status(1);if(v==Success){response=r.read32(0x10);lastResponse=response;}else recover();return v;
    }
    Result direct(bool write,unsigned function,unsigned address,uint8_t &value) {
        uint32_t argument,response;if(!directArgument(write,function,address,value,false,argument))return Invalid;
        Result v=command(52,argument,0x1a,response);if(v!=Success)return v;
        if(response&R5Errors)return CardError;value=response&255;return Success;
    }
    Result bytes(bool write,unsigned function,unsigned address,bool increment,uint8_t *buffer,unsigned length) {
        if(!buffer || !validRange(address,length,increment))return Invalid;
        while(length) {
            unsigned chunk=length>512?512:length;
            r.write16(4,chunk);r.write16(6,1);r.write16(0x0c,write?0:0x10);
            uint32_t argument,response;
            if(!extendedArgument(write,function,address,increment,false,chunk,argument))return Invalid;
            Result v=command(53,argument,0x3a,response);
            if(v!=Success)return v;
            if(response&R5Errors){recover();return CardError;}
            v=status(write?0x10:0x20);if(v!=Success){recover();return v;}
            for(unsigned i=0;i<chunk;i+=4) {
                unsigned n=chunk-i>4?4:chunk-i;uint32_t word=0;
                if(write) {for(unsigned j=0;j<n;++j)word|=uint32_t(buffer[i+j])<<(8*j);r.write32(0x20,word);}
                else {word=r.read32(0x20);for(unsigned j=0;j<n;++j)buffer[i+j]=word>>(8*j);}
            }
            v=status(2);if(v!=Success){recover();return v;}
            if(increment)address+=chunk;buffer+=chunk;length-=chunk;
        }return Success;
    }
};
}
#endif
