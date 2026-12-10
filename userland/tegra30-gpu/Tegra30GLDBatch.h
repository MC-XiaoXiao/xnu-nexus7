/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_BATCH_H
#define TEGRA30_GLD_BATCH_H
#include "Tegra30GLDDrawMerge.h"
#include "Tegra30ProgramBatchWire.h"
#include "Tegra30ProgramCatalogWire.h"
#include <stdlib.h>
namespace TegraGLD {
// Owned wire records only. Resource identities are protected by the object
// registry until a boundary submits the batch and the kernel takes leases.
// Zero-initialize; retain allocation between batches, release on termination.
struct ProgramBatch {
    uint32_t *storage;
    size_t bytes;
    uint32_t count;
    bool registered;
    TegraRender::ProgramFrame *mergeTail;
    uint64_t mergeCode;
    uint32_t mergeMask;
    void reset() {
        bytes=registered?TegraRender::ProgramCatalogHeaderBytes:TegraRender::ProgramBatchHeaderBytes;
        count=0;mergeCode=0;
    }
    void clear(){free(mergeTail);mergeTail=0;free(storage);storage=0;reset();}
    uint32_t append(const TegraRender::ProgramFrame &frame,uint64_t code=0) {
        using namespace TegraRender;
        if(count==ProgramBatchDrawLimit)return Busy;
        if(count && registered!=(code!=0))return Busy;
        if(!storage) {
            storage=(uint32_t *)malloc(ProgramBatchWireBytes);
            if(!storage)return NoMemory;
        }
        if(!count) {
            registered=code!=0;reset();memset(storage,0,bytes);
            storage[0]=registered?ProgramCatalogMagic:ProgramBatchMagic;storage[1]=ProgramBatchVersion;
        }
        uint32_t packed[ProgramWireBytes/4];
        const size_t compressed=packActiveProgram(frame,packed,registered);
        if(registered && !compressed)return BadArgument;
        const size_t length=compressed?compressed:sizeof(frame);
        if(length>ProgramBatchWireBytes-bytes)return BadArgument;
        memcpy((uint8_t *)storage+bytes,compressed?(const void *)packed:&frame,length);
        storage[4+count]=(uint32_t)length;
        if(registered) {
            storage[4+ProgramBatchDrawLimit+2*count]=(uint32_t)code;
            storage[5+ProgramBatchDrawLimit+2*count]=(uint32_t)(code>>32);
        }
        bytes+=length;++count;mergeCode=0;
        storage[2]=count;storage[3]=(uint32_t)bytes;return Success;
    }
    uint32_t appendNative(TegraRender::ProgramFrame &frame,uint64_t code,uint32_t mask,
                          bool premultipliedSourceOver=false) {
        using namespace TegraRender;
        if(count==ProgramBatchDrawLimit)return Busy;
        const bool remember=code && canMergeDraw(frame,premultipliedSourceOver);
        if(remember && mergeCode==code && mergeMask==mask && replaceTail(frame))return Success;
        const uint32_t result=append(frame,code);
        if(result!=Success || !remember)return result;
        if(!mergeTail)mergeTail=(ProgramFrame *)malloc(sizeof(ProgramFrame));
        if(mergeTail) {
            copyDrawWindow(*mergeTail,frame);
            mergeCode=code;mergeMask=mask;
        }
        return Success;
    }
private:
    bool replaceTail(TegraRender::ProgramFrame &frame) {
        using namespace TegraRender;
        if(!TegraMergeProfile::sameState(*mergeTail,frame) ||
           !TegraMergeProfile::sameUniforms(mergeTail->vertexUniforms,frame.vertexUniforms) ||
           !TegraMergeProfile::sameUniforms(mergeTail->fragmentUniforms,frame.fragmentUniforms))return false;
        uint32_t merged[sizeof(frame.attributes)/4]={},flags;
        if(!mergeDrawGeometry(*mergeTail,frame,mergeMask,merged,flags))return false;
        uint32_t wire[ProgramWireBytes/4];
        const size_t separate=packActiveProgram(frame,wire,true);
        if(!separate)return false;

        // Encode in scratch before changing any accepted record. Restore the
        // caller's geometry so the same ordinary append can handle a miss.
        uint32_t original[sizeof(frame.attributes)/4];
        memcpy(original,frame.attributes,sizeof(original));
        const uint32_t oldFlags=frame.flags;
        memcpy(frame.attributes,merged,sizeof(merged));frame.flags=flags;
        const size_t length=packActiveProgram(frame,wire,true);
        memcpy(frame.attributes,original,sizeof(original));frame.flags=oldFlags;

        const size_t previous=storage[4+count-1];
        const size_t prefix=bytes-previous;
        if(!length || length>ProgramBatchWireBytes-prefix)return false;
        // Keep an otherwise inline IOKit request inline. An already OOL
        // request can trade more vertex bytes for fewer hardware draws.
        const size_t inlineLimit=4096;
        if(bytes+separate<=inlineLimit && prefix+length>inlineLimit)return false;
        memcpy((uint8_t *)storage+prefix,wire,length);
        storage[4+count-1]=(uint32_t)length;
        bytes=prefix+length;storage[3]=(uint32_t)bytes;
        memcpy(mergeTail->attributes,merged,sizeof(merged));mergeTail->flags=flags;
        return true;
    }
};
}
#endif
