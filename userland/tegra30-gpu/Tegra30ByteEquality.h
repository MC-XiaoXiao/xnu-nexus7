/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef TEGRA30_BYTE_EQUALITY_H
#define TEGRA30_BYTE_EQUALITY_H
#ifdef KERNEL
#error This SIMD comparison is only for userland.
#endif
/* Exact equality of the entire readable range, including unaligned tails.
 * No hash, pointer identity, persistent state, or read beyond bytes is used.
 * The caller supplies stable storage, just as for memcmp. */
static inline int tegraBytesEqual(const void *left,const void *right,__SIZE_TYPE__ bytes) {
    const unsigned char *a=(const unsigned char *)left,*b=(const unsigned char *)right;
#if defined(__arm__) && defined(__ARM_NEON__)
    if(bytes>=32) {
        __SIZE_TYPE__ blocks=bytes/32;
        unsigned any;
        /* Only caller-saved SIMD registers; byte loads need no alignment.
         * Keep reduction in SIMD until all complete blocks are compared. */
        __asm__("veor q0, q0, q0\n\t"
                "1:\n\t"
                "vld1.8 {d2-d3}, [%1]!\n\t"
                "vld1.8 {d4-d5}, [%2]!\n\t"
                "veor q1, q1, q2\n\t"
                "vorr q0, q0, q1\n\t"
                "vld1.8 {d2-d3}, [%1]!\n\t"
                "vld1.8 {d4-d5}, [%2]!\n\t"
                "veor q1, q1, q2\n\t"
                "vorr q0, q0, q1\n\t"
                "subs %3, %3, #1\n\t"
                "bne 1b\n\t"
                "vpmax.u32 d0, d0, d1\n\t"
                "vpmax.u32 d0, d0, d0\n\t"
                "vmov %0, s0"
                : "=r"(any), "+&r"(a), "+&r"(b), "+&r"(blocks)
                : : "d0", "d1", "d2", "d3", "d4", "d5", "cc", "memory");
        if(any)return 0;
        bytes%=32;
    }
#endif
    while(bytes>=4) {
        unsigned x,y;
        __builtin_memcpy(&x,a,4);__builtin_memcpy(&y,b,4);
        if(x!=y)return 0;
        a+=4;b+=4;bytes-=4;
    }
    while(bytes--)if(*a++!=*b++)return 0;
    return 1;
}
#endif
