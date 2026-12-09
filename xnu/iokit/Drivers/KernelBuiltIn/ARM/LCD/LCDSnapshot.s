/* SPDX-License-Identifier: BSD-2-Clause
 * Bounded copy/alpha reduction over wired kernel BGRA buffers. No allocation,
 * translation or kernel call is permitted while borrowing the SIMD bank.
 * The caller limits each interval to 8 KiB. Preserve even lazy user VFP state
 * and exclude both interrupt classes until all touched registers are restored.
 */
.syntax unified
.arm
#ifndef __APPLE__
.fpu neon
#endif
.text
.align 2
.globl _lcd_snapshot_bgra
_lcd_snapshot_bgra:
    push {r4-r6, lr}
    mrs r4, cpsr
    cpsid if
    vmrs r5, fpexc
    mov r6, #0x40000000
    vmsr fpexc, r6
    vpush {d0-d5}
    vmov.i32 q2, #0xffffffff
    cmp r2, #32
    blo 2f
1:
    pld [r1, #256]
    vld1.32 {d0-d3}, [r1]!
    vst1.32 {d0-d3}, [r0]!
    vand q2, q2, q0
    vand q2, q2, q1
    sub r2, r2, #32
    cmp r2, #32
    bhs 1b
2:
    vand d4, d4, d5
    vmov r3, r6, d4
    and r3, r3, r6
    cmp r2, #0
    beq 4f
3:
    ldr r6, [r1], #4
    str r6, [r0], #4
    and r3, r3, r6
    subs r2, r2, #4
    bne 3b
4:
    vpop {d0-d5}
    vmsr fpexc, r5
    mov r0, r3
    msr cpsr_c, r4
    pop {r4-r6, pc}
