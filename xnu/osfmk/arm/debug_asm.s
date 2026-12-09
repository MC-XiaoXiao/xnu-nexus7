/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 2000-2007 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 * 
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */

/* ARM extended CP14 backend, same 6 BRP / 2 WRP scope as XNU 2423.
 * All controls passed here have been sanitized by arm_debug_thread_set().
 * Caller masks IRQs. ISB orders monitor changes before returning to userspace.
 */
#include <arm/arch.h>
#include <arm/asm_help.h>
.text
EnterARM(arm_debug_set_cp14)
    mrc p14, 0, r12, c0, c1, 0
    orr r12, r12, #0x8000
#ifdef _ARM_ARCH_7
    mcr p14, 0, r12, c0, c2, 2
#else
    mcr p14, 0, r12, c0, c1, 0
#endif
    mov r1, #0
    mcr p14, 0, r1, c0, c0, 5
    mcr p14, 0, r1, c0, c1, 5
    mcr p14, 0, r1, c0, c2, 5
    mcr p14, 0, r1, c0, c3, 5
    mcr p14, 0, r1, c0, c4, 5
    mcr p14, 0, r1, c0, c5, 5
    mcr p14, 0, r1, c0, c0, 7
    mcr p14, 0, r1, c0, c1, 7
    cmp r0, #0
    beq .Ldebug_disable
    ldr r1, [r0, #0]
    mcr p14, 0, r1, c0, c0, 4
    ldr r1, [r0, #4]
    mcr p14, 0, r1, c0, c1, 4
    ldr r1, [r0, #8]
    mcr p14, 0, r1, c0, c2, 4
    ldr r1, [r0, #12]
    mcr p14, 0, r1, c0, c3, 4
    ldr r1, [r0, #16]
    mcr p14, 0, r1, c0, c4, 4
    ldr r1, [r0, #20]
    mcr p14, 0, r1, c0, c5, 4
    ldr r1, [r0, #64]
    mcr p14, 0, r1, c0, c0, 5
    ldr r1, [r0, #68]
    mcr p14, 0, r1, c0, c1, 5
    ldr r1, [r0, #72]
    mcr p14, 0, r1, c0, c2, 5
    ldr r1, [r0, #76]
    mcr p14, 0, r1, c0, c3, 5
    ldr r1, [r0, #80]
    mcr p14, 0, r1, c0, c4, 5
    ldr r1, [r0, #84]
    mcr p14, 0, r1, c0, c5, 5
    ldr r1, [r0, #128]
    mcr p14, 0, r1, c0, c0, 6
    ldr r1, [r0, #132]
    mcr p14, 0, r1, c0, c1, 6
    ldr r1, [r0, #192]
    mcr p14, 0, r1, c0, c0, 7
    ldr r1, [r0, #196]
    mcr p14, 0, r1, c0, c1, 7
    b .Ldebug_done
.Ldebug_disable:
    bic r12, r12, #0x8000
#ifdef _ARM_ARCH_7
    mcr p14, 0, r12, c0, c2, 2
#else
    mcr p14, 0, r12, c0, c1, 0
#endif
.Ldebug_done:
#ifdef _ARM_ARCH_7
    isb
#else
    mov r1, #0
    mcr p15, 0, r1, c7, c5, 4
#endif
    bx lr
