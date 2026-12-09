/* ARM Darwin syscall ABI; no dyld or host C library required. */
.syntax unified
.arm
.text
.globl _n7_mach_trap
_n7_mach_trap:
    push {r4, r5}
    mov r12, r0
    mov r0, r1
    mov r1, r2
    mov r2, r3
    ldr r3, [sp, #8]
    ldr r4, [sp, #12]
    ldr r5, [sp, #16]
    svc #0x80
    pop {r4, r5}
    bx lr
.globl _n7_syscall
_n7_syscall:
    push {r4, r5}
    mov r12, r0
    mov r0, r1
    mov r1, r2
    mov r2, r3
    ldr r3, [sp, #8]
    ldr r4, [sp, #12]
    ldr r5, [sp, #16]
    svc #0x80
    pop {r4, r5}
    bxcc lr
    rsb r0, r0, #0
    bx lr

/* proc_info's uint64_t arg occupies two syscall words (r3/r4). */
.globl _n7_proc_info
_n7_proc_info:
    push {r4, r5, r6}
    mov r12, #336
    mov r5, r3
    ldr r6, [sp, #12]
    mov r3, #0
    mov r4, #0
    svc #0x80
    pop {r4, r5, r6}
    bxcc lr
    rsb r0, r0, #0
    bx lr
