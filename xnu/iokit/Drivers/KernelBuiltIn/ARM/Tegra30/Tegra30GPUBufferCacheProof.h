/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_GPU_BUFFER_CACHE_PROOF_H
#define TEGRA30_GPU_BUFFER_CACHE_PROOF_H
#include <stdint.h>
namespace TegraGPUBufferCacheProof {
enum { Copyback=2,WriteCombined=6,TypeMask=(7U<<6)|0xcU,Shared=1U<<10 };
// pmap's physical policy describes TEX/C/B. Existing mappings preserve their
// shareability bit during a cache-type change. Require the two real CPU
// aliases to agree, rather than assuming the template's S bit describes them.
inline bool aliases(uint32_t physical,unsigned mode,unsigned expected,uint32_t cpu,uint32_t linear) {
    if((physical&4095U) || mode!=expected || (expected!=Copyback && expected!=WriteCombined))return false;
    const uint32_t type=expected==Copyback?0x144U:0x100U;
    return (cpu&2U) && (linear&2U) && (cpu&0xfffff000U)==physical &&
        (linear&0xfffff000U)==physical && (cpu&TypeMask)==type && (linear&TypeMask)==type &&
        !((cpu^linear)&Shared) && (expected!=Copyback || (cpu&Shared));
}
}
#endif
