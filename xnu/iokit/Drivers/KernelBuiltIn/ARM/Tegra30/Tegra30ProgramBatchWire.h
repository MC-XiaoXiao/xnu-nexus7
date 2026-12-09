/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_BATCH_WIRE_H
#define TEGRA30_PROGRAM_BATCH_WIRE_H
#include "Tegra30ProgramWire.h"
namespace TegraRender {
enum { ProgramBatchMagic=0x4e374250U,ProgramBatchVersion=1,
       ProgramBatchHeaderBytes=(4+ProgramBatchDrawLimit)*4,
       ProgramBatchWireBytes=ProgramBatchHeaderBytes+ProgramBatchDrawLimit*sizeof(ProgramFrame) };
struct ProgramBatchLayout {uint32_t count,offsets[ProgramBatchDrawLimit],bytes[ProgramBatchDrawLimit];};
inline bool programBatchWireShape(size_t bytes) {
    return bytes>=ProgramBatchHeaderBytes+20 && bytes<=ProgramBatchWireBytes && !(bytes&3U);
}
inline bool programBatchRecordShape(size_t bytes) {
    return programWireShape(bytes) || bytes==sizeof(ProgramFrame) || bytes==LegacyProgramFrameBytes ||
        bytes==RasterProgramFrameBytes || bytes==DepthRangeProgramFrameBytes || bytes==DepthStencilProgramFrameBytes;
}
inline bool decodeProgramBatch(const void *input,size_t bytes,ProgramBatchLayout &output) {
    if(!input || !programBatchWireShape(bytes) || reinterpret_cast<uintptr_t>(input)>~uintptr_t(0)-bytes)return false;
    uint32_t header[4+ProgramBatchDrawLimit];memcpy(header,input,sizeof(header));
    if(header[0]!=ProgramBatchMagic || header[1]!=ProgramBatchVersion || !header[2] ||
       header[2]>ProgramBatchDrawLimit || header[3]!=bytes)return false;
    ProgramBatchLayout layout;memset(&layout,0,sizeof(layout));layout.count=header[2];
    uint32_t at=ProgramBatchHeaderBytes;
    for(unsigned i=0;i<ProgramBatchDrawLimit;++i) {
        if(i>=layout.count) {if(header[4+i])return false;continue;}
        const uint32_t length=header[4+i];
        if(!programBatchRecordShape(length) || length>bytes-at)return false;
        layout.offsets[i]=at;layout.bytes[i]=length;at+=length;
    }
    if(at!=bytes)return false;output=layout;return true;
}
inline size_t packProgramBatch(const ProgramFrame *const *frames,uint32_t count,uint32_t *output,size_t capacityBytes) {
    if(!frames || !output || !count || count>ProgramBatchDrawLimit || capacityBytes<ProgramBatchHeaderBytes ||
       capacityBytes>ProgramBatchWireBytes || (reinterpret_cast<uintptr_t>(output)&3U) ||
       reinterpret_cast<uintptr_t>(output)>~uintptr_t(0)-capacityBytes)return 0;
    const uintptr_t begin=reinterpret_cast<uintptr_t>(output),end=begin+capacityBytes;
    const uintptr_t list=reinterpret_cast<uintptr_t>(frames);const size_t listBytes=count*sizeof(*frames);
    if((list&(__alignof__(const ProgramFrame *)-1)) || list>~uintptr_t(0)-listBytes ||
       (list<end && begin<list+listBytes))return 0;
    for(unsigned i=0;i<count;++i) {
        const uintptr_t source=reinterpret_cast<uintptr_t>(frames[i]);
        if(!source || (source&(__alignof__(ProgramFrame)-1)) || source>~uintptr_t(0)-sizeof(ProgramFrame) ||
           (source<end && begin<source+sizeof(ProgramFrame)))return 0;
    }
    uint32_t header[4+ProgramBatchDrawLimit]={ProgramBatchMagic,ProgramBatchVersion,count,0};
    uint32_t packed[ProgramWireBytes/4];size_t used=ProgramBatchHeaderBytes;
    for(unsigned i=0;i<count;++i) {
        const size_t compressed=packProgram(*frames[i],packed);
        const size_t bytes=compressed?compressed:sizeof(ProgramFrame);
        if(bytes>capacityBytes-used)return 0;
        memcpy(reinterpret_cast<uint8_t *>(output)+used,compressed?static_cast<const void *>(packed):frames[i],bytes);
        header[4+i]=(uint32_t)bytes;used+=bytes;
    }
    header[3]=(uint32_t)used;memcpy(output,header,sizeof(header));return used;
}
}
#endif
