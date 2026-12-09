/*
 * Tegra30 LP1 IRAM suspend/resume, adapted to the XNU ARM context ABI.
 * Register ordering derived from NVIDIA arch/arm/mach-tegra/sleep-t3.S,
 * commit 52c836f6a145e3147df3fad237354906f89dc406 (Grouper cm-11.0).
 * Copyright (c) 2010-2012, NVIDIA Corporation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details. You should have received a copy of the GNU General Public
 * License along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 * There are no stack accesses, DRAM literals or external calls in the copied
 * IRAM interval. All polls are bounded. Unconfirmed DDR recovery resets the
 * SoC here instead of returning to an inaccessible kernel stack.
 */
#include "tegra30_lp1.h"
.syntax unified
.arm
.text
.align 5
.macro address reg, value
    movw \reg, #((\value)&0xffff)
    movt \reg, #(((\value)>>16)&0xffff)
.endm
.macro save_cp offset, op1, crn, crm, op2
    mrc p15, \op1, r1, \crn, \crm, \op2
    str r1, [r0, #\offset]
.endm
.macro load_cp offset, op1, crn, crm, op2
    ldr r1, [r4, #\offset]
    mcr p15, \op1, r1, \crn, \crm, \op2
.endm
.macro save_mode mode, offset
    cps #\mode
    add r1, r4, #\offset
    stmia r1, {sp,lr}
    mrs r2, spsr
    str r2, [r1, #8]
.endm
.macro restore_mode mode, offset
    cps #\mode
    add r1, r4, #\offset
    ldmia r1, {sp,lr}
    ldr r2, [r1, #8]
    msr spsr_cxsf, r2
.endm
.globl _tegra30_lp1_context_enter
_tegra30_lp1_context_enter:
    stmia r0, {r4-r11}
    str sp, [r0, #LP1_SP]
    str lr, [r0, #LP1_LR]
    str r1, [r0, #LP1_TEMP_TTB]
    str r2, [r0, #LP1_ENTRY_PA]
    str r0, [r0, #LP1_CONTEXT_VA]
    mrs r1, cpsr
    str r1, [r0, #LP1_CPSR]
    cpsid aif
    mrs r1, spsr
    str r1, [r0, #204]
    ldr r1, =_tegra30_lp1_context_return
    str r1, [r0, #LP1_RETURN_VA]
    save_cp LP1_SCTLR, 0, c1, c0, 0
    save_cp LP1_ACTLR, 0, c1, c0, 1
    save_cp LP1_TTBR0, 0, c2, c0, 0
    save_cp LP1_TTBR1, 0, c2, c0, 1
    save_cp LP1_TTBCR, 0, c2, c0, 2
    save_cp LP1_DACR, 0, c3, c0, 0
    save_cp LP1_CONTEXT, 0, c13, c0, 1
    save_cp LP1_VBAR, 0, c12, c0, 0
    save_cp LP1_CPACR, 0, c1, c0, 2
    save_cp LP1_TPIDRPRW, 0, c13, c0, 4
    save_cp LP1_TPIDRURO, 0, c13, c0, 3
    save_cp LP1_TPIDRURW, 0, c13, c0, 2
    save_cp LP1_CSSELR, 2, c0, c0, 0
    save_cp LP1_DIAG, 0, c15, c0, 1
    mov r4, r0
    save_mode 0x12, 128
    save_mode 0x17, 140
    save_mode 0x1b, 152
    cps #0x1f
    add r1, r4, #164
    stmia r1, {sp,lr}
    cps #0x11
    add r0, r4, #172
    stmia r0, {r8-r14}
    mrs r1, spsr
    str r1, [r4, #200]
    ldr r1, [r4, #LP1_CPSR]
    orr r1, r1, #0x140
    msr cpsr_c, r1
    // No DRAM writes follow the inner-cache clean.
    ldr r12, =_arm_dcache_wbinv_all
    blx r12
    ldr r1, [r4, #LP1_SCTLR]
    bic r1, r1, #4
    mcr p15, 0, r1, c1, c0, 0
    dsb sy
    isb sy
    ldr r1, [r4, #LP1_TEMP_TTB]
    mcr p15, 0, r1, c2, c0, 0
    mcr p15, 0, r1, c2, c0, 1
    mov r1, #0
    mcr p15, 0, r1, c2, c0, 2
    mcr p15, 0, r1, c8, c7, 0
    dsb sy
    isb sy
    ldr r2, [r4, #LP1_ENTRY_PA]
    bx r2

.globl _tegra30_lp1_context_return
_tegra30_lp1_context_return:
    // r4 is now the original virtual context address, still in mapped IRAM.
    load_cp LP1_TTBR1, 0, c2, c0, 1
    load_cp LP1_TTBCR, 0, c2, c0, 2
    isb sy
    load_cp LP1_TTBR0, 0, c2, c0, 0
    load_cp LP1_CONTEXT, 0, c13, c0, 1
    mov r1, #0
    mcr p15, 0, r1, c8, c7, 0
    dsb sy
    isb sy
    ldr r1, [r4, #204]
    msr spsr_cxsf, r1
    ldr sp, [r4, #LP1_SP]
    ldr lr, [r4, #LP1_LR]
    ldr r1, [r4, #LP1_CPSR]
    msr cpsr_cxsf, r1
    mov r12, r4
    ldr r0, [r12, #LP1_RESULT]
    ldmia r12, {r4-r11}
    bx lr
.ltorg

// Only this position-independent interval is copied to LP1_IRAM.
.align 5
.globl _tegra30_lp1_iram_start
_tegra30_lp1_iram_start:
    b Lresume

// Poll a masked register using r1-r3 as scratch. The deadline is also bounded
// if the TIMERUS clock is lost. No failure path touches the SDRAM stack.
.macro poll base, offset, mask, expected, failure
    address r2, \mask
    movw r3, #0xffff
1:  ldr r1, [\base, #\offset]
    and r1, r1, r2
    cmp r1, #\expected
    beq 2f
    subs r3, r3, #1
    bne 1b
    b \failure
2:
.endm
.macro delay_us value
    ldr r1, [r7]
    movw r3, #0xffff
1:  ldr r2, [r7]
    sub r2, r2, r1
    cmp r2, #\value
    bhs 2f
    subs r3, r3, #1
    bne 1b
    b Lfatal
2:
.endm
.macro timing_update failure
    mov r1, #1
    str r1, [r0, #0x28]
    poll r0, 0x2b4, (1<<23), 0, \failure
.endm
.macro pll_disable offset
    ldr r1, [r5, #\offset]
    bic r1, r1, #(1<<30)
    str r1, [r5, #\offset]
.endm
.macro pll_restore base, misc, saved
    ldr r1, [r4, #(\saved+4)]
    orr r1, r1, #(1<<18)
    str r1, [r5, #\misc]
    ldr r1, [r4, #\saved]
    str r1, [r5, #\base]
    tst r1, #(1<<30)
    beq 3f
    poll r5, \base, (1<<27), (1<<27), Lfatal
3:
.endm
.globl _tegra30_lp1_iram_entry
_tegra30_lp1_iram_entry:
    // Identity-mapped IRAM. Disable MMU and instruction cache before DDR-off.
    mrc p15, 0, r1, c1, c0, 0
    bic r1, r1, #(1<<12)
    bic r1, r1, #5
    dsb sy
    mcr p15, 0, r1, c1, c0, 0
    isb sy
    address r4, LP1_DATA
    address r5, 0x60006000
    address r6, 0x60007000
    address r7, 0x60005010
    // Flush the external PL310, which is not an inner-cache CP15 level.
    address r0, 0x50043000
    ldr r1, [r4, #LP1_L2_CTRL]
    tst r1, #1
    beq Louter_clean
    ldr r1, [r4, #LP1_L2_AUX]
    tst r1, #(1<<16)
    mov r1, #255
    movwne r1, #0xffff
    str r1, [r0, #0x7fc]
    poll r0, 0x7fc, 0xffff, 0, Lfatal
    mov r1, #0
    str r1, [r0, #0x730]
    poll r0, 0x730, 1, 0, Lfatal
    str r1, [r0, #0x100]
Louter_clean:
    dsb sy
    mrc p15, 0, r1, c1, c0, 1
    bic r1, r1, #0x41
    mcr p15, 0, r1, c1, c0, 1
    isb sy
    address r0, 0x50040000
    mov r1, #15
    str r1, [r0, #0xc]
    dsb sy
    // Prepare the retained EMC registers before stalling new requests.
    address r0, 0x7000f400
    mov r1, #0
    str r1, [r0, #0x2e0]
    str r1, [r0, #0x2a8]
    ldr r1, [r4, #LP1_EMC_CFG]
    bic r1, r1, #(1<<28)
    str r1, [r0, #0xc]
    timing_update Labort_early
    delay_us 5
    poll r0, 0x2ac, (1<<31), 0, Labort_early
    mov r1, #3
    str r1, [r0, #0x2b0]
    poll r0, 0x2b4, 4, 4, Labort_early
    mov r1, #1
    str r1, [r0, #0xe0]
    ldr r8, [r0, #0x10]
    tst r8, #1
    moveq r8, #0x100
    movne r8, #0x300
    movw r3, #0xffff
1:  ldr r1, [r0, #0x2b4]
    and r1, r1, r8
    cmp r1, r8
    beq Lselfrefresh
    subs r3, r3, #1
    bne 1b
    mvn r1, #6
    str r1, [r4, #LP1_RESULT]
    b Lrestore_ddr
Lselfrefresh:
    ldr r1, [r4, #LP1_PAD1]
    address r2, 0xf8f8ffff
    and r1, r1, r2
    str r1, [r0, #0x310]
    ldr r1, [r4, #LP1_PAD2]
    orr r1, r1, #7
    str r1, [r0, #0x314]
    timing_update Lrestore_ddr_failed
    address r9, 0x7000e400
    address r1, 0x8ec00000
    str r1, [r9, #0x1b8]
    // Move CPU and buses to OSC before disabling any PLLs they might use.
    mov r1, #(1<<28)
    str r1, [r5, #0x20]
    str r1, [r5, #0x28]
    mov r1, #0
    str r1, [r5, #0x24]
    str r1, [r5, #0x2c]
    ldr r1, [r4, #LP1_MSELECT]
    orr r1, r1, #(3<<30)
    str r1, [r5, #0x3b4]
    delay_us 2
    mov r1, #0
    str r1, [r5, #0x28]
    ldr r1, [r4, #LP1_PLL_OVERRIDE]
    bic r1, r1, #(1<<12)
    str r1, [r9, #0xf8]
    pll_disable 0xa0
    pll_disable 0xb0
    pll_disable 0x80
    pll_disable 0xe0
    // CPU0 power-gates on WFI; the RTC IRQ reaches the flow controller.
    ldr r1, [r4, #LP1_FLOW_CSR]
    bic r1, r1, #0xff0
    orr r1, r1, #0xc000
    orr r1, r1, #0x100
    orr r1, r1, #1
    str r1, [r6, #8]
    address r1, 0x80000500
    str r1, [r6]
    dsb sy
    isb sy
    wfi
    // An already pending wake may fall through without a reset. Recover by
    // exactly the same IRAM path as a real CPU power-loss resume.
    b Lresume

Lrestore_ddr_failed:
    mvn r1, #7
    str r1, [r4, #LP1_RESULT]
    b Lrestore_ddr
Labort_early:
    mvn r1, #5
    str r1, [r4, #LP1_RESULT]
    mov r1, #0
    str r1, [r0, #0x2b0]
    ldr r1, [r4, #LP1_ZCAL]
    str r1, [r0, #0x2e0]
    ldr r1, [r4, #LP1_AUTOCAL]
    str r1, [r0, #0x2a8]
    ldr r1, [r4, #LP1_EMC_CFG]
    str r1, [r0, #0xc]
    timing_update Lfatal
    b Lrestore_cpu

Lresume:
    cpsid aif
    address r4, LP1_DATA
    address r5, 0x60006000
    address r6, 0x60007000
    address r7, 0x60005010
    address r9, 0x7000e400
    mov r1, #(1<<28)
    str r1, [r5, #0x20]
    str r1, [r5, #0x28]
    mov r1, #0
    str r1, [r5, #0x24]
    str r1, [r5, #0x2c]
    ldr r1, [r4, #LP1_PLL_OVERRIDE]
    orr r1, r1, #(1<<12)
    str r1, [r9, #0xf8]
    pll_restore 0x90, 0x9c, LP1_PLLM
    pll_restore 0xa0, 0xac, LP1_PLLP
    pll_restore 0xb0, 0xbc, LP1_PLLA
    pll_restore 0x80, 0x8c, LP1_PLLC
    pll_restore 0xe0, 0xe4, LP1_PLLX
    delay_us 255
    ldr r1, [r4, #LP1_MSELECT]
    str r1, [r5, #0x3b4]
    ldr r1, [r4, #LP1_SCLK_DIV]
    str r1, [r5, #0x2c]
    ldr r1, [r4, #LP1_SCLK_BURST]
    str r1, [r5, #0x28]
    ldr r1, [r4, #LP1_CPU_DIV]
    str r1, [r5, #0x24]
    ldr r1, [r4, #LP1_CPU_BURST]
    str r1, [r5, #0x20]
Lrestore_ddr:
    address r9, 0x7000e400
    address r0, 0x7000f400
    ldr r1, [r4, #LP1_DPD]
    mvn r1, r1
    bic r1, r1, #(1<<31)
    orr r1, r1, #(1<<30)
    str r1, [r9, #0x1b8]
    ldr r1, [r4, #LP1_PAD1]
    str r1, [r0, #0x310]
    ldr r1, [r4, #LP1_PAD2]
    str r1, [r0, #0x314]
    ldr r1, [r4, #LP1_AUTOCAL]
    str r1, [r0, #0x2a8]
    ldr r1, [r0, #0x2bc]
    orr r1, r1, #(1<<30)
    str r1, [r0, #0x2bc]
    timing_update Lfatal
    ldr r1, [r0, #0x2a4]
    orr r1, r1, #(1<<31)
    str r1, [r0, #0x2a4]
    poll r0, 0x2ac, (1<<31), 0, Lfatal
    ldr r1, [r0, #0xc]
    bic r1, r1, #(1<<31)
    str r1, [r0, #0xc]
    mov r1, #0
    str r1, [r0, #0xe0]
    mov r1, #1
    str r1, [r0, #0xdc]
    str r1, [r0, #0xdc]
    str r1, [r0, #0x70]
    ldr r8, [r0, #0x10]
    tst r8, #1
    moveq r8, #0x100
    movne r8, #0x300
    movw r3, #0xffff
1:  ldr r1, [r0, #0x2b4]
    tst r1, r8
    beq Lddr_ready
    subs r3, r3, #1
    bne 1b
    b Lfatal
Lddr_ready:
    ldr r1, [r0, #0x104]
    and r1, r1, #3
    cmp r1, #2
    beq Llpddr2
    address r1, 0x80000011
    str r1, [r0, #0x2ec]
    delay_us 10
    tst r8, #0x200
    beq Lzcal_done
    address r1, 0x40000011
    str r1, [r0, #0x2ec]
    delay_us 10
    b Lzcal_done
Llpddr2:
    address r1, 0x800a00ab
    str r1, [r0, #0xe8]
    delay_us 1
    tst r8, #0x200
    beq Lzcal_done
    address r1, 0x400a00ab
    str r1, [r0, #0xe8]
    delay_us 1
Lzcal_done:
    mov r1, #0
    str r1, [r0, #0x2b0]
    ldr r1, [r4, #LP1_ZCAL]
    str r1, [r0, #0x2e0]
    ldr r1, [r4, #LP1_EMC_CFG]
    str r1, [r0, #0xc]
    timing_update Lfatal
    ldr r1, [r4, #LP1_PLL_OVERRIDE]
    str r1, [r9, #0xf8]
Lrestore_cpu:
    // SDRAM is now available. Restore L2 power/config before any cached access.
    address r9, 0x7000e400
    ldr r1, [r9, #0x38]
    tst r1, #0x20
    bne Ll2_powered
    poll r9, 0x30, 0x100, 0, Lfatal
    movw r1, #0x105
    str r1, [r9, #0x30]
    poll r9, 0x38, 0x20, 0x20, Lfatal
Ll2_powered:
    mov r1, #0x20
    str r1, [r9, #0x34]
    address r0, 0x50043000
    mov r1, #0
    str r1, [r0, #0x100]
    ldr r1, [r4, #LP1_L2_AUX]
    str r1, [r0, #0x104]
    ldr r1, [r4, #LP1_L2_TAG]
    str r1, [r0, #0x108]
    ldr r1, [r4, #LP1_L2_DATA]
    str r1, [r0, #0x10c]
    ldr r1, [r4, #LP1_L2_PREFETCH]
    str r1, [r0, #0xf60]
    ldr r1, [r4, #LP1_L2_POWER]
    str r1, [r0, #0xf80]
    ldr r1, [r4, #LP1_L2_FILTER0]
    str r1, [r0, #0xc00]
    ldr r1, [r4, #LP1_L2_FILTER1]
    str r1, [r0, #0xc04]
    ldr r1, [r4, #LP1_L2_AUX]
    tst r1, #(1<<16)
    mov r1, #255
    movwne r1, #0xffff
    str r1, [r0, #0x77c]
    poll r0, 0x77c, 0xffff, 0, Lfatal
    mov r1, #0
    str r1, [r0, #0x730]
    poll r0, 0x730, 1, 0, Lfatal
    ldr r1, [r4, #LP1_L2_CTRL]
    str r1, [r0, #0x100]
    address r0, 0x50040000
    movw r1, #0xffff
    str r1, [r0, #0xc]
    ldr r1, [r4, #LP1_SCU_FILTER0]
    str r1, [r0, #0x40]
    ldr r1, [r4, #LP1_SCU_FILTER1]
    str r1, [r0, #0x44]
    ldr r1, [r4, #LP1_SCU_ACCESS]
    str r1, [r0, #0x50]
    ldr r1, [r4, #LP1_SCU_NSACCESS]
    str r1, [r0, #0x54]
    ldr r1, [r4, #LP1_SCU_CTRL]
#if TEGRA30_CPU_ERRATA
    /* A9 764369's RAZ diagnostic bit is not in the saved SCU registers. */
    ldr r2, [r0, #0x30]
    orr r2, r2, #1
    str r2, [r0, #0x30]
#endif
    str r1, [r0]
    dsb sy
    // A power-gated CPU cannot rely on retained/valid L1 tags. Invalidate its
    // data cache by set/way without calling any DRAM-resident routine.
    mov r1, #0
    mcr p15, 2, r1, c0, c0, 0
    isb sy
    mrc p15, 1, r1, c0, c0, 0
    and r2, r1, #7
    add r2, r2, #4
    ubfx r8, r1, #3, #10
    clz r9, r8
    ubfx r10, r1, #13, #15
1:  mov r11, r10
2:  lsl r1, r8, r9
    orr r1, r1, r11, lsl r2
    mcr p15, 0, r1, c7, c6, 2
    subs r11, r11, #1
    bge 2b
    subs r8, r8, #1
    bge 1b
    dsb sy
    restore_mode 0x12, 128
    restore_mode 0x17, 140
    restore_mode 0x1b, 152
    cps #0x1f
    add r1, r4, #164
    ldmia r1, {sp,lr}
    cps #0x11
    add r0, r4, #172
    ldmia r0, {r8-r14}
    ldr r1, [r4, #200]
    msr spsr_cxsf, r1
    ldr r1, [r4, #LP1_CPSR]
    orr r1, r1, #0x140
    msr cpsr_c, r1
    load_cp LP1_DIAG, 0, c15, c0, 1
    load_cp LP1_ACTLR, 0, c1, c0, 1
    load_cp LP1_DACR, 0, c3, c0, 0
    load_cp LP1_CPACR, 0, c1, c0, 2
    load_cp LP1_VBAR, 0, c12, c0, 0
    load_cp LP1_TPIDRPRW, 0, c13, c0, 4
    load_cp LP1_TPIDRURO, 0, c13, c0, 3
    load_cp LP1_TPIDRURW, 0, c13, c0, 2
    load_cp LP1_CSSELR, 2, c0, c0, 0
    ldr r1, [r4, #LP1_TEMP_TTB]
    mcr p15, 0, r1, c2, c0, 0
    mcr p15, 0, r1, c2, c0, 1
    mov r1, #0
    mcr p15, 0, r1, c2, c0, 2
    mcr p15, 0, r1, c13, c0, 1
    mcr p15, 0, r1, c8, c7, 0
    mcr p15, 0, r1, c7, c5, 0
    mcr p15, 0, r1, c7, c5, 6
    dsb sy
    isb sy
    // All register data is in IRAM; obtain both VAs before enabling the MMU.
    ldr r2, [r4, #LP1_RETURN_VA]
    ldr r3, [r4, #LP1_CONTEXT_VA]
    ldr r1, [r4, #LP1_SCTLR]
    mcr p15, 0, r1, c1, c0, 0
    isb sy
    mov r4, r3
    bx r2
Lfatal:
    address r0, 0x7000e400
    ldr r1, [r0]
    orr r1, r1, #0x10
    str r1, [r0]
    dsb sy
1:  wfi
    b 1b
.align 5
.globl _tegra30_lp1_iram_end
_tegra30_lp1_iram_end:
