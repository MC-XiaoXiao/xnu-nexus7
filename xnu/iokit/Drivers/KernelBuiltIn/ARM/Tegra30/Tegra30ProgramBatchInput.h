/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_BATCH_INPUT_H
#define TEGRA30_PROGRAM_BATCH_INPUT_H
#include "Tegra30ProgramInput.h"
namespace TegraRender {
class ProgramCatalog;
bool programBatchInputShape(const void *,size_t,IOMemoryDescriptor *,bool catalog=false);
class ProgramBatchInput {
    friend class ProgramPending;
    ProgramInput *item(uint32_t);
    class Storage;
    Storage *storage;
    void *wire;
    size_t wireCapacity;
    uint32_t count;
    bool acquired;
    uint64_t (*timeSource)();
    ProgramBatchInput(const ProgramBatchInput &);ProgramBatchInput &operator=(const ProgramBatchInput &);
public:
    struct Timings {uint64_t allocation,prepare,copy,complete,decode,bytes;};
private:
    Timings timings;
public:
    ProgramBatchInput():storage(0),wire(0),wireCapacity(0),count(0),acquired(false),timeSource(0) {
        timings.allocation=timings.prepare=timings.copy=timings.complete=timings.decode=timings.bytes=0;
    }
    ~ProgramBatchInput();
    uint32_t acquire(const void *,size_t,IOMemoryDescriptor *,const ProgramCatalog *catalog=0);
    const ProgramInput *const *items() const;
    uint32_t size() const {return acquired?count:0;}
    void setTimeSource(uint64_t (*source)()){timeSource=source;}
    const Timings &getTimings() const {return timings;}
    void recycle(){acquired=false;count=0;}
};
}
#endif
