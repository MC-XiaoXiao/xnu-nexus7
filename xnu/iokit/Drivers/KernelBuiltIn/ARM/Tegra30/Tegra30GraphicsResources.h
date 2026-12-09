/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GRAPHICS_RESOURCES_H
#define TEGRA30_GRAPHICS_RESOURCES_H
#include <stdint.h>
#include "Tegra30GR3D.h"
namespace TegraGR3D {struct ProgramQuad;struct ProgramCommandInfo;}
namespace TegraGR3D {struct ProgramBatchItem;struct ProgramBatchInfo;}
namespace TegraGPUProgram {class PreparedUpload;}
namespace TegraGraphicsResources {
enum Role { Target=1, Texture=2, Vertex=4,Depth=8,Stencil=16 };
enum { MaxResources=64 };
// backing is the provider-owned pin object, retained through retirement.
struct Resource { uint32_t dma,bytes,roles; const void *backing; bool live; };
// Calls require the provider lock. A single in-flight job freezes registration
// and removal. retire() may only follow Channel::poll Success or proven reset;
// a timeout or failed launch never authorizes retirement. No user entry point
// accepts a backing token or registers arbitrary DMA addresses.
class Table {
    Resource resources[MaxResources];
    bool leased;
    Table(const Table &); Table &operator=(const Table &);
    static bool range(const Resource &,uint32_t,uint32_t);
    bool validateProgramResources(const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &) const;
public:
    Table();
    bool add(uint32_t dma,uint32_t bytes,uint32_t roles,const void *pinnedBacking);
    bool remove(uint32_t dma,const void *pinnedBacking);
    bool beginCopy(const TegraGR3D::CopyQuad &);
    bool beginSourceOver(const TegraGR3D::SourceOverQuad &);
    bool validateProgram(const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &,
                         const TegraGPUProgram::PreparedUpload *compiled=0) const;
    bool beginProgram(const TegraGR3D::ProgramQuad &,const TegraGR3D::ProgramCommandInfo &,
                      const TegraGPUProgram::PreparedUpload *compiled=0);
    bool beginProgramBatch(const TegraGR3D::ProgramBatchItem *,uint32_t,
                           const TegraGR3D::ProgramBatchInfo &);
    void retire();
    bool contains(uint32_t,uint32_t,uint32_t) const;
    bool validateCopy(const TegraGR3D::CopyQuad &) const;
    bool validateSourceOver(const TegraGR3D::SourceOverQuad &) const;
};
}
#endif
