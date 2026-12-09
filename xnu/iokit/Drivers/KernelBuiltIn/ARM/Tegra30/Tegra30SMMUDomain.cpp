/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30SMMUDomain.h"
#include <string.h>
namespace Tegra30SMMU {
bool discardEmpty(Domain &d) {
    if(d.mapped || d.mappedPages || d.installAttempted || d.installed)return false;
    d.directory=0;d.table=0;d.directoryPhysical=0;d.tablePhysical=0;
    for(unsigned i=0;i<MaxTables;++i){d.tables[i]=0;d.tablePages[i]=0;}
    d.initialized=false;d.asid=0;d.groupRegister=0;d.updateIOVA=d.updatePageCount=0;return true;
}
bool publicationRange(const Domain &d,uint32_t &offset,uint32_t &bytes) {
    if(!d.initialized || !d.directory)return false;
    uint32_t start=0,length=(MaxTables+1)*4096;
    if(d.installed && d.updateQuarantined && d.updatePageCount) {
        if((d.updateIOVA&4095) || d.updateIOVA>=AddressBytes ||
           d.updatePageCount>(AddressBytes-d.updateIOVA)/4096)return false;
        const unsigned first=d.updateIOVA>>22;
        const unsigned last=(d.updateIOVA+(d.updatePageCount-1)*4096)>>22;
        const uintptr_t directory=(uintptr_t)d.directory;
        if(directory>~uintptr_t(0)-(MaxTables+1)*4096)return false;
        for(unsigned i=first;i<=last;++i)
            if((uintptr_t)d.tables[i]!=directory+(i+1)*4096)return false;
        start=4096+(d.updateIOVA>>12)*sizeof(uint32_t);
        length=d.updatePageCount*sizeof(uint32_t);
    }
    offset=start;bytes=length;return true;
}
bool initialize(Domain &d,Tegra30DMA::Domain kind,uint32_t *directory,
                uint64_t directoryPhysical,uint32_t *table,uint64_t tablePhysical,
                uint32_t asid,uint32_t groupRegister) {
    const uint32_t registers[]={0x250,0x268,0x26c};
    if(d.initialized || (unsigned)kind>=Tegra30DMA::DomainCount || !directory || !table ||
       directory==table || directoryPhysical==tablePhysical ||
       ((uintptr_t)directory&4095) || ((uintptr_t)table&4095) ||
       (directoryPhysical&4095) || (tablePhysical&4095) ||
       directoryPhysical>0xfffff000ULL || tablePhysical>0xfffff000ULL ||
       asid>=4 || groupRegister!=registers[(unsigned)kind])return false;
    memset(directory,0,Tegra30DMA::TableEntries*sizeof(uint32_t));
    memset(table,0,Tegra30DMA::TableEntries*sizeof(uint32_t));
    uint32_t pde=0;
    if(!Tegra30DMA::encodeTable(tablePhysical,pde))return false;
    directory[0]=pde;
    d.kind=kind;d.directory=directory;d.table=table;
    d.directoryPhysical=directoryPhysical;d.tablePhysical=tablePhysical;
    for(unsigned i=0;i<MaxTables;++i){d.tables[i]=0;d.tablePages[i]=0;}
    d.tables[0]=table;d.tablePages[0]=tablePhysical;
    d.asid=asid;d.groupRegister=groupRegister;d.initialized=true;
    d.mapped=false;d.mappedPages=0;d.updateIOVA=d.updatePageCount=0;d.installed=false;return true;
}
bool attachTable(Domain &d,uint32_t index,uint32_t *table,uint64_t physical) {
    uint32_t entry=0;
    if(!d.initialized || d.installAttempted || !index || index>=MaxTables ||
       !table || ((uintptr_t)table&4095) || d.tables[index] || d.directory[index] ||
       table==d.directory || physical==d.directoryPhysical ||
       !Tegra30DMA::encodeTable(physical,entry))return false;
    for(unsigned i=0;i<MaxTables;++i)
        if(d.tables[i] && (d.tables[i]==table || d.tablePages[i]==physical))return false;
    memset(table,0,4096);d.tables[index]=table;d.tablePages[index]=physical;
    d.directory[index]=entry;return true;
}
static bool checkRange(Domain &d,uint32_t iova,const uint64_t *pages,uint32_t count,
                       uint32_t permissions,bool removing,bool live=false) {
    if(!d.initialized || (live?(!d.installed || d.updateQuarantined):d.installAttempted) || !pages || !count || (iova&4095) ||
       iova>=AddressBytes || count>(AddressBytes-iova)/4096 ||
       (removing && count>d.mappedPages))return false;
    for(uint32_t i=0;i<count;++i) {
        uint32_t address=iova+i*4096,entry=0;
        uint32_t *table=d.tables[address>>22];
        if(!table || !Tegra30DMA::encodePage(pages[i],permissions,entry))return false;
        uint32_t existing=table[(address>>12)&1023];
        if(removing?existing!=entry:existing!=0)return false;
    }
    return true;
}
bool map(Domain &d,uint32_t iova,const uint64_t *pages,uint32_t count,uint32_t permissions) {
    if(!checkRange(d,iova,pages,count,permissions,false))return false;
    for(uint32_t i=0;i<count;++i) {
        uint32_t address=iova+i*4096,entry=0;
        Tegra30DMA::encodePage(pages[i],permissions,entry);
        d.tables[address>>22][(address>>12)&1023]=entry;
    }
    d.mappedPages+=count;d.mapped=true;return true;
}
bool install(Domain &d,void *context,InstallCallback callback) {
    if(!d.initialized || (!d.mapped && d.kind!=Tegra30DMA::GR3DNV) || d.installAttempted || !callback)return false;
    d.installAttempted=true;
    if(!callback(context,d.kind,d.asid,d.groupRegister,(uint32_t)d.directoryPhysical))return false;
    d.installed=true;return true;
}
static void applyUnmap(Domain &d,uint32_t iova,uint32_t count) {
    for(uint32_t i=0;i<count;++i) {
        uint32_t address=iova+i*4096;
        d.tables[address>>22][(address>>12)&1023]=0;
    }
    // checkRange verified every exact PTE before mutation. Count those pages
    // instead of rereading all four uncached hardware tables per resource.
    d.mappedPages-=count;d.mapped=d.mappedPages!=0;
}
bool unmap(Domain &d,uint32_t iova,const uint64_t *pages,uint32_t count,uint32_t permissions) {
    if(!checkRange(d,iova,pages,count,permissions,true))return false;
    applyUnmap(d,iova,count);return true;
}
UpdateResult update(Domain &d,uint32_t iova,const uint64_t *pages,uint32_t count,
                    uint32_t permissions,bool removing,void *context,UpdateCallback callback) {
    if(!callback || !checkRange(d,iova,pages,count,permissions,removing,true))return UpdateRejected;
    if(!callback(context,d,false))return UpdateRejected;
    // Mark unsafe before changing a PTE. No backing can be released while a
    // publication failure may leave stale translations in PTC/TLB caches.
    d.updateQuarantined=true;
    d.updateIOVA=iova;d.updatePageCount=count;
    if(removing)applyUnmap(d,iova,count);
    else {
        for(uint32_t i=0;i<count;++i) {
            uint32_t address=iova+i*4096,entry=0;
            Tegra30DMA::encodePage(pages[i],permissions,entry);
            d.tables[address>>22][(address>>12)&1023]=entry;
        }
        d.mappedPages+=count;d.mapped=true;
    }
    if(!callback(context,d,true))return UpdateQuarantined;
    d.updateIOVA=d.updatePageCount=0;
    d.updateQuarantined=false;return UpdateApplied;
}
}
