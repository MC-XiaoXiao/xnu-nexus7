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
 * ARM32 task-wide initial debug state.
 * Reconstructed from N41 11D257 task RPCs 3433/3434. The generic task layer
 * holds task_lock across get/set; termination owns the final task reference.
 */
#include <kern/task.h>
#include <arm/debug.h>
#include <mach/arm/thread_status.h>
#include <kern/misc_protos.h>

kern_return_t
machine_task_set_state(task_t task, int flavor, thread_state_t state,
                       mach_msg_type_number_t count)
{
    if (flavor == THREAD_STATE_NONE) {
        if (task->task_debug == NULL)
            return KERN_FAILURE;
        machine_task_terminate(task);
        return KERN_SUCCESS;
    }
    if (flavor != ARM_DEBUG_STATE || count != ARM_DEBUG_STATE_COUNT)
        return KERN_INVALID_ARGUMENT;
    if (task->task_debug == NULL) {
        task->task_debug = zalloc(ads_zone);
        if (task->task_debug == NULL)
            return KERN_FAILURE;
    }
    bcopy(state, task->task_debug, sizeof(arm_debug_state_t));
    return KERN_SUCCESS;
}

kern_return_t
machine_task_get_state(task_t task, int flavor, thread_state_t state,
                       mach_msg_type_number_t *count)
{
    if (flavor != ARM_DEBUG_STATE || *count != ARM_DEBUG_STATE_COUNT)
        return KERN_INVALID_ARGUMENT;
    if (task->task_debug == NULL)
        bzero(state, sizeof(arm_debug_state_t));
    else
        bcopy(task->task_debug, state, sizeof(arm_debug_state_t));
    return KERN_SUCCESS;
}

void
machine_task_terminate(task_t task)
{
    if (task != TASK_NULL && task->task_debug != NULL) {
        void *state = task->task_debug;
        task->task_debug = NULL;
        zfree(ads_zone, state);
    }
}
