/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_CATALOG_WIRE_H
#define TEGRA30_PROGRAM_CATALOG_WIRE_H
#include "Tegra30ProgramBatchWire.h"
namespace TegraRender {
enum { ProgramCatalogMagic=0x4e374243U,ProgramCatalogHeaderBytes=ProgramBatchHeaderBytes+ProgramBatchDrawLimit*8,
       ProgramCatalogWireBytes=ProgramCatalogHeaderBytes+ProgramBatchDrawLimit*ProgramWireBytes };
inline bool programCatalogWireShape(size_t bytes) {
    return bytes>=ProgramCatalogHeaderBytes+20 && bytes<=ProgramCatalogWireBytes && !(bytes&3U);
}
inline bool decodeCatalogBatch(const void *input,size_t bytes,ProgramBatchLayout &output,uint64_t codes[ProgramBatchDrawLimit]) {
    if(!input || !codes || !programCatalogWireShape(bytes) || reinterpret_cast<uintptr_t>(input)>~uintptr_t(0)-bytes)return false;
    uint32_t header[4+ProgramBatchDrawLimit*3];memcpy(header,input,sizeof(header));
    if(header[0]!=ProgramCatalogMagic || header[1]!=ProgramBatchVersion || !header[2] ||
       header[2]>ProgramBatchDrawLimit || header[3]!=bytes)return false;
    ProgramBatchLayout layout;memset(&layout,0,sizeof(layout));layout.count=header[2];
    uint32_t at=ProgramCatalogHeaderBytes;uint64_t ids[ProgramBatchDrawLimit]={0};
    for(unsigned i=0;i<ProgramBatchDrawLimit;++i) {
        const uint32_t length=header[4+i];
        const uint64_t id=uint64_t(header[4+ProgramBatchDrawLimit+2*i])|
            (uint64_t(header[5+ProgramBatchDrawLimit+2*i])<<32);
        if(i>=layout.count){if(length || id)return false;continue;}
        if(!id || !programWireShape(length) || length>bytes-at)return false;
        ids[i]=id;layout.offsets[i]=at;layout.bytes[i]=length;at+=length;
    }
    if(at!=bytes)return false;memcpy(codes,ids,sizeof(ids));output=layout;return true;
}
}
#endif
