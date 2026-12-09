/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_IOVA_H
#define TEGRA30_IOVA_H
#include <stdint.h>
#include "Tegra30SMMUDomain.h"
namespace TegraIOVA {
enum { Slots=64, PageBytes=4096, AddressBytes=Tegra30SMMU::AddressBytes };
// One allocator per NV/NV2 domain, serialized by its provider. Page zero is
// permanently excluded. Owner is a stable kernel pin token, never a task VA.
// Do not release a range until exact unmap and DMA drain/reset are proven.
class Space {
    struct Range { uint32_t start,bytes;const void *owner; };
    Range ranges[Slots];
    Space(const Space &);Space &operator=(const Space &);
public:
    Space();
    bool reserve(uint32_t bytes,const void *owner,uint32_t &iova);
    bool release(uint32_t iova,const void *owner);
};
}
#endif
