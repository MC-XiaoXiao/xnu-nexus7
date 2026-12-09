/* SPDX-License-Identifier: BSD-2-Clause
 * Cortex-A9 r2p9 stability controls, ARM UAN 0007D. Run on every CPU before
 * enabling its cache/coherency, including CPUs restarted after power-down.
 * Leaf with no stack or data references: preserves r0 and r4-r11.
 */
#include <arm/asm_help.h>

EnterARM(tegra30_cpu_early_init)
    mrc     p15, 0, r1, c0, c0, 0
    lsr     r2, r1, #24
    cmp     r2, #0x41
    bxne    lr
    ubfx    r2, r1, #4, #12
    movw    r3, #0xc09
    cmp     r2, r3
    bxne    lr

    /* 751473: automatic L1/L2 data prefetch can deadlock coherent r0-r2
     * systems. Clear inherited enables before cache/coherency activation;
     * this control does not require access to the Secure diagnostic bank. */
    ubfx    r2, r1, #20, #4
    cmp     r2, #3
    bhs     1f
    mrc     p15, 0, r3, c1, c0, 1
    bic     r3, r3, #6
    mcr     p15, 0, r3, c1, c0, 1
    dsb     sy
    isb     sy
1:
    /* Diagnostic writes are Secure-only. Match the NVIDIA/Linux DBGDSCR
     * check; a Non-secure loader must supply these controls in firmware. */
    mrc     p14, 0, r2, c0, c1, 0
    tst     r2, #(1 << 18)
    bxne    lr

    ubfx    r2, r1, #20, #4
    mrc     p15, 0, r3, c15, c0, 1
    /* 794072: DMB polling must not starve another CPU's CP15 broadcast. */
    orr     r3, r3, #(1 << 4)
    /* 743622: disable faulty store-buffer fast lookup on r2. */
    cmp     r2, #2
    orreq   r3, r3, #(1 << 6)
    /* 751472: interrupted instruction-cache broadcast, before r3. */
    cmp     r2, #3
    orrlo   r3, r3, #(1 << 11)
    /* 845369: disable write-allocate wait mode. Also covers 761320's
     * direct-eviction deadlock when at least three coherent agents run. */
    orr     r3, r3, #(1 << 22)
    mcr     p15, 0, r3, c15, c0, 1
    isb     sy
    bx      lr
