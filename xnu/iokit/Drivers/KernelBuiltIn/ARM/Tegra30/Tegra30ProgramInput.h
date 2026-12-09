/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_PROGRAM_INPUT_H
#define TEGRA30_PROGRAM_INPUT_H
#include "Tegra30RenderProgram.h"
class IOMemoryDescriptor;
namespace TegraRender {
// Actual XNU OOL input has descriptor length and zero inline byte count. Its
// inline pointer may be nonnull despite that zero count. Mixed data is invalid.
// Accept legacy, raster and depth-range packet lengths. Copy a shorter
// packet into zeroed owned storage and reject flags whose tail is absent.
bool programInputShape(const void *,size_t,IOMemoryDescriptor *);
class ProgramInput {
    class CompiledUpload;
    class Snapshot;
    Snapshot *storage;
    CompiledUpload *compiled;
    TegraGPUProgram::Layout validatedLayout;
    bool acquired;
    friend class Queue;
    friend class ProgramBatchInput;
    friend class ProgramPending;
    ProgramInput(const ProgramInput &);ProgramInput &operator=(const ProgramInput &);
    const TegraGPUProgram::PreparedUpload *prepared() const;
public:
    ProgramInput():storage(0),compiled(0),validatedLayout(),acquired(false){}
    ~ProgramInput();
    // One bounded copy into kernel-owned storage, then validation. Descriptor
    // prepare/complete is balanced before submit; never retain user pointers.
    uint32_t acquire(const void *,size_t,IOMemoryDescriptor *,const ProgramInput *const *codeHints=0,unsigned hintCount=0);
    // Code comes exclusively from a validated, immutable entry. The wire's
    // inline stage bytes have no authority in this explicit catalog path.
    uint32_t acquireRegistered(const void *,size_t,const ProgramInput &);
    const ProgramFrame *get() const;
    bool reusedUpload() const;
    // Only after submit has copied all active bytes into owned DMA storage.
    // The provider serializes this scratch buffer with graphicsSessionLock.
    void recycle(){acquired=false;}
    // Transfer an accepted immutable snapshot without allocating/copying it.
    void swap(ProgramInput &other) {
        Snapshot *s=storage;storage=other.storage;other.storage=s;
        CompiledUpload *c=compiled;compiled=other.compiled;other.compiled=c;
        TegraGPUProgram::Layout l=validatedLayout;validatedLayout=other.validatedLayout;other.validatedLayout=l;
        bool a=acquired;acquired=other.acquired;other.acquired=a;
    }
};
}
#endif
