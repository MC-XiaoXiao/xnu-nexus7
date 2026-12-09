/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30MC.h"
namespace Tegra30MC {
static bool add(Plan &p,uint32_t off,uint32_t mask,uint32_t value) {
    if(p.count>=10 || (off&3) || value&~mask)return false;
    Write w={off,mask,value};p.writes[p.count++]=w;return true;
}
bool buildInstallPlan(Tegra30DMA::Domain kind,uint32_t asid,uint32_t directoryPA,Plan &p) {
    p.count=0;
    if((unsigned)kind>=Tegra30DMA::DomainCount || asid>=4 ||
       (directoryPA&0xfff) || directoryPA>0xfffff000U)return false;
    const uint32_t groups[]={0x250,0x268,0x26c};
    const uint32_t clientReg[]={0x228,0x228,0x22c,0x22c};
    const uint32_t clientBits[3][4]={{22,23,22,0},{18,24,0,19},{19,25,1,20}};
    const uint32_t clientCount[]={3,4,4};
    // Program page-table root and flush old translations before enabling clients.
    if(!add(p,PTBASID,0xffffffffU,asid) ||
       !add(p,PTBDATA,0xffffffffU,(directoryPA>>12)|0xe0000000U) ||
       !add(p,PTCFLUSH,0xffffffffU,0) ||
       !add(p,TLBFLUSH,0xffffffffU,0x80000000U|(asid<<29)))return false;
    // Software group: preserve unrelated bits, replace ASID and set enable.
    if(!add(p,groups[kind],0x8000007fU,0x80000000U|asid))return false;
    for(uint32_t i=0;i<clientCount[kind];++i)
        if(!add(p,clientReg[i],1U<<clientBits[kind][i],1U<<clientBits[kind][i]))return false;
    return true;
}
bool install(Tegra30SMMU::Domain &d,const Operations &o) {
    Plan p;
    if(!d.initialized || (!d.mapped && d.kind!=Tegra30DMA::GR3DNV) || d.installAttempted || !o.read ||
       !o.write || !o.barrier || !o.owns || !o.publishTables ||
       !buildInstallPlan(d.kind,d.asid,(uint32_t)d.directoryPhysical,p) ||
       d.groupRegister!=p.writes[4].offset)return false;
    if(!o.owns(o.context,d.kind,d.asid) || !(o.read(o.context,0x10)&1))return false;
    // Do not steal an enabled group, even if the ASID happens to match.
    if(o.read(o.context,d.groupRegister)&0x80000000U)return false;
    d.installAttempted=true;
    if(!o.publishTables(o.context,d))return false;
    o.barrier(o.context);
    for(uint32_t i=0;i<p.count;++i) {
        const Write &w=p.writes[i];
        uint32_t value=w.value;
        if(w.mask!=0xffffffffU)value|=o.read(o.context,w.offset)&~w.mask;
        o.write(o.context,w.offset,value);o.barrier(o.context);
        // PTB_ASID read drains posted MC writes (Linux smmu_flush).
        o.read(o.context,PTBASID);
        // Flush command registers are not stable readback values.
        if(w.offset!=PTCFLUSH && w.offset!=TLBFLUSH &&
           (o.read(o.context,w.offset)&w.mask)!=w.value)return false;
    }
    d.installed=true;return true;
}
static bool groupsMatch(const Tegra30SMMU::Domain &d,const Operations &o) {
    if((o.read(o.context,d.groupRegister)&0x8000007fU)!=(0x80000000U|d.asid))return false;
    return !d.nv2Bound ||
        (o.read(o.context,0x26c)&0x8000007fU)==(0x80000000U|d.asid);
}
bool bindNV2(Tegra30SMMU::Domain &d,const Operations &o) {
    Plan p;
    if(!d.initialized || !d.installed || d.kind!=Tegra30DMA::GR3DNV ||
       d.groupRegister!=0x268 || d.updateQuarantined || d.nv2Attempted ||
       !o.read || !o.write || !o.barrier || !o.owns ||
       !buildInstallPlan(Tegra30DMA::GR3DNV2,d.asid,(uint32_t)d.directoryPhysical,p))return false;
    if(!o.owns(o.context,d.kind,d.asid) ||
       !o.owns(o.context,Tegra30DMA::GR3DNV2,d.asid) ||
       !(o.read(o.context,0x10)&1) || !groupsMatch(d,o) ||
       (o.read(o.context,0x26c)&0x80000000U))return false;
    d.nv2Attempted=true;d.updateQuarantined=true;
    // Use the existing published ASID root, never overwrite PTBASID/PTBDATA.
    // Flush its translations before enabling the second set of idle clients.
    for(uint32_t i=2;i<p.count;++i) {
        const Write &w=p.writes[i];uint32_t value=w.value;
        if(w.mask!=0xffffffffU)value|=o.read(o.context,w.offset)&~w.mask;
        o.write(o.context,w.offset,value);o.barrier(o.context);
        o.read(o.context,PTBASID);
        if(w.offset!=PTCFLUSH && w.offset!=TLBFLUSH &&
           (o.read(o.context,w.offset)&w.mask)!=w.value)return false;
    }
    if(!(o.read(o.context,0x10)&1) || !groupsMatch(d,o) ||
       (o.read(o.context,0x26c)&0x8000007fU)!=(0x80000000U|d.asid))return false;
    d.nv2Bound=true;d.updateQuarantined=false;return true;
}
static bool updatePhase(void *context,const Tegra30SMMU::Domain &d,bool after) {
    const Operations &o=*(const Operations *)context;
    if(!after) {
        // owns verifies the root reservation as well as every consumer using
        // this ASID (including NV2 when sharing NV's address space).
        if(d.nv2Bound && o.ownsGraphicsPair) {
            if(!o.ownsGraphicsPair(o.context,d.kind,d.asid))return false;
        }else {
            if(!o.owns(o.context,d.kind,d.asid))return false;
            if(d.nv2Bound && !o.owns(o.context,Tegra30DMA::GR3DNV2,d.asid))return false;
        }
        if(!(o.read(o.context,0x10)&1))return false;
        return groupsMatch(d,o);
    }
    if(!o.publishTables(o.context,d))return false;
    o.barrier(o.context);
    o.write(o.context,PTCFLUSH,0);o.barrier(o.context);
    o.write(o.context,TLBFLUSH,0x80000000U|(d.asid<<29));o.barrier(o.context);
    o.read(o.context,PTBASID); // drain both posted maintenance commands
    return (o.read(o.context,0x10)&1) && groupsMatch(d,o);
}
Tegra30SMMU::UpdateResult update(Tegra30SMMU::Domain &d,const Operations &o,
    uint32_t iova,const uint64_t *pages,uint32_t count,uint32_t permissions,bool removing) {
    Plan plan;
    if(!o.read || !o.write || !o.barrier || !o.owns || !o.publishTables ||
       !buildInstallPlan(d.kind,d.asid,(uint32_t)d.directoryPhysical,plan) ||
       d.groupRegister!=plan.writes[4].offset)return Tegra30SMMU::UpdateRejected;
    return Tegra30SMMU::update(d,iova,pages,count,permissions,removing,(void *)&o,updatePhase);
}

}
