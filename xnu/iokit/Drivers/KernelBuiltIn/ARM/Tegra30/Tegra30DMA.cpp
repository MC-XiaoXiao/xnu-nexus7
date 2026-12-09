/* SPDX-License-Identifier: BSD-2-Clause
 * Independently implemented table encoder. Register-format facts checked
 * against Linux v6.1 drivers/iommu/tegra-smmu.c and tegra30 MC SoC data.
 */
#include "Tegra30DMA.h"
namespace Tegra30DMA {
bool encodePage(uint64_t physical,uint32_t permissions,uint32_t &entry) {
    if((physical&4095) || physical>0xfffff000ULL || !permissions ||
       (permissions&~(Read|Write)))return false;
    uint32_t attributes=0x20000000U;
    if(permissions&Read)attributes|=0x80000000U;
    if(permissions&Write)attributes|=0x40000000U;
    entry=(uint32_t)(physical>>12)|attributes;return true;
}
bool encodeTable(uint64_t physical,uint32_t &entry) {
    if((physical&4095) || physical>0xfffff000ULL)return false;
    entry=(uint32_t)(physical>>12)|0xf0000000U;return true;
}
bool mapPages(uint32_t *table,uint32_t iova,const uint64_t *pages,
              uint32_t count,uint32_t permissions) {
    uint32_t first=(iova>>12)&1023,encoded=0;
    if(!table || ((uintptr_t)table&3) || !pages || !count || (iova&4095) ||
       count>TableEntries-first)return false;
    for(uint32_t i=0;i<count;++i)
        if(table[first+i] || !encodePage(pages[i],permissions,encoded))return false;
    for(uint32_t i=0;i<count;++i) {
        encodePage(pages[i],permissions,encoded);table[first+i]=encoded;
    }
    return true;
}
bool acceleratorReady(const Readiness &s) {
    return s.mmio && s.clocks && s.hostOwnership && s.gr3dOwnership &&
           s.hostDomain && s.gr3dDomain && s.channel && s.syncpoint && s.command;
}
bool validateIdentitySegment(uint64_t physical,uint32_t bytes,uint32_t *dma) {
    if(!dma || !bytes || (physical&4095) || (bytes&4095) ||
       physical>0xffffffffULL || physical+bytes>0x100000000ULL)return false;
    *dma=(uint32_t)physical;return true;
}
bool identityPolicy(bool hostDomain,bool gr3dDomain,bool hostIOMMU,
                    bool gr3dIOMMU,bool firewallAllowsIdentity) {
    if(!hostDomain || !gr3dDomain)return false;
    // With an active IOMMU, an identity physical address is invalid until the
    // corresponding stream group has been programmed. Without IOMMU, the
    // platform must explicitly allow direct 32-bit identity DMA.
    if(hostIOMMU || gr3dIOMMU)return false;
    return firewallAllowsIdentity;
}
}
