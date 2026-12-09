/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30DisplayCopyRelease.h"
#include "Tegra30Surface.h"
namespace TegraDisplay {
IOReturn releaseCopiedProducerUses(uint32_t ids[3],IOMemoryDescriptor *backings[3]) {
    for(unsigned i=0;i<3;++i)if((ids[i]!=0)!=(backings[i]!=0))return kIOReturnBadArgument;
    for(unsigned i=0;i<3;++i)if(ids[i]) {
        if(!releaseSurfaceGPUUse(ids[i],backings[i]))return kIOReturnError;
        ids[i]=0;backings[i]=0;
    }
    return kIOReturnSuccess;
}
}
