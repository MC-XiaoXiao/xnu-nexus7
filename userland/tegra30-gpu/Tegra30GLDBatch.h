/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GLD_BATCH_H
#define TEGRA30_GLD_BATCH_H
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
    void reset(){bytes=registered?TegraRender::ProgramCatalogHeaderBytes:TegraRender::ProgramBatchHeaderBytes;count=0;}
    void clear(){free(storage);storage=0;reset();}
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
        bytes+=length;++count;
        storage[2]=count;storage[3]=(uint32_t)bytes;return Success;
    }
};
}
#endif
