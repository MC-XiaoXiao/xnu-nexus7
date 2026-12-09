/* SPDX-License-Identifier: BSD-2-Clause
 * ELAN KTF3K wire protocol, independently implemented from the Grouper
 * android-tegra3-grouper-3.1-jb-mr1 driver observations. No firmware flashing.
 */
#ifndef NEXUS7_TOUCH_PROTOCOL_H
#define NEXUS7_TOUCH_PROTOCOL_H
#include <stdint.h>
namespace NexusTouch {
enum { Fingers=10, RawX=2111, RawY=1279, PowerPin=59, ReadyPin=60, ResetPin=62,
       SharedSupplyPin=177 }; // PW1: vdd_panel also supplies vdd_touch/vddio_ts.
struct Contact { uint16_t x,y; uint8_t size,pressure; };
struct Frame { uint16_t active; Contact contacts[Fingers]; };
inline bool decode(const uint8_t *bytes,unsigned length,Frame &frame) {
    if (!bytes || (length!=40 && length!=55) || bytes[0]!=0x62) return false;
    unsigned mask=bytes[1] | ((bytes[2]&0x30U)<<4),count=0;
    for (unsigned i=0;i<Fingers;++i) count+=(mask>>i)&1;
    if (count!=(bytes[2]&15)) return false;
    unsigned sum=0; for (unsigned i=0;i<34;++i) sum+=bytes[i];
    // ELAN legacy firmware does not supply a checksum for <3 fingers.
    if (count>=3 && (sum&255)!=bytes[34]) return false;
    Frame next={}; next.active=mask;
    for (unsigned i=0;i<Fingers;++i) if (mask&(1U<<i)) {
        unsigned p=3+i*3,rawX=((bytes[p]&0xf0U)<<4)|bytes[p+1];
        unsigned rawY=((bytes[p]&15U)<<8)|bytes[p+2];
        // Grouper's report_data/report_data2 clamp decoded12-bit edge
        // overshoot before reporting board axes. Real single-contact reports
        // can contain rawX=2113, two above the declared maximum; retain that
        // contact at the edge instead of dropping the entire packet.
        next.contacts[i].x=rawY>RawY?RawY:rawY;
        next.contacts[i].y=rawX>RawX?0:RawX-rawX;
        next.contacts[i].size=length==55 ? bytes[35+i] : (bytes[35+i/2]>>(i&1?0:4))&15;
        next.contacts[i].pressure=length==55 ? bytes[45+i] : next.contacts[i].size<<4;
    }
    frame=next; return true;
}
inline bool bufferHeader(const uint8_t header[4],unsigned &length,unsigned &count) {
    if (!header || (header[0]!=0x63 && header[0]!=0x66) || header[1]<1 || header[1]>3) return false;
    length=header[0]==0x63?40:55; count=header[1]; return true;
}
inline uint32_t changeMask(const Frame &before,const Frame &after,unsigned slot) {
    bool was=(before.active&(1U<<slot))!=0,now=(after.active&(1U<<slot))!=0;
    uint32_t mask=was!=now?3:0;
    if (now && (!was || before.contacts[slot].x!=after.contacts[slot].x || before.contacts[slot].y!=after.contacts[slot].y)) mask|=4;
    if (now && !was) mask|=32;
    if (now && was && (before.contacts[slot].pressure!=after.contacts[slot].pressure || before.contacts[slot].size!=after.contacts[slot].size)) mask|=64;
    return mask;
}
enum BufferResult { BufferGood,BufferInvalid,BufferLost,BufferWait };
enum FaultStage { HeaderTransfer=1,HeaderFormat,PacketTransfer,PacketFormat,EventAllocation };
struct BufferFault {
    uint32_t stage,header,length,count,index;
    uint8_t bytes[55];
};
inline void faultDetails(BufferFault *fault,unsigned stage,const uint8_t *header,
                         unsigned length,unsigned count,unsigned index,const uint8_t *bytes) {
    if(!fault)return;
    fault->stage=stage;fault->header=0;fault->length=length;fault->count=count;fault->index=index;
    for(unsigned i=0;i<4;++i)if(header)fault->header|=(uint32_t)header[i]<<(8*i);
    for(unsigned i=0;i<55;++i)fault->bytes[i]=bytes && i<length?bytes[i]:0;
}
template<class Transport,class Sink> BufferResult consume(Transport &transport,Sink &sink,unsigned &rejected,BufferFault *fault=0) {
    if(fault){BufferFault empty={};*fault=empty;}
    uint8_t header[4];
    if (!transport.receiveTouch(header,4)) {faultDetails(fault,HeaderTransfer,0,0,0,0,0);return BufferLost;}
    if (header[0]==0x52) return BufferGood;
    // ELAN's exact four-byte queue-wait notification is not a contact or a
    // framing failure. Keep the current contacts until the next real report.
    if (header[0]==0x64 && header[1]==0x64 && header[2]==0x64 && header[3]==0x64) return BufferWait;
    unsigned length=0,count=0;
    if (!bufferHeader(header,length,count)) {faultDetails(fault,HeaderFormat,header,0,0,0,0);return BufferLost;}
    bool valid=true;
    for (unsigned i=0;i<count;++i) {
        uint8_t bytes[55]={};Frame frame;
        if (!transport.receiveTouch(bytes,length)) {faultDetails(fault,PacketTransfer,header,length,count,i,bytes);return BufferLost;}
        if (!decode(bytes,length,frame)) {++rejected;valid=false;if(!fault||!fault->stage)faultDetails(fault,PacketFormat,header,length,count,i,bytes);}
        else if (!sink.report(frame)) {valid=false;if(!fault||!fault->stage)faultDetails(fault,EventAllocation,header,length,count,i,bytes);}
        // Even invalid contact data consumes a complete packet. Drain the batch
        // so the next transaction starts at an ELAN header, not a finger record.
    }
    return valid?BufferGood:BufferInvalid;
}
}
#endif
