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

/*
 * ARM32 debug contexts, reconstructed from xnu-2423.1.15 ARM S5L8950X:
 * machine_thread_set_state 0x800c4f50, arm_debug_set 0x800c3f6c.
 * Task RPC state storage also matches the N41 11D257 release kernel.
 * Extended CP14 follows Apple's six-breakpoint/two-watchpoint backend.
 * A board requiring memory-mapped debug must provide a different backend.
 */
#include <arm/debug.h>
#include <arm/cpu_data.h>
#include <arm/machine_routines.h>
#include <kern/thread.h>
#include <kern/mach_param.h>
#include <kern/misc_protos.h>

zone_t ads_zone;

void arm_debug_init(void)
{
    ads_zone = zinit(sizeof(arm_debug_state_t),
                     THREAD_CHUNK * sizeof(arm_debug_state_t),
                     THREAD_CHUNK * sizeof(arm_debug_state_t), "arm debug state");
}

void arm_debug_set(arm_debug_state_t *state)
{
    boolean_t intr = ml_set_interrupts_enabled(FALSE);
    cpu_data_t *cpu = current_cpu_datap();
    /* Avoid touching the debugger's monitor state when neither thread has a
     * user debug context (also avoids CP14 accesses during early bootstrap). */
    if (state != NULL || cpu->cpu_user_debug != NULL) {
        arm_debug_set_cp14(state);
        cpu->cpu_user_debug = state;
    }
    ml_set_interrupts_enabled(intr);
}

void arm_debug_thread_clear(thread_t thread)
{
    arm_debug_state_t *state = thread->machine.DebugData;
    if (state == NULL)
        return;
    if (current_cpu_datap()->cpu_user_debug == state)
        arm_debug_set(NULL);
    thread->machine.DebugData = NULL;
    zfree(ads_zone, state);
}

kern_return_t arm_debug_thread_set(thread_t thread, const arm_debug_state_t *state)
{
    arm_debug_state_t clean;
    arm_debug_state_t *stored;
    boolean_t enabled = FALSE;
    unsigned int i;

    /* Reject linked/context-ID comparisons; they could observe other tasks.
     * The remaining controls are forced to user mode before reaching CP14. */
    for (i = 0; i < 16; i++) {
        if ((state->bcr[i] | state->wcr[i]) & 0x00300000U)
            return KERN_PROTECTION_FAILURE;
        if ((state->bcr[i] | state->wcr[i]) & 1U)
            enabled = TRUE;
        clean.bvr[i] = state->bvr[i] & 0xfffffffcU;
        clean.wvr[i] = state->wvr[i] & 0xfffffffcU;
        clean.bcr[i] = (state->bcr[i] & 0x1f4001e1U) | 4U;
        clean.wcr[i] = (state->wcr[i] & 0x1f001ff9U) | 4U;
    }
    if (!enabled) {
        arm_debug_thread_clear(thread);
        return KERN_SUCCESS;
    }
    stored = thread->machine.DebugData;
    if (stored == NULL) {
        stored = zalloc(ads_zone);
        if (stored == NULL)
            return KERN_FAILURE;
    }
    bcopy(&clean, stored, sizeof(clean));
    thread->machine.DebugData = stored;
    if (thread == current_thread())
        arm_debug_set(stored);
    return KERN_SUCCESS;
}
