/* SPDX-License-Identifier: BSD-2-Clause
 * BCM4330 ioctl-v1 join layouts from Grouper's original driver headers.
 * Encode fields and the original ARM32 zero tail padding explicitly.
 */
#ifndef BRCM_WLAN_JOIN_H
#define BRCM_WLAN_JOIN_H
#include "BrcmSDIOProtocol.h"
namespace BrcmWLAN {
inline bool joinParameters(const uint8_t *ssid,unsigned length,const uint8_t *bssid,
                           unsigned channel,bool extended,uint8_t *out,unsigned capacity,unsigned &written) {
    using namespace BrcmSDIO;written=0;
    unsigned bytes=extended?70+(channel?2:0):channel?52:36;
    if(!ssid || !bssid || !out || !length || length>32 || channel>14 || capacity<bytes)return false;
    for(unsigned i=0;i<bytes;++i)out[i]=0;
    put32(out,length);for(unsigned i=0;i<length;++i)out[4+i]=ssid[i];
    if(extended) {
        // Same active join scan policy as the original Grouper driver:
        // default scan type, two probes, 3x discovery dwell, default home time.
        out[36]=0xff;put32(out+40,2);put32(out+44,120);put32(out+48,390);put32(out+52,0xffffffff);
    }
    if(extended || channel) {
        unsigned assoc=extended?56:36;
        for(unsigned i=0;i<6;++i)out[assoc+i]=bssid[i];
        put32(out+assoc+8,channel?1:0);
        if(channel)put16(out+assoc+12,(uint16_t)(0x2b00|channel));
    }
    written=bytes;return true;
}
}
#endif
