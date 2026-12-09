/* SPDX-License-Identifier: BSD-2-Clause
 * Copy and opacity reduction over word-aligned, wired BGRA snapshots.
 * The producer read barrier owns the source throughout the copy. Integer
 * registers follow the kernel ABI, so interrupts and the SIMD bank need no
 * exclusion. Keep r7 intact for interrupt-time frame-chain inspection.
 */
.syntax unified
.arm
.text
.align 2
.globl _lcd_snapshot_bgra
_lcd_snapshot_bgra:
    push {r4-r6, r8-r11, lr}
    mvn r12, #0
    cmp r2, #32
    blo 2f
1:
    pld [r1, #256]
    ldmia r1!, {r3-r6, r8-r11}
    stmia r0!, {r3-r6, r8-r11}
    and r3, r3, r4
    and r5, r5, r6
    and r8, r8, r9
    and r10, r10, r11
    and r3, r3, r5
    and r8, r8, r10
    and r3, r3, r8
    and r12, r12, r3
    sub r2, r2, #32
    cmp r2, #32
    bhs 1b
2:
    cmp r2, #0
    beq 4f
3:
    ldr r3, [r1], #4
    str r3, [r0], #4
    and r12, r12, r3
    subs r2, r2, #4
    bne 3b
4:
    mov r0, r12
    pop {r4-r6, r8-r11, pc}
