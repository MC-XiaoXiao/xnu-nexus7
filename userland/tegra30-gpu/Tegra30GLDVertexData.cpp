/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GLDVertexData.h"
#include <string.h>
namespace TegraGLDVertexData {
namespace {
uint32_t word(const uint8_t *p){return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);}
bool range(const void *p,size_t n){return p && n && n<=~uintptr_t(0)-(uintptr_t)p;}
bool overlap(const void *a,size_t an,const void *b,size_t bn){return (uintptr_t)a<(uintptr_t)b+bn && (uintptr_t)b<(uintptr_t)a+an;}
bool arraySource(uint32_t key) {
    if(key==0x7cU)return true; // current F32 vec4, not a client array.
    const unsigned components=key&7U,type=(key>>3)&31U;
    if(!components || components>4)return false;
    // Actual GLE key builder at3253f2b8 stores component count in bits0..2,
    // type in bits3..7 and the original effective byte stride above bit7.
    // Client BYTE/UBYTE/SHORT/USHORT, FLOAT and FIXED are packed by GLE;
    // normalized integer variants use type8..11. We consume the resulting
    // F32 vec4s, never the client storage or this source stride.
    return type<=3 || type==6 || (type>=8 && type<=11) || type==14;
}
bool arrayInput(uint32_t header) {
    const unsigned input=(header>>8)&7U;
    // Native key builder3253f1ea selects1 for U8 indices,2 for arrays,
    // 3 for U16 indices and5 for U32 indices. Packed output is unchanged.
    return input==1 || input==2 || input==3 || input==5;
}
bool checked(const Layout &l) {
    if(!l.attributeMask || (l.attributeMask&~0xffffU) || !l.stride || l.stride>256 || (l.stride&15))return false;
    unsigned count=0;
    for(unsigned slot=0;slot<16;++slot)if(l.attributeMask&(1U<<slot)) {
        if((l.offset[slot]&15) || l.offset[slot]>l.stride || 16>l.stride-l.offset[slot])return false;
        for(unsigned previous=0;previous<slot;++previous)if((l.attributeMask&(1U<<previous)) && l.offset[previous]==l.offset[slot])return false;
        ++count;
    }else if(l.offset[slot])return false;
    return l.stride==count*16;
}
}
bool compactFormat(uint32_t mask,uint32_t output[17]) {
    if(!output || !mask || (mask&~0xffffU))return false;
    uint32_t pending[17]={};unsigned count=0;
    for(unsigned slot=16;slot--;)if(mask&(1U<<slot)) {
        pending[1+count]=((24+slot)<<14)|0x1800U|(count*4);
        ++count;
    }
    // Native header: count low8, dense vec4 flag13, stride in F32 words16..23.
    pending[0]=(count<<18)|0x2000U|count;
    memcpy(output,pending,sizeof(pending));return true;
}
Status decodeLayout(const void *descriptor,size_t bytes,Layout &output) {
    if(!range(descriptor,bytes) || !range(&output,sizeof(output)) || overlap(descriptor,bytes,&output,sizeof(output)))return InvalidStorage;
    if(bytes<16)return InvalidDescriptor;
    const uint8_t *p=(const uint8_t *)descriptor;uint32_t header=word(p),count=header&255U;
    bool immediate=(header&0xff00ffffU)==(0x2400U|count) && word(p+4)==4;
    // Native GLE adds bit3 for keys expanded from the compact driver format;
    // both paths add bit4 for ES2 array input and use the same packed layout.
    // Input selector bits8..10 describe GLE's source/index fetch. They do
    // not change the full F32 vec4 output consumed at the driver boundary.
    bool array=(header&0xff00f8ffU)==(0x2800U|count) && arrayInput(header) &&
        (word(p+4)==16 || word(p+4)==24);
    if(!count || count>16 || bytes!=8+8*count || (!immediate && !array))return InvalidDescriptor;
    Layout pending;memset(&pending,0,sizeof(pending));pending.stride=((header>>16)&255U)*4;
    for(unsigned i=0;i<count;++i) {
        uint32_t a=word(p+8+8*i),b=word(p+12+8*i),semantic=(a>>14)&63U;
        // Both verified native paths output full F32 vec4s. For immediate
        // packing, b describes an intermediate F32 vector. The array path
        // encodes the original client stride/type; bit24 in a is the
        // original F32 pointer/stride alignment optimization. We consume only
        // the already packed values, never client pointers or those source bytes.
        uint32_t allowed=0xffU|0x3800U|0xfc000U|(array?0x1000000U:0);
        if((a&~allowed) || ((a>>11)&7U)!=3 || semantic<24 || semantic>=40)return InvalidDescriptor;
        if(immediate) {
            if((b&~7U)!=0x78 || !(b&7U) || (b&7U)>4)return InvalidDescriptor;
        // Array keys can mix client sources with current F32 vec4 values
        // (7c), including a retained alignment bit from the former source.
        }else if(!arraySource(b))return InvalidDescriptor;
        unsigned slot=semantic-24;
        if(pending.attributeMask&(1U<<slot))return InvalidDescriptor;
        pending.attributeMask|=1U<<slot;pending.offset[slot]=(a&255U)*4;
    }
    if(!checked(pending))return InvalidDescriptor;
    output=pending;return Decoded;
}
Status LayoutCache::decode(const void *descriptor,size_t bytes,Layout &output) {
    if(!range(descriptor,bytes) || !range(&output,sizeof(output)) ||
       overlap(descriptor,bytes,&output,sizeof(output)) ||
       overlap(descriptor,bytes,this,sizeof(*this)) || overlap(&output,sizeof(output),this,sizeof(*this)))
        return InvalidStorage;
    if(bytes<16 || bytes>sizeof(entries[0].descriptor))return InvalidDescriptor;
    for(unsigned i=0;i<4;++i)if(entries[i].bytes==bytes && !memcmp(descriptor,entries[i].descriptor,bytes)) {
        output=entries[i].layout;return Decoded;
    }
    Layout pending;Status status=decodeLayout(descriptor,bytes,pending);if(status!=Decoded)return status;
    Entry &entry=entries[next++&3U];memcpy(entry.descriptor,descriptor,bytes);entry.bytes=bytes;entry.layout=pending;
    output=pending;return Decoded;
}
bool samePackedDescriptor(const void *current,const void *snapshot,size_t bytes,LayoutCache *cache) {
    Layout now,before;
    if((cache?cache->decode(current,bytes,now):decodeLayout(current,bytes,now))!=Decoded)return false;
    if(!range(snapshot,bytes))return false;
    if(!memcmp(current,snapshot,bytes))return true;
    if((cache?cache->decode(snapshot,bytes,before):decodeLayout(snapshot,bytes,before))!=Decoded)return false;
    const uint8_t *a=(const uint8_t *)current,*b=(const uint8_t *)snapshot;
    if(!memcmp(a,b,bytes))return true;
    uint32_t changed=word(a)^word(b);
    if((changed&~0x700U) || (word(b)&0xff00f800U)!=0x2800U || word(a+4)!=word(b+4))return false;
    unsigned count=word(b)&255U;
    for(unsigned entry=0;entry<count;++entry) {
        unsigned offset=8+8*entry;
        uint32_t oldBinding=word(b+offset),newBinding=word(a+offset);
        uint32_t oldSource=word(b+offset+4),newSource=word(a+offset+4);
        if(oldSource==newSource) {
            // The array setter may change the source alignment hint when it
            // rebuilds the key after Begin. The semantic and output offset
            // are supplied by the same compact format in both keys.
            if((oldBinding^newBinding)&~0x1000000U)return false;
            continue;
        }
        // Original GLE substitutes current F32 vec4 values for disabled
        // client attributes after Begin. It retains every packed layout word.
        if(newSource!=0x7c || !arraySource(oldSource) || oldSource==0x7c)return false;
        // That substitution may clear the former client-pointer alignment
        // optimization. It cannot change the packed offset or semantic.
        if(newBinding!=oldBinding && newBinding!=(oldBinding&~0x1000000U))return false;
    }
    return true;
}
bool trianglePairToStrip(const Layout &layout,const void *packed,size_t bytes,void *output,size_t outputBytes) {
    if(!checked(layout) || bytes!=6*layout.stride || outputBytes!=4*layout.stride ||
       !range(packed,bytes) || !range(output,outputBytes) ||
       overlap(packed,bytes,output,outputBytes) || overlap(&layout,sizeof(layout),output,outputBytes))return false;
    const uint8_t *p=(const uint8_t *)packed;const unsigned stride=layout.stride;
    // Degenerate/repeated vertices stay in the original triangle-list path.
    for(unsigned a=0;a<3;++a)for(unsigned b=a+1;b<3;++b)
        if(!memcmp(p+a*stride,p+b*stride,stride))return false;
    for(unsigned a=0;a<3;++a)for(unsigned b=0;b<3;++b) {
        const unsigned order[4]={a,(a+1)%3,(a+2)%3,3+(b+2)%3};
        if(memcmp(p+order[2]*stride,p+(3+b)*stride,stride) ||
           memcmp(p+order[1]*stride,p+(3+(b+1)%3)*stride,stride))continue;
        for(unsigned v=0;v<3;++v)
            if(!memcmp(p+v*stride,p+order[3]*stride,stride))return false;
        for(unsigned v=0;v<4;++v)memcpy((uint8_t *)output+v*stride,p+order[v]*stride,stride);
        return true;
    }
    return false;
}
Status unpackPrimitive(const Layout &layout,const void *packed,size_t bytes,uint32_t mask,uint32_t count,uint32_t output[16][4][4]) {
    const size_t outputBytes=16*4*4*4;
    if(!range(packed,bytes) || !range(output,outputBytes) || !range(&layout,sizeof(layout)) ||
       ((uintptr_t)output&3) || overlap(packed,bytes,output,outputBytes) || overlap(&layout,sizeof(layout),output,outputBytes))return InvalidStorage;
    if(!checked(layout) || (mask&~layout.attributeMask))return InvalidDescriptor;
    if((count!=3 && count!=4) || bytes!=layout.stride*count)return InvalidVertices;
    uint32_t pending[16][4][4];memset(pending,0,sizeof(pending));
    for(unsigned slot=0;slot<16;++slot)if(mask&(1U<<slot))for(unsigned v=0;v<count;++v)for(unsigned c=0;c<4;++c) {
        uint32_t value=word((const uint8_t *)packed+v*layout.stride+layout.offset[slot]+c*4);
        if((value&0x7f800000U)==0x7f800000U)return InvalidVertices;
        pending[slot][v][c]=value;
    }
    memcpy(output,pending,sizeof(pending));return Decoded;
}
Status unpackQuad(const Layout &layout,const void *packed,size_t bytes,uint32_t mask,uint32_t output[16][4][4]) {
    return unpackPrimitive(layout,packed,bytes,mask,4,output);
}
Status unpackList(const Layout &layout,const void *packed,size_t bytes,uint32_t mask,uint32_t count,void *output) {
    const size_t outputBytes=1024;
    if(!range(packed,bytes) || !range(output,outputBytes) || !range(&layout,sizeof(layout)) ||
       ((uintptr_t)output&3) || overlap(packed,bytes,output,outputBytes) || overlap(&layout,sizeof(layout),output,outputBytes))return InvalidStorage;
    if(!checked(layout) || (mask&~layout.attributeMask))return InvalidDescriptor;
    unsigned slots=0;for(unsigned slot=0;slot<16;++slot)slots+=(mask>>slot)&1U;
    if(count<6 || count>60 || count%3 || count*slots>64 || bytes!=layout.stride*count)return InvalidVertices;
    uint32_t pending[256];memset(pending,0,sizeof(pending));unsigned at=0;
    for(unsigned slot=0;slot<16;++slot)if(mask&(1U<<slot))for(unsigned v=0;v<count;++v)for(unsigned c=0;c<4;++c) {
        uint32_t value=word((const uint8_t *)packed+v*layout.stride+layout.offset[slot]+c*4);
        if((value&0x7f800000U)==0x7f800000U)return InvalidVertices;
        pending[at++]=value;
    }
    memcpy(output,pending,sizeof(pending));return Decoded;
}

}
