/* SPDX-License-Identifier: BSD-2-Clause
 * iOS 6 ARM32 socket ABI, recovered from the original 10B329 wifid client.
 * This is a source implementation of that boundary, not the closed binary's
 * C++ object layout. Unsupported selectors return errors.
 */
#ifndef APPLE_80211_ABI_H
#define APPLE_80211_ABI_H
#include <stdint.h>
namespace Apple80211 {
enum {Get=0xc02069c9U,Set=0x802069c8U,MaxPayload=8192};
enum Selector {SSID=1,Auth=2,Channel=4,Rate=8,BSSID=9,Scan=10,ScanResult=11,
              Capabilities=12,State=13,RSSI=16,Noise=17,Power=19,Associate=20,
              AssociationResult=21,Disassociate=22,SupportedChannels=27,Country=51,
              RSSIBounds=106};
struct Request {char name[16];uint32_t type,value,length,data;};
struct PowerData {uint32_t version,count,state[4];};
struct SignalData {uint32_t version,count;int32_t unit,values[10];};
// Original 10B329 event 4 decoder consumes five ARM32 words after ifname.
struct LinkChangedData {uint32_t down;int32_t rssi;uint32_t involuntary,reason,subreason;};
inline bool validRequest(const Request &r) {
    bool end=false;for(unsigned i=0;i<16;++i)if(!r.name[i])end=true;
    return end && r.name[0] && r.type && r.length<=MaxPayload && (!r.length || r.data);
}
}
#endif
