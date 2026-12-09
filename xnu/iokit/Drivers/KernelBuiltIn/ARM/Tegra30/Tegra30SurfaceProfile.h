/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_SURFACE_PROFILE_H
#define TEGRA30_SURFACE_PROFILE_H
#include <stdint.h>
namespace TegraSurfaceProfile {
enum Operation { Allocate,Wrap,Refresh,PublishCPU,PrepareGPU,PublishGPU,Drop,UserCall,Operations };
void initialize();
class Scope {
    uint64_t began;
    uint32_t operation,id,bytes,flags;
    Scope(const Scope &);Scope &operator=(const Scope &);
public:
    Scope(Operation op,uint32_t identity,uint32_t length,uint32_t attributes=0);
    ~Scope();
    void describe(uint32_t identity,uint32_t length,uint32_t attributes) {id=identity;bytes=length;flags=attributes;}
};
}
#endif
