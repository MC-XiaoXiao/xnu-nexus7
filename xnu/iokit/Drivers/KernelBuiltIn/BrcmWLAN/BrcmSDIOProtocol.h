/* SPDX-License-Identifier: BSD-2-Clause
 * SDPCM/BDC/CDC wire encoding. Protocol constants checked against Broadcom's
 * Android 4.2 driver headers; no Linux implementation is linked into XNU.
 */
#ifndef BRCM_SDIO_PROTOCOL_H
#define BRCM_SDIO_PROTOCOL_H
#include <stdint.h>
namespace BrcmSDIO {
// An 8 KiB WLC reply also carries CDC and SDPCM headers on the wire.
enum { HeaderSize=12, BDCSize=4, CDCSize=16, MaxControl=8192, MaxFrame=16384,
       Control=0, Event=1, Data=2, Glom=3, WindowSize=0x8000,
       WindowLow=0x1000a, WindowMid=0x1000b, WindowHigh=0x1000c,
       ClockCSR=0x1000e, ALPRequest=8, ALPAvailable=0x40,
       HTRequest=0x10, HTAvailable=0x80 };
inline uint16_t le16(const uint8_t *p){return p[0]|(p[1]<<8);}
inline uint32_t le32(const uint8_t *p){return le16(p)|(uint32_t(le16(p+2))<<16);}
inline uint32_t be32(const uint8_t *p){return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(p[2]<<8)|p[3];}
inline void put16(uint8_t *p,uint16_t v){p[0]=v;p[1]=v>>8;}
inline void put32(uint8_t *p,uint32_t v){put16(p,v);put16(p+2,v>>16);}
inline unsigned round4(unsigned n){return (n+3)&~3U;}
struct Header {unsigned length,offset,channel,nextLength;uint8_t sequence,flow,credit;bool descriptor;};
inline bool header(const uint8_t *p,unsigned available,Header &h) {
    if(!p || available<HeaderSize)return false;
    h.length=le16(p);if((h.length^le16(p+2))!=0xffff || h.length<HeaderSize || h.length>MaxFrame)return false;
    h.sequence=p[4];h.channel=p[5]&15;h.descriptor=(p[5]&0x80)!=0;
    h.nextLength=p[6]*16;h.offset=p[7];h.flow=p[8];h.credit=p[9];
    return h.channel<=Glom && (!h.descriptor || h.channel==Glom) && h.offset>=HeaderSize && h.offset<=h.length;
}
inline bool encodeHeader(uint8_t *p,unsigned capacity,unsigned payload,unsigned channel,uint8_t sequence,unsigned offset=HeaderSize) {
    if(!p || channel>Data || offset<HeaderSize || offset>255 || payload>MaxFrame-offset || offset+payload>capacity)return false;
    for(unsigned i=0;i<offset;++i)p[i]=0;
    put16(p,offset+payload);put16(p+2,uint16_t(~(offset+payload)));p[4]=sequence;p[5]=channel;p[7]=offset;return true;
}
inline bool dataPayload(const uint8_t *p,unsigned length,unsigned &offset,unsigned &bytes,unsigned maximum=1514) {
    if(!p || length<BDCSize || (p[0]>>4)!=2 || (p[2]&15))return false;
    offset=BDCSize+unsigned(p[3])*4;
    if(offset>length || length-offset<14 || length-offset>maximum)return false;
    bytes=length-offset;return true;
}
inline bool hasCredit(uint8_t sequence,uint8_t credit) {
    unsigned difference=uint8_t(credit-sequence);return difference && difference<128;
}
struct ControlReply {unsigned command,length,needed;uint16_t id;int32_t status;bool error;};
inline bool controlReply(const uint8_t *p,unsigned size,ControlReply &r) {
    if(!p || size<CDCSize || size>MaxFrame-HeaderSize)return false;
    // CDC len is requested/needed buffer size, not the number of bytes sent.
    // DHD determines used bytes from the SDPCM payload's actual length.
    r.command=le32(p);r.needed=le32(p+4);r.length=size-CDCSize;uint32_t flags=le32(p+8);
    r.id=flags>>16;r.error=(flags&1)!=0;r.status=int32_t(le32(p+12));
    return !(flags&0xf000);
}
// Broadcom vendor Ethernet event. All firmware-controlled lengths are bounded.
struct FirmwareEvent {unsigned type,status,reason;uint16_t flags;const uint8_t *address,*payload;unsigned length;};
inline bool event(const uint8_t *p,unsigned size,FirmwareEvent &e) {
    if(!p || size<72 || p[12]!=0x88 || p[13]!=0x6c || p[14]!=0x80 || p[15]!=1 ||
       p[18]!=0 || p[19]!=0 || p[20]!=0x10 || p[21]!=0x18 || p[22]!=0 || p[23]!=1 || p[70]!=0 || p[71]!=0 ||
       p[24]!=0 || (p[25]!=1 && p[25]!=2))return false;
    const uint8_t *m=p+24;
    e.flags=(m[2]<<8)|m[3];e.type=be32(m+4);e.status=be32(m+8);e.reason=be32(m+12);
    e.length=be32(m+20);e.address=m+24;e.payload=p+72;
    return e.length<=size-72;
}
// Convert text NVRAM to the dongle's double-NUL terminated key/value format.
// No synthetic RF calibration, MAC address, or country code is generated.
inline bool nvram(const uint8_t *text,unsigned size,uint8_t *out,unsigned capacity,unsigned &written) {
    written=0;if(!text || !out || !size || size>16384)return false;
    unsigned i=0;while(i<size) {
        unsigned start=i;while(i<size && text[i]!='\n' && text[i]!='\r' && text[i]!=0)++i;
        unsigned end=i;while(start<end && (text[start]==' ' || text[start]=='\t'))++start;
        for(unsigned j=start;j<end;++j)if(text[j]=='#'){end=j;break;}
        while(end>start && (text[end-1]==' ' || text[end-1]=='\t'))--end;
        if(end>start) {
            bool equals=false;for(unsigned j=start;j<end;++j) {
                if(text[j]=='=')equals=true;
                if(text[j]<32 || text[j]>126)return false;
            }
            if(!equals || end-start+1>capacity-written)return false;
            for(unsigned j=start;j<end;++j)out[written++]=text[j];out[written++]=0;
        }
        if(i<size)++i;
    }
    if(!written || capacity-written<4)return false;
    out[written++]=0;unsigned aligned=round4(written);if(aligned>capacity)return false;
    while(written<aligned)out[written++]=0;return true;
}
}
#endif
