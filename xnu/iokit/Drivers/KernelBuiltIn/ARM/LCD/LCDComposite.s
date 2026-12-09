/* SPDX-License-Identifier: BSD-2-Clause
 * Premultiplied BGRA source-over, eight pixels per iteration. The caller
 * supplies wired, nonoverlapping buffers and bounds each call to 512 pixels.
 * Preserve lazy user SIMD state and FPSCR.QC, including saturated input.
 */
.syntax unified
.arm
#ifndef __APPLE__
.fpu neon
#endif
.text
.align 2
.globl _lcd_composite_bgra
_lcd_composite_bgra:
    push {r4-r8, lr}
    mrs r4, cpsr
    cpsid if
    vmrs r5, fpexc
    mov r6, #0x40000000
    vmsr fpexc, r6
    vmrs r8, fpscr
    vpush {d0-d7}
    vpush {d16-d23}
    vmov.i16 q11, #128
    cmp r2, #8
    blo 2f
1:
    pld [r1, #128]
    vld4.8 {d0-d3}, [r1]!
    vld4.8 {d4-d7}, [r0]
    vmvn d16, d3
    /* round(d * (255 - a) / 255), exact for every byte pair. */
    vmull.u8 q9, d4, d16
    vadd.i16 q9, q9, q11
    vshr.u16 q10, q9, #8
    vaddhn.i16 d4, q9, q10
    vqadd.u8 d4, d4, d0
    vmull.u8 q9, d5, d16
    vadd.i16 q9, q9, q11
    vshr.u16 q10, q9, #8
    vaddhn.i16 d5, q9, q10
    vqadd.u8 d5, d5, d1
    vmull.u8 q9, d6, d16
    vadd.i16 q9, q9, q11
    vshr.u16 q10, q9, #8
    vaddhn.i16 d6, q9, q10
    vqadd.u8 d6, d6, d2
    vmull.u8 q9, d7, d16
    vadd.i16 q9, q9, q11
    vshr.u16 q10, q9, #8
    vaddhn.i16 d7, q9, q10
    vqadd.u8 d7, d7, d3
    vst4.8 {d4-d7}, [r0]!
    subs r2, r2, #8
    bne 1b
2:
    vpop {d16-d23}
    vpop {d0-d7}
    vmsr fpscr, r8
    vmsr fpexc, r5
    msr cpsr_c, r4
    pop {r4-r8, pc}
