/* SPDX-License-Identifier: BSD-2-Clause
 * PL310 register protocol, independent of virtual address translation.
 * Register definitions: ARM DDI0246, Tegra30 TRM; Tegra timing values are
 * also published in NVIDIA's arch/arm/mach-tegra/common.c.
 */
#ifndef TEGRA30_L2_H
#define TEGRA30_L2_H
#include <stdint.h>
enum { TegraL2Clean=0, TegraL2Flush=1, TegraL2Invalidate=2 };
// Whole-way maintenance has a local CPU boundary, not an SMP rendezvous.
// A range request must not maintain unrelated shared lines on another CPU.
static inline int tegra_l2_bulk_allowed(uint64_t bytes,unsigned operation,uint32_t capacity,unsigned cpus) {
    return cpus==1 && capacity && bytes>=capacity && operation<=TegraL2Flush;
}
#ifdef __cplusplus
extern "C" {
#endif
/* Only for wired kernel-owned DMA buffers, before splitting physical pages. */
int tegra30_cache_flush_buffer(uint32_t bytes);
#ifdef __cplusplus
}
#endif
typedef struct {
    void *context;
    uint32_t (*read)(void *,unsigned);
    void (*write)(void *,unsigned,uint32_t);
    void (*barrier)(void *);
    uint32_t ways,bytes;
} TegraL2;
static inline int tegra_l2_poll(TegraL2 *c,unsigned offset,uint32_t mask) {
    unsigned budget=100000;
    while(c->read(c->context,offset)&mask)if(!--budget)return 0;
    return 1;
}
static inline int tegra_l2_sync(TegraL2 *c) {
    c->write(c->context,0x730,0);
    if(!tegra_l2_poll(c,0x730,1))return 0;
    c->barrier(c->context);return 1;
}
static inline int tegra_l2_initialize(TegraL2 *c) {
    const uint32_t id=c->read(c->context,0);
    const uint32_t revision=id&63U;
    // r3p1/r3p2 use atomic PA operations and do not require the earlier
    // clean/invalidate or cache-sync erratum workarounds. Unknown silicon
    // remains disabled instead of guessing a maintenance protocol.
    if((id&0xff0003c0U)!=0x410000c0U || revision<6 || revision>8 ||
       (c->read(c->context,0x100)&1))return 0;
    uint32_t aux=c->read(c->context,0x104);
    const uint32_t type=c->read(c->context,4);
    aux=(aux&0x8200c3feU)|((type&0x700U)<<9)|0x7c400001U;
    const unsigned ways=(aux&(1U<<16))?16:8,waySize=(aux>>17)&7U;
    if(waySize<1 || waySize>5)return 0;
    c->ways=(1U<<ways)-1;c->bytes=ways*(8192U<<waySize);
    // Conservative G-cluster latency also covers the faster T33 bins.
    // No CPU, memory clock or voltage is changed here.
    c->write(c->context,0x108,0x442);
    c->write(c->context,0x10c,0x552);
    // Prefetch control aliases AUX[29:28]; configure the offset before
    // publishing AUX so that it cannot clear the prefetch enable bits.
    c->write(c->context,0xf60,7);c->write(c->context,0xf80,3);
    c->write(c->context,0x104,aux);
    if(c->read(c->context,0x104)!=aux)return 0;
    for(unsigned cpu=0;cpu<8;++cpu) {
        c->write(c->context,0x900+cpu*8,0);
        c->write(c->context,0x904+cpu*8,0);
    }
    c->barrier(c->context);
    c->write(c->context,0x77c,c->ways);
    if(!tegra_l2_poll(c,0x77c,c->ways) || !tegra_l2_sync(c))return 0;
    c->write(c->context,0x100,1);c->barrier(c->context);
    return (c->read(c->context,0x100)&1)!=0;
}
static inline int tegra_l2_all(TegraL2 *c,unsigned operation) {
    // Never invalidate all ways while enabled: other cores may own dirty
    // lines. A shared-cache flush preserves their data.
    const unsigned reg=operation==TegraL2Clean?0x7bc:0x7fc;
    c->barrier(c->context);c->write(c->context,reg,c->ways);
    return tegra_l2_poll(c,reg,c->ways) && tegra_l2_sync(c);
}
static inline int tegra_l2_physical(TegraL2 *c,uint32_t address,uint32_t bytes,unsigned operation) {
    if(!bytes)return 1;
    const uint64_t end=(uint64_t)address+bytes;
    if(end>0x100000000ULL || operation>TegraL2Invalidate)return 0;
    uint64_t line=address&~31U;
    c->barrier(c->context);
    for(;line<end;line+=32) {
        unsigned reg=operation==TegraL2Clean?0x7b0:operation==TegraL2Flush?0x7f0:0x770;
        // Partial invalidation must preserve adjacent bytes in a dirty line.
        if(operation==TegraL2Invalidate && (line<address || line+32>end))reg=0x7f0;
        c->write(c->context,reg,(uint32_t)line);
    }
    return tegra_l2_sync(c);
}
#endif
