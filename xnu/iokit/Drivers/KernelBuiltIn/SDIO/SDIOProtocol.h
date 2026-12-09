/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef SDIO_PROTOCOL_H
#define SDIO_PROTOCOL_H
#include <stdint.h>

namespace SDIO {
enum { AddressLimit=0x20000, MaxByteCount=512, R5Errors=0xcb00 };
inline bool directArgument(bool write,unsigned function,unsigned address,
                           uint8_t value,bool raw,uint32_t &argument) {
    if(function>7 || address>=AddressLimit || (!write && raw))return false;
    argument=(write?0x80000000U:0)|(function<<28)|(raw?0x08000000U:0)|(address<<9)|value;
    return true;
}
inline bool extendedArgument(bool write,unsigned function,unsigned address,
                             bool increment,bool blocks,unsigned count,uint32_t &argument) {
    if(function>7 || address>=AddressLimit || !count || count>512 || (blocks && count==512))return false;
    argument=(write?0x80000000U:0)|(function<<28)|(blocks?0x08000000U:0)|
        (increment?0x04000000U:0)|(address<<9)|(count&511);
    return true;
}
inline bool validRange(unsigned address,unsigned length,bool increment) {
    return address<AddressLimit && length && (!increment || length<=AddressLimit-address);
}
// A bounded CIS parser. Links do not grant authority to access arbitrary RAM.
struct Identity {uint16_t vendor,device;};
template<class Card> bool readIdentity(Card &card,unsigned pointer,Identity &identity) {
    if(pointer>=AddressLimit)return false;
    unsigned consumed=0;
    while(consumed<512 && pointer<AddressLimit) {
        uint8_t tuple,length;
        if(!card.readByte(0,pointer++,tuple))return false;
        ++consumed;
        if(tuple==0xff)return false;
        if(!tuple)continue;
        if(pointer>=AddressLimit || !card.readByte(0,pointer++,length))return false;
        ++consumed;
        if(length>512-consumed || length>AddressLimit-pointer)return false;
        if(tuple==0x20) {
            if(length<4)return false;
            uint8_t b[4];for(unsigned i=0;i<4;++i)if(!card.readByte(0,pointer+i,b[i]))return false;
            identity.vendor=b[0]|(b[1]<<8);identity.device=b[2]|(b[3]<<8);return true;
        }
        pointer+=length;consumed+=length;
    }
    return false;
}
}
#endif
