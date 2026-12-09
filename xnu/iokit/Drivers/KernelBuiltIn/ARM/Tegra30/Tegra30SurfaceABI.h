/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_ABI_H
#define TEGRA30_SURFACE_ABI_H
#include "Tegra30DisplayABI.h"
namespace TegraDisplay {
enum { SurfaceSetTiledSelector=24,SurfaceIsTiledSelector=25,SurfaceSnapshotSelector=0x100,
       SurfaceSnapshotEntries=32 };
// Root-only, read-only diagnostics. No task, virtual or physical addresses.
struct SurfaceSnapshotEntry {
    uint32_t id,width,height,bytes,clientBytes,mirrorBytes,references,gpuUses,
        clientUses,cpuReaders,cpuWriters,rootMappings,quarantined;
};
struct SurfaceSnapshot {
    uint32_t version,count,heapBytes,budgetBytes;
    // Scalar input selects a registry slot, in multiples of32. Zero IDs are
    // empty slots. Each page is coherent under the registry lock and fits the
    // native IOKit in-band reply limit; separate pages may observe new work.
    SurfaceSnapshotEntry entries[SurfaceSnapshotEntries];
};
// Serialized by surfaceState.lock. Each root connection owns its votes;
// closing it removes only those votes, preserving other clients' uses.
inline bool updateSurfaceUse(uint32_t &total,uint32_t &owned,unsigned action,uint32_t kernelUses=0) {
    if(owned>total || kernelUses>0xffffffffU-total)return false;
    if(action==17) {
        if(total==0xffffffffU-kernelUses)return false;
        ++total;++owned;
    } else if(action==18) {
        if(!owned)return false;
        --total;--owned;
    } else if(action==1) { total-=owned;owned=0; }
    else return false;
    return true;
}
// Current ARMv7 IOSurfaceClient's 0x548-byte result, after its 8-byte header.
// Task mapping and ownership remain the caller's responsibility.
inline bool encodeSurfaceInfo(uint32_t *out,const Geometry &g,uint32_t id,
                              uint32_t pixels,uint32_t control,uint32_t seed) {
    if(!out || !surfaceLayout(g) || !id || !pixels || !control ||
       (control&4095) ||
       (uint64_t)pixels+g.bytes>0x40000000ULL ||
       (uint64_t)control+4096>0x40000000ULL)return false;
    for(unsigned i=0;i<SurfaceInfoBytes/4;++i)out[i]=0;
    out[0]=pixels;out[2]=control;out[4]=id;out[5]=g.bytes;
    out[6]=g.width;out[7]=g.height;out[8]=g.row;out[10]=g.format;
    out[14]=0x01010000U|g.elementBytes;out[15]=1;out[16]=seed;
    return true;
}
}
#endif
