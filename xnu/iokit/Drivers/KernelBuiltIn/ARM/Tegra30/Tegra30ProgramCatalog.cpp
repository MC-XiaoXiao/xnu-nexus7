/* SPDX-License-Identifier: BSD-2-Clause */
#include "Tegra30ProgramCatalog.h"
#include <IOKit/IOLib.h>
namespace TegraRender {
class ProgramCatalog::Entry {
public:
    ProgramInput input;uint64_t id;Entry *next;
    Entry():id(0),next(0){}
    static void *operator new(size_t bytes) throw(){return IOMalloc(bytes);}
    static void operator delete(void *p){if(p)IOFree(p,sizeof(Entry));}
};
ProgramCatalog::~ProgramCatalog(){while(entries){Entry *next=entries->next;delete entries;entries=next;}}
uint32_t ProgramCatalog::insert(uint32_t session,const void *data,size_t bytes,IOMemoryDescriptor *descriptor,
                               ProgramCodeReceipt &reply) {
    if(!session || (owner && session!=owner))return BadArgument;
    if(count==ProgramCatalogLimit)return NoMemory;
    Entry *entry=new Entry;if(!entry)return NoMemory;
    const uint32_t result=entry->input.acquire(data,bytes,descriptor);
    if(result!=Success){delete entry;return result;}
    owner=session;entry->id=(uint64_t(owner)<<32)|(++count);entry->next=entries;entries=entry;
    const ProgramCodeReceipt accepted={Version,0,entry->id};reply=accepted;return Success;
}
const ProgramInput *ProgramCatalog::find(uint64_t id) const {
    if(!owner || uint32_t(id>>32)!=owner || !uint32_t(id))return 0;
    for(const Entry *entry=entries;entry;entry=entry->next)if(entry->id==id)return &entry->input;
    return 0;
}
}
