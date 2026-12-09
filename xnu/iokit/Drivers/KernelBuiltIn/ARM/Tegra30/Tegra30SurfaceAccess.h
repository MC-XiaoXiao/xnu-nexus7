/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_ACCESS_H
#define TEGRA30_SURFACE_ACCESS_H
#include <stdint.h>
#include <string.h>
#include "Tegra30DisplayABI.h"
namespace TegraDisplay {
// Protected by SurfaceState.lock. A task must have successfully created or
// looked up an IOSurface before a GPU context may import its ID. Each client
// mapping contributes one reference; closing one client cannot revoke another.
class SurfaceAccess {
    // Reserve bounded authorization records for producer/render-server and
    // transfer consumers without reducing the global surface slot limit.
    enum { Capacity=TegraDisplay::MaxSurfaces*4 };
    struct Entry { uintptr_t task; uint32_t id,references; } entries[Capacity];
public:
    void initialize(){memset(entries,0,sizeof(entries));}
    bool grant(uintptr_t task,uint32_t id) {
        if(!task || !id)return false;
        unsigned empty=Capacity;
        for(unsigned i=0;i<Capacity;++i) {
            Entry &e=entries[i];
            if(e.task==task && e.id==id) {
                if(e.references==0xffffffffU)return false;
                ++e.references;return true;
            }
            if(!e.references && empty==Capacity)empty=i;
        }
        if(empty==Capacity)return false;
        Entry e={task,id,1};entries[empty]=e;return true;
    }
    bool allows(uintptr_t task,uint32_t id) const {
        if(!task || !id)return false;
        for(unsigned i=0;i<Capacity;++i)
            if(entries[i].task==task && entries[i].id==id && entries[i].references)return true;
        return false;
    }
    void revoke(uintptr_t task,uint32_t id) {
        for(unsigned i=0;i<Capacity;++i)if(entries[i].task==task && entries[i].id==id && entries[i].references) {
            if(!--entries[i].references)memset(&entries[i],0,sizeof(Entry));return;
        }
    }
};
}
#endif
