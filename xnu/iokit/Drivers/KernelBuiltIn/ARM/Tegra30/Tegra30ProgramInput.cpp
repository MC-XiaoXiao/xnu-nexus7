/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30ProgramInput.h"
#include "Tegra30ProgramWire.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <string.h>
namespace TegraRender {
class ProgramInput::Snapshot {
public:
    ProgramFrame frame;
    ProgramWireReuse reuse;
    static void *operator new(size_t bytes) throw(){return IOMalloc(bytes);}
    static void operator delete(void *p){if(p)IOFree(p,sizeof(Snapshot));}
};
class ProgramInput::CompiledUpload:public TegraGPUProgram::PreparedUpload {
public:
    static void *operator new(size_t bytes) throw(){return IOMalloc(bytes);}
    static void operator delete(void *p){if(p)IOFree(p,sizeof(CompiledUpload));}
};
static bool programInputBytes(uint64_t bytes) {
    return bytes==sizeof(ProgramFrame) || bytes==DepthStencilProgramFrameBytes || bytes==DepthRangeProgramFrameBytes ||
        bytes==RasterProgramFrameBytes || bytes==LegacyProgramFrameBytes;
}
bool programInputShape(const void *data,size_t bytes,IOMemoryDescriptor *descriptor) {
    if(descriptor) {
        if(bytes)return false;
        return programInputBytes(descriptor->getLength());
    }
    return data && (programInputBytes(bytes) || programWireShape(bytes));
}
ProgramInput::~ProgramInput(){delete compiled;delete storage;}
const TegraGPUProgram::PreparedUpload *ProgramInput::prepared() const {return acquired?compiled:0;}
const ProgramFrame *ProgramInput::get() const {
    return acquired?&storage->frame:0;
}
bool ProgramInput::reusedUpload() const {return acquired && compiled && compiled->reusedCode();}
uint32_t ProgramInput::acquireRegistered(const void *data,size_t bytes,const ProgramInput &code) {
    if(acquired)return Busy;
    if(!code.acquired || !code.compiled || &code==this || !data || !programWireShape(bytes))return BadArgument;
    Snapshot *snapshot=storage?storage:new Snapshot;if(!snapshot)return NoMemory;
    storage=0;
    if(!unpackProgram(data,bytes,snapshot->frame,&snapshot->reuse)){delete snapshot;return BadArgument;}
    if(!compiled)compiled=new CompiledUpload;
    if(!compiled){delete snapshot;return NoMemory;}
    ProgramFrame &frame=snapshot->frame;TegraGPUProgram::Layout layout;
    const bool valid=compiled->prepareRegistered(*code.compiled,frame.vertexUniforms,frame.fragmentUniforms)==TegraGPUProgram::Valid &&
        compiled->information(layout) && validateProgramFrameState(frame,layout)==Success;
    if(!valid){compiled->invalidate();delete snapshot;return BadArgument;}
    validatedLayout=layout;storage=snapshot;acquired=true;return Success;
}
uint32_t ProgramInput::acquire(const void *data,size_t bytes,IOMemoryDescriptor *descriptor,
    const ProgramInput *const *codeHints,unsigned hintCount) {
    if(acquired)return Busy;
    if(!programInputShape(data,bytes,descriptor) || hintCount>ProgramBatchDrawLimit ||
       (hintCount && !codeHints))return BadArgument;
    // This immutable snapshot is only read by the CPU. The queue copies its
    // active attributes into separate DMA storage before launching hardware.
    Snapshot *snapshot=storage?storage:new Snapshot;
    if(!snapshot)return NoMemory;
    ProgramFrame *copy=&snapshot->frame;
    storage=0;
    const size_t inputBytes=descriptor?(size_t)descriptor->getLength():bytes;
    const bool packed=!descriptor && programWireShape(inputBytes);
    if(packed) {
        if(!unpackProgram(data,inputBytes,*copy,&snapshot->reuse)){delete snapshot;return BadArgument;}
    }else if(descriptor) {
        snapshot->reuse.invalidate();
        memset(copy,0,sizeof(ProgramFrame));
        // IOUserClient creates the OOL descriptor without preparing it.
        if(descriptor->prepare(kIODirectionOut)!=kIOReturnSuccess){delete snapshot;return Error;}
        size_t copied=descriptor->readBytes(0,copy,inputBytes);
        bool completed=descriptor->complete(kIODirectionOut)==kIOReturnSuccess;
        if(copied!=inputBytes || !completed){delete snapshot;return Error;}
    }else {
        snapshot->reuse.invalidate();
        memset(copy,0,sizeof(ProgramFrame));
        memcpy(copy,data,inputBytes);
    }
    const uint32_t flags=copy->flags;
    if((inputBytes==LegacyProgramFrameBytes && (flags&ProgramExtensionFlags)) ||
       (inputBytes==RasterProgramFrameBytes && (flags&(ProgramDepthRange|ProgramDepthStencil|ProgramPolygonOffset))) ||
       (inputBytes==DepthRangeProgramFrameBytes && (flags&(ProgramDepthStencil|ProgramPolygonOffset))) ||
       (inputBytes==DepthStencilProgramFrameBytes && (flags&ProgramPolygonOffset))) {
        delete snapshot;return BadArgument;
    }
    if(!compiled)compiled=new CompiledUpload;
    if(!compiled){delete snapshot;return NoMemory;}
    // Search the batch's other owned slots rather than tying shader reuse
    // to the draw's position modulo eight. Each destination keeps independent
    // generated words/constants; no cached input borrows another's lifetime.
    if(!compiled->matchesCode(copy->vertex,copy->fragment))for(unsigned i=0;i<hintCount;++i) {
        const ProgramInput *hint=codeHints[i];
        if(hint && hint!=this && hint->compiled && compiled->reuseCode(*hint->compiled,copy->vertex,copy->fragment))break;
    }
    // Compile once from this exact owned snapshot. Resource validation later
    // reuses only generated words and masks, never a client validation claim.
    TegraGPUProgram::Layout layout;
    uint32_t result=validateProgramFrame(*copy,layout,compiled);
    if(result!=Success){compiled->invalidate();delete snapshot;return result;}
    validatedLayout=layout;storage=snapshot;acquired=true;return Success;
}
}
