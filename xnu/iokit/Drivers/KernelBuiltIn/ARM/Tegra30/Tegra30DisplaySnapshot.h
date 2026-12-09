/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_DISPLAY_SNAPSHOT_H
#define TEGRA30_DISPLAY_SNAPSHOT_H
#include "Tegra30GraphicsImports.h"
#include "Tegra30Host1x.h"
#include "Tegra30RenderABI.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
namespace TegraDisplaySnapshot {
// Provider/session lock serialized. Every DMA pin belongs to Imports, so a
// failed completion keeps the source, target and vertices independently alive.
class Copy {
    IOBufferMemoryDescriptor *vertices;
    uint32_t fence;
    bool active;
    Copy(const Copy &);Copy &operator=(const Copy &);
public:
    Copy():vertices(0),fence(0),active(false){}
    ~Copy(){if(vertices)vertices->release();}
    uint32_t begin(TegraGraphicsImports::Imports &,TegraHost1x::Channel &,
        Tegra30SMMU::Domain &,const Tegra30MC::Operations &,uint32_t source,
        IOMemoryDescriptor *expected,IOBufferMemoryDescriptor *target,const TegraDisplay::Geometry &);
    uint32_t poll(TegraGraphicsImports::Imports &,TegraHost1x::Channel &,
        const Tegra30MC::Operations &,uint32_t &completed);
    bool busy() const {return active;}
};
}
#endif
