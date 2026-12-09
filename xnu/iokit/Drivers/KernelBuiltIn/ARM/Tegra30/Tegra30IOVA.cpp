/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30IOVA.h"
#include <string.h>
namespace TegraIOVA {
Space::Space(){memset(ranges,0,sizeof(ranges));}
bool Space::reserve(uint32_t bytes,const void *owner,uint32_t &iova) {
    if(!owner || !bytes || (bytes&4095) || bytes>AddressBytes-PageBytes)return false;
    // Keep live ranges ordered and packed. First fit then needs one walk,
    // rather than restarting a complete overlap scan for every occupied gap.
    // Ownership and the public allocation order remain unchanged.
    unsigned used=0;
    while(used<Slots && ranges[used].owner) {
        if(ranges[used].owner==owner)return false;
        ++used;
    }
    if(used==Slots)return false;
    uint32_t start=PageBytes;
    unsigned position=0;
    while(position<used) {
        if(bytes<=ranges[position].start-start)break;
        start=ranges[position].start+ranges[position].bytes;
        ++position;
    }
    if(start>AddressBytes-bytes)return false;
    for(unsigned i=used;i>position;--i)ranges[i]=ranges[i-1];
    Range r={start,bytes,owner};ranges[position]=r;iova=start;return true;
}
bool Space::release(uint32_t iova,const void *owner) {
    if(!owner)return false;
    for(unsigned i=0;i<Slots;++i)if(ranges[i].owner==owner && ranges[i].start==iova) {
        unsigned last=i;
        while(last+1<Slots && ranges[last+1].owner) {
            ranges[last]=ranges[last+1];++last;
        }
        memset(&ranges[last],0,sizeof(Range));return true;
    }
    return false;
}
}
