/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DMA_H
#define TEGRA30_DMA_H
#include <stdint.h>
namespace Tegra30DMA {
enum Domain { Host1xHC=0, GR3DNV=1, GR3DNV2=2, DomainCount=3 };
struct Segment { uint64_t physical; uint32_t bytes; uint32_t dma; };
struct Readiness {
    bool mmio,clocks,hostOwnership,gr3dOwnership;
    bool hostDomain,gr3dDomain,channel,syncpoint,command;
};
bool acceleratorReady(const Readiness &state);
enum { PageBytes=4096, TableEntries=1024, Read=1, Write=2 };
// Pure hardware-format encoding; no MC register writes or cache publication.
// Input physical pages must come from prepared kernel descriptors. Callers
// serialize table edits and retain backing pages until DMA drain/reset.
bool encodePage(uint64_t physical,uint32_t permissions,uint32_t &entry);
bool encodeTable(uint64_t physical,uint32_t &entry);
// Map within one 4 MiB PDE window. Reject occupied entries and validate the
// complete batch before writing, so failure leaves the table unchanged.
bool mapPages(uint32_t *table,uint32_t iova,const uint64_t *pages,
              uint32_t count,uint32_t permissions);
// Tegra30 host1x01 and GR3D command addresses are 32-bit. This validator
// checks an identity segment only; it never claims that MC/IOMMU owns it.
bool validateIdentitySegment(uint64_t physical,uint32_t bytes,uint32_t *dma);
// Identity DMA is usable only when every consumer has an established domain
// policy. A DT iommus declaration alone is not proof that a mapping exists.
bool identityPolicy(bool hostDomain,bool gr3dDomain,bool hostIOMMU,
                    bool gr3dIOMMU,bool firewallAllowsIdentity);
}
#endif
