/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BRCM_WLAN_SCAN_H
#define BRCM_WLAN_SCAN_H
#include "BrcmSDIOProtocol.h"
namespace BrcmWLAN {
struct ScanRecord {uint8_t result[136],ies[1024];unsigned ieLength;};
// wl_bss_info_t v109 has natural ARM32 alignment (128-byte fixed prefix).
// Apple scan-result layout and nested IE buffer are recovered from wifid.
inline bool scanRecord(const uint8_t *data,unsigned available,ScanRecord &r,unsigned &used) {
    using namespace BrcmSDIO;
    if(!data || available<128 || le32(data)!=109)return false;
    used=le32(data+4);
    unsigned nSSID=data[18],nRates=le32(data+52),ieOffset=le16(data+116),ieLength=le32(data+120);
    if(used<128 || used>available || nSSID>32 || nRates>15 || ieOffset<128 ||
       ieOffset>used || ieLength>used-ieOffset || ieLength>sizeof(r.ies))return false;
    unsigned position=0;while(position<ieLength) {
        if(ieLength-position<2 || unsigned(data[ieOffset+position+1])+2>ieLength-position)return false;
        position+=data[ieOffset+position+1]+2;
    }
    for(unsigned i=0;i<sizeof(r.result);++i)r.result[i]=0;
    put32(r.result,1);put32(r.result+8,data[88]?data[88]:(le16(data+72)&255));
    put32(r.result+12,0x8|0x2); // Apple channel flags: 2 GHz, 20 MHz
    put16(r.result+16,uint16_t(int16_t(int8_t(data[80]))));put16(r.result+18,le16(data+78));
    put16(r.result+20,le16(data+14));put16(r.result+22,le16(data+16));
    for(unsigned i=0;i<6;++i)r.result[24+i]=data[8+i];r.result[30]=nRates;
    for(unsigned i=0;i<nRates;++i)put32(r.result+32+i*4,data[56+i]);
    r.result[92]=nSSID;for(unsigned i=0;i<nSSID;++i)r.result[93+i]=data[19+i];
    r.ieLength=ieLength;put16(r.result+134,ieLength);
    for(unsigned i=0;i<ieLength;++i)r.ies[i]=data[ieOffset+i];return true;
}
// Reject unsupported security rather than silently falling back to open auth.
inline bool wpa2PSK(const uint8_t *ie,unsigned length) {
    using namespace BrcmSDIO;
    if(!ie || length<22 || ie[0]!=48 || ie[1]+2U!=length || le16(ie+2)!=1 ||
       ie[4] || ie[5]!=0x0f || ie[6]!=0xac || ie[7]!=4)return false;
    unsigned pairs=le16(ie+8),p=10;bool aes=false;
    if(!pairs || pairs>(length-p)/4)return false;
    for(unsigned i=0;i<pairs;++i,p+=4)if(!ie[p] && ie[p+1]==0x0f && ie[p+2]==0xac && ie[p+3]==4)aes=true;
    if(!aes || length-p<2)return false;
    unsigned auths=le16(ie+p);p+=2;bool psk=false;
    if(!auths || auths>(length-p)/4)return false;
    for(unsigned i=0;i<auths;++i,p+=4)if(!ie[p] && ie[p+1]==0x0f && ie[p+2]==0xac && ie[p+3]==2)psk=true;
    return psk;
}
}
#endif
