/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30GraphicsClockPolicy.h"
#include "Tegra30PMIC.h"
#include <IOKit/IOMemoryDescriptor.h>
namespace TegraGPU {
uint32_t verifiedGraphicsClock() {
    Tegra30PMIC *pmic=Tegra30PMIC::copyController();
    if(!pmic)return 102000000U;
    const unsigned coreUV=pmic->coreVoltageUV();pmic->release();
    if(coreUV<1200000 || coreUV>1350000)return 102000000U;
    // Fuse shadow registers only; no fuse, regulator, parent PLL or EMC write.
    IOMemoryDescriptor *memory=IOMemoryDescriptor::withPhysicalAddress(0x7000f800,0x400,kIODirectionIn);
    if(!memory)return 102000000U;
    IOMemoryMap *mapping=memory->map(kIOMapInhibitCache);uint32_t rate=102000000U;
    if(mapping && mapping->getLength()>=0x118 && mapping->getAddress()) {
        const volatile uint32_t *fuse=(const volatile uint32_t *)mapping->getAddress();
        rate=graphicsClockPolicy(coreUV,fuse[0x110/4],fuse[0x114/4]);
    }
    if(mapping)mapping->release();memory->release();return rate;
}
}
