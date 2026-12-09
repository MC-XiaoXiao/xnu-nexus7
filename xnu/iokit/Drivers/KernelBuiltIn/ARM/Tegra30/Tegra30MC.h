/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_MC_H
#define TEGRA30_MC_H
#include <stdint.h>
#include "Tegra30DMA.h"
#include "Tegra30SMMUDomain.h"
namespace Tegra30MC {
enum { PTBASID=0x01c, PTBDATA=0x020, TLBFLUSH=0x030, PTCFLUSH=0x034 };
struct Write { uint32_t offset,mask,value; };
struct Plan { Write writes[10]; uint32_t count; };
// Build the exact ordered writes from Linux Tegra30 MC/SMMU register facts.
// This function does not access MMIO, enable a group, or flush hardware.
bool buildInstallPlan(Tegra30DMA::Domain,uint32_t asid,uint32_t directoryPA,Plan &);
struct Operations {
    void *context;
    uint32_t (*read)(void *,uint32_t);
    void (*write)(void *,uint32_t,uint32_t);
    void (*barrier)(void *);
    // Verify idle consumers and exclusive group/ASID reservation under the
    // platform MC lock, held throughout install. Stopped DMA is insufficient.
    bool (*owns)(void *,Tegra30DMA::Domain,uint32_t);
    // Publish both pinned PD/PT pages to the MC table-walk domain; a compiler
    // or MMIO barrier alone cannot satisfy this callback.
    bool (*publishTables)(void *,const Tegra30SMMU::Domain &);
    // Optional complete proof for a shared NV/NV2 domain under the same
    // exclusive lock. Null retains separate per-domain ownership callbacks.
    bool (*ownsGraphicsPair)(void *,Tegra30DMA::Domain,uint32_t);
};
// SMMU must already be globally configured. This does not enable/reset it,
// allocate an ASID or alter display groups. Any attempt quarantines the
// domain until a verified detach/reset; success marks installed.
bool install(Tegra30SMMU::Domain &,const Operations &);
// Bind exclusively owned/idle NV2 clients to an installed NV domain's ASID.
// Does not reprogram the PTB root. Partial failure quarantines the entire NV
// domain; no retry or release is allowed until a proven device detach/reset.
bool bindNV2(Tegra30SMMU::Domain &,const Operations &);
// Update under exclusive MC/consumer ownership with all engine DMA drained.
// Whole-PTC and ASID-TLB flushes use Tegra30 encodings. No client/group reset.
Tegra30SMMU::UpdateResult update(Tegra30SMMU::Domain &,const Operations &,
    uint32_t iova,const uint64_t *pages,uint32_t count,uint32_t permissions,bool removing);
}
#endif
