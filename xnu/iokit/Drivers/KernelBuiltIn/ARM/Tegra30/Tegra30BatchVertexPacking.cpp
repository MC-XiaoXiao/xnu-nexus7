/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30BatchVertexPacking.h"
#include "Tegra30RenderProgram.h"
namespace TegraBatchVertices {
bool compact(const Draw *draws,uint32_t count,Layout &output) {
    using namespace TegraRender;
    if(!draws || !count || count>TegraGR3D::MaxProgramBatchDraws)return false;
    Layout layout={};uint32_t next=0;
    for(uint32_t draw=0;draw<count;++draw) {
        const uint32_t flags=draws[draw].flags,mask=draws[draw].attributeMask;
        uint32_t mode=0,vertices=0;
        if((mask&~0xffffU) || !decodeProgramPrimitive(flags,mode,vertices) ||
           ((flags&ProgramPackedList) && vertices>programListCapacity(mask)))return false;
        uint32_t prefix=64;
        for(unsigned slot=0;slot<16;++slot)if(mask&(1U<<slot)) {
            const uint32_t start=4*programAttributeWordOffset(flags,mask,slot),bytes=vertices*16;
            if(start>TegraGR3D::ProgramVertexBytes || bytes>TegraGR3D::ProgramVertexBytes-start)return false;
            if(start+bytes>prefix)prefix=start+bytes;
        }
        layout.offsets[draw]=next;
        layout.bytes=next+TegraGR3D::ProgramVertexBytes;
        if(layout.bytes>TegraGR3D::MaxProgramBatchDraws*TegraGR3D::ProgramVertexBytes)return false;
        // Binding::range requires every draw view to start on64 bytes.
        // Preserve this existing backend rule, including zero attributes and
        // packed lists whose actual prefix is not itself64-byte aligned.
        next+=(prefix+63U)&~63U;
    }
    output=layout;return true;
}
}
