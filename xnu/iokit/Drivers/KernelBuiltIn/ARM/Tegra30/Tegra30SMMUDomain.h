/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SMMU_DOMAIN_H
#define TEGRA30_SMMU_DOMAIN_H
#include <stdint.h>
#include "Tegra30DMA.h"
namespace Tegra30SMMU {
struct Domain;
enum UpdateResult { UpdateRejected, UpdateApplied, UpdateQuarantined };
// after=false verifies exclusive ownership and idle consumers before mutation;
// after=true publishes updated tables and completes PTC/TLB maintenance.
// Caller holds the MC/domain/consumer locks across both phases.
typedef bool (*UpdateCallback)(void *,const Domain &,bool after);
// A transition batch can retain several full-screen targets and textures.
// Cover64 MiB with ordinary4 MiB PDEs; page zero remains unavailable.
enum { MaxTables=16, AddressBytes=MaxTables*0x400000U };
typedef bool (*InstallCallback)(void *,Tegra30DMA::Domain,uint32_t,
                                uint32_t,uint32_t);
// Callback arguments: kind, ASID, software-group ASID register offset, PD PA.
// Success requires cache publication, MC install and PTC/TLB maintenance.
// Failure may have touched hardware: backing remains quarantined. No retry,
// remap or release is supported until a future proven detach/reset operation.
struct Domain {
    Tegra30DMA::Domain kind;
    uint32_t *directory,*table;
    uint64_t directoryPhysical,tablePhysical;
    uint32_t *tables[MaxTables];
    uint64_t tablePages[MaxTables];
    uint32_t asid,groupRegister,mappedPages;
    uint32_t updateIOVA,updatePageCount;
    bool initialized,mapped,installed,installAttempted,updateQuarantined;
    bool nv2Attempted,nv2Bound;
    Domain():kind(Tegra30DMA::Host1xHC),directory(0),table(0),
        directoryPhysical(0),tablePhysical(0),asid(0),groupRegister(0),mappedPages(0),updateIOVA(0),updatePageCount(0),
        initialized(false),mapped(false),installed(false),installAttempted(false),updateQuarantined(false),nv2Attempted(false),nv2Bound(false) {
        for(unsigned i=0;i<MaxTables;++i){tables[i]=0;tablePages[i]=0;}
    }
private:
    Domain(const Domain &);
    Domain &operator=(const Domain &);
};
bool initialize(Domain &,Tegra30DMA::Domain,uint32_t *,uint64_t,
                uint32_t *,uint64_t,uint32_t,uint32_t);
bool map(Domain &,uint32_t,const uint64_t *,uint32_t,uint32_t);
// Attach a prepared, exclusive 4 KiB table for a PDE before MC installation.
// Kernel ownership of every backing page remains the caller's responsibility.
bool attachTable(Domain &,uint32_t index,uint32_t *,uint64_t);
// Remove only this exact mapping while it has never been installed. Validate
// every PTE before mutation; installed/failed-install backing stays pinned.
bool unmap(Domain &,uint32_t,const uint64_t *,uint32_t,uint32_t);
bool install(Domain &,void *,InstallCallback);
// Only installed, nonquarantined domains with preattached tables may update.
// Rejected leaves every PTE unchanged. Quarantined means publication or flush
// failed after mutation; retain BOTH removed and new backing until proven reset.
UpdateResult update(Domain &,uint32_t,const uint64_t *,uint32_t,uint32_t,
                    bool removing,void *,UpdateCallback);
// Within the provider's contiguous PD + preattached PT allocation. Initial
// installation publishes everything; live updates publish only changed PTEs.
bool publicationRange(const Domain &,uint32_t &offset,uint32_t &bytes);
// Forget an empty, never-installed domain before releasing its table backing.
bool discardEmpty(Domain &);
}
#endif
