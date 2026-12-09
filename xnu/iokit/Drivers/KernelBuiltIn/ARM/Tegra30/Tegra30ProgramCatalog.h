/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_CATALOG_H
#define TEGRA30_PROGRAM_CATALOG_H
#include "Tegra30ProgramInput.h"
namespace TegraRender {
enum { RegisterProgramSelector=0x10d,EnqueueRegisteredBatchSelector=0x10e,ProgramCatalogLimit=16 };
struct ProgramCodeReceipt {uint32_t version,reserved;uint64_t code;};
// Session-scoped CPU-only immutable code. Accepted draws own generated words
// independently, so closing this catalog never releases outstanding GPU pins.
class ProgramCatalog {
    class Entry;
    Entry *entries;
    uint32_t owner,count;
    ProgramCatalog(const ProgramCatalog &);ProgramCatalog &operator=(const ProgramCatalog &);
public:
    ProgramCatalog():entries(0),owner(0),count(0){}
    ~ProgramCatalog();
    uint32_t insert(uint32_t,const void *,size_t,IOMemoryDescriptor *,ProgramCodeReceipt &);
    const ProgramInput *find(uint64_t) const;
    unsigned size() const {return count;}
};
}
#endif
