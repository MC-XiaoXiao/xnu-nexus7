/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30RenderProgram.h"
#include <string.h>
namespace TegraRender {
static uint32_t validateState(const ProgramFrame &f) {
    uint32_t mode,count;
    if(f.version!=Version || !decodeProgramPrimitive(f.flags,mode,count) || !imageResourceID(f.target) ||
       (f.textureMask&~0xffffU) || (f.linearMask&~f.textureMask) ||
       !f.width || !f.height || f.x>4096 || f.y>4096 ||
       f.width>4096-f.x || f.height>4096-f.y)return BadArgument;
    if(f.flags&ProgramViewport) {
        if(!validProgramViewport(f.viewport))return BadArgument;
    }else for(unsigned lane=0;lane<4;++lane)if(f.viewport[lane])return BadArgument;
    if(f.flags&ProgramDepthRange) {
        if(!validProgramDepthRange(f.depthRange))return BadArgument;
    }else if(f.depthRange[0] || f.depthRange[1])return BadArgument;
    if(f.flags&ProgramPolygonOffset) {
        if(!validProgramPolygonOffset(f.polygonOffset))return BadArgument;
    }else if(f.polygonOffset[0] || f.polygonOffset[1])return BadArgument;
    if(f.flags&ProgramDepthStencil) {
        if(!TegraAttachment::validate(f.depthStencil) ||
           (f.depthStencil.depthTest?!imageResourceID(f.depth):f.depth!=0) ||
           (f.depthStencil.stencilTest?!imageResourceID(f.stencil):f.stencil!=0) ||
           (f.depth && (f.depth==f.target || f.depth==f.stencil)) ||
           (f.stencil && f.stencil==f.target))return BadArgument;
        for(unsigned unit=0;unit<16;++unit)if(f.textureMask&(1U<<unit))
            if((f.depth && f.depth==f.textures[unit]) || (f.stencil && f.stencil==f.textures[unit]))return BadArgument;
    }else if(f.depth || f.stencil || !TegraAttachment::zero(f.depthStencil))return BadArgument;
    if(!(f.flags&ProgramSamplerWrap) && (f.samplerWrap[0] || f.samplerWrap[1]))return BadArgument;
    if(!validProgramMipmaps(f.flags,f.textureMask,f.samplerMips) || (f.magLinearMask&~f.textureMask) ||
       (!(f.flags&ProgramSeparateFilters) && f.magLinearMask))return BadArgument;
    for(unsigned unit=0;unit<16;++unit) {
        uint32_t s=(f.samplerWrap[0]>>(2*unit))&3U,t=(f.samplerWrap[1]>>(2*unit))&3U;
        if(s>MirroredRepeat || t>MirroredRepeat || ((s || t) && !(f.textureMask&(1U<<unit))))return BadArgument;
    }
    return Success;
}
static uint32_t validateInputs(const ProgramFrame &f,const TegraGPUProgram::Layout &checked) {
    uint32_t mode,count;
    if(!decodeProgramPrimitive(f.flags,mode,count) ||
       ((checked.attributeMask|checked.samplerMask)&~0xffffU))return BadArgument;
    if((f.flags&ProgramPackedList) && count>programListCapacity(checked.attributeMask))return BadArgument;
    for(unsigned slot=0;slot<16;++slot) {
        if(checked.samplerMask&(1U<<slot)) {
            unsigned unit=f.fragmentUniforms.samplerUnits[slot];
            if(unit>=16 || !(f.textureMask&(1U<<unit)) || !imageResourceID(f.textures[unit]) ||
               f.target==f.textures[unit])return BadArgument;
        }
        if(checked.attributeMask&(1U<<slot)) {
            const unsigned start=programAttributeWordOffset(f.flags,checked.attributeMask,slot);
            for(unsigned v=0;v<count;++v)for(unsigned c=0;c<4;++c) {
                // ProgramFrame owns aligned uint32_t attribute storage. Avoid
                // an out-of-line four-byte memcpy for every vertex component
                // in the kernel's -fno-builtin build.
                const uint32_t *attributes=(const uint32_t *)(const void *)f.attributes;
                const uint32_t value=attributes[start+v*4+c];
                if((value&0x7f800000U)==0x7f800000U)return BadArgument;
            }
        }
    }
    return Success;
}
uint32_t validateProgramFrameState(const ProgramFrame &f,const TegraGPUProgram::Layout &checked) {
    if(validateState(f)!=Success)return BadArgument;
    return validateInputs(f,checked);
}
uint32_t validateProgramFrame(const ProgramFrame &f,TegraGPUProgram::Layout &layout,
                              TegraGPUProgram::PreparedUpload *compiled) {
    if(compiled)compiled->invalidate();
    if(validateState(f)!=Success)return BadArgument;
    TegraGPUProgram::Layout checked;
    if(compiled) {
        if(compiled->prepare(f.vertex,f.fragment,f.vertexUniforms,f.fragmentUniforms)!=TegraGPUProgram::Valid ||
           !compiled->information(checked))return BadArgument;
    }else if(TegraGPUProgram::validate(f.vertex,f.fragment,f.vertexUniforms,f.fragmentUniforms,checked)!=TegraGPUProgram::Valid)return BadArgument;
    if(validateInputs(f,checked)!=Success)return BadArgument;
    layout=checked;return Success;
}
}
