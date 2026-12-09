/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsRequest.h"
#include <string.h>
namespace TegraGraphicsRequest {
static bool taskRange(uint64_t address,uint64_t bytes,uint32_t limit) {
    return address && bytes && address<=0xffffffffULL && bytes<=0xffffffffULL &&
           address<limit && bytes<=limit-(uint32_t)address;
}
bool validateReply(const void *raw,uint32_t count,uint32_t privateBytes,uint32_t taskLimit) {
    uint32_t bytes=0;
    if(!raw || !taskLimit || !replySize(count,privateBytes,bytes))return false;
    const unsigned char *cursor=(const unsigned char *)raw+16;
    for(uint32_t i=0;i<count;++i) {
        TegraGraphics::DataBufferRecord r;
        memcpy(&r,cursor+i*sizeof(r),sizeof(r));
        if(r.dataAddress>>32 || r.dataBytes>>32 || r.resourceSysMemAddress>>32 ||
           r.clientSharedAddress>>32 ||
           (r.resourceSysMemAddress&3) || (r.clientSharedAddress&3) ||
           !taskRange(r.dataAddress,r.dataBytes,taskLimit) ||
           !taskRange(r.resourceSysMemAddress,sizeof(TegraGraphics::ResourceSysMem),taskLimit) ||
           !taskRange(r.clientSharedAddress,0x1c,taskLimit))return false;
    }
    return true;
}
bool validate(const TegraGraphics::RequestDataBuffer &r,Validated &out) {
    // Class semantics are private GLD state, not IOSurface or DMA roles.
    // 16 MiB is this backend's allocation cap, not an Apple ABI requirement.
    if(r.bufferClass>=TegraGraphics::MaxDataBufferClasses || !r.bytes ||
       r.bytes>16*1024*1024U)return false;
    uint32_t rounded=(r.bytes+4095U)&~4095U;
    Validated v={r.bufferClass,r.bytes,rounded};out=v;return true;
}
bool validateSubmit(const TegraGraphics::SubmitRequest &r,uint32_t maxBytes) {
    if(r.classCount>TegraGraphics::MaxDataBufferClasses || !maxBytes)return false;
    for(unsigned i=0;i<TegraGraphics::MaxDataBufferClasses;++i) {
        if(r.usedBytes[i]>maxBytes)return false;
    }
    return true;
}
bool replySize(uint32_t count,uint32_t privateBytes,uint32_t &bytes) {
    return TegraGraphics::submitReplySize(count,privateBytes,bytes) &&
           bytes>=TegraGraphics::SubmitReplyHeaderBytes;
}
}
