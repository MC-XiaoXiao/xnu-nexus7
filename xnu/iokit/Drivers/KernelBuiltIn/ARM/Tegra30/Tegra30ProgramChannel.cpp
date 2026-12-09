/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GR3DProgram.h"
#include "Tegra30Host1x.h"
#include "Tegra30GraphicsResources.h"
#include <string.h>
namespace TegraGraphicsResources {
bool Table::validateProgram(const TegraGR3D::ProgramQuad &q,const TegraGR3D::ProgramCommandInfo &info,
                            const TegraGPUProgram::PreparedUpload *compiled) const {
    TegraGR3D::ProgramCommandInfo actual;
    if(TegraGR3D::measureProgramQuad(q,31,actual,compiled)!=TegraGR3D::ProgramReady || memcmp(&actual,&info,sizeof(info)))return false;
    return validateProgramResources(q,actual);
}
bool Table::validateProgramResources(const TegraGR3D::ProgramQuad &q,const TegraGR3D::ProgramCommandInfo &actual) const {
    if(!contains(q.target.buffer.dma,q.target.buffer.bytes,Target) || !contains(q.vertices.dma,q.vertices.bytes,Vertex))return false;
    if(q.depthStencil.depthTest && !contains(q.depth.buffer.dma,q.depth.buffer.bytes,Depth))return false;
    if(q.depthStencil.stencilTest && !contains(q.stencil.buffer.dma,q.stencil.buffer.bytes,Stencil))return false;
    for(unsigned unit=0;unit<16;++unit)if(actual.textureMask&(1U<<unit)) {
        const TegraGR3D::Buffer &b=q.textures[unit].buffer;if(!contains(b.dma,b.bytes,Texture))return false;
    }
    return true;
}
bool Table::beginProgram(const TegraGR3D::ProgramQuad &q,const TegraGR3D::ProgramCommandInfo &info,
                         const TegraGPUProgram::PreparedUpload *compiled) {
    if(leased || !validateProgram(q,info,compiled))return false;leased=true;return true;
}
}
namespace TegraHost1x {
Result Channel::submitProgramQuad(const TegraGR3D::ProgramQuad &q,const ProgramPreparation &preparation,uint32_t *fence) {
    if(!bound || !fence || !preparation.prepare)return Invalid;
    if(poisoned)return Fault;if(inFlight)return Busy;
    if(!(io.readChannel(io.context,DMAControl)&Stop) || !(io.readChannel(io.context,FIFOStatus)&FIFOEmpty) ||
       observedCounter()!=lastCompleted)return fail();
    TegraGR3D::ProgramCommandInfo info;
    // Leave a whole fetch before DMAEND. The private stopped command storage
    // is the scratch range; no 4/16 KiB temporary command array is on the stack.
    if(TegraGR3D::buildProgramQuad(q,storage.words,(storage.bytes-8)/4,syncpoint,info,preparation.compiled)!=TegraGR3D::ProgramReady)return Invalid;
    uint32_t count=info.wordCount,padded=count+(count&1U);
    if(!preparation.prepare(preparation.context,q,info,preparation.compiled))return Invalid;
    if(count&1U)storage.words[count]=0x20000000U;
    return launch(padded*4,fence);
}
}
