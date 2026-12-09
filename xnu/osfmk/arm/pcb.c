/*
 * Copyright 2013, winocm. <winocm@icloud.com>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 *   Redistributions of source code must retain the above copyright notice, this
 *   list of conditions and the following disclaimer.
 *
 *   Redistributions in binary form must reproduce the above copyright notice, this
 *   list of conditions and the following disclaimer in the documentation and/or
 *   other materials provided with the distribution.
 *
 *   If you are going to use this software in any form that does not involve
 *   releasing the source to this project or improving it, let me know beforehand.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
 * ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * ARM thread support
 */

/*
 * this is not smp safe at /all/.
 */

#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <kern/debug.h>
#include <kern/thread.h>
#include <kern/kalloc.h>
#include <kern/task.h>
#include <kern/spl.h>
#include <arm/debug.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

#include <arm/armops.h>
#include <arm/cpu_data.h>
#include <arm/misc_protos.h>

thread_t CurrentThread;

/*
 * Maps state flavor to number of words in the state:
 */
uint32_t _MachineStateCount[] = {
    /* FLAVOR_LIST */
    0,
    ARM_THREAD_STATE_COUNT,
    ARM_VFP_STATE_COUNT,
    ARM_EXCEPTION_STATE_COUNT,
    ARM_DEBUG_STATE_COUNT,
};

/* etimer is *still* broken and so are threads. :| */
#define kprintf(args...)

/*
 * These are defined in ctxswitch.s.
 */
thread_t Switch_context(thread_t old_thread, thread_continue_t continuation,
                        thread_t new_thread);
thread_t Shutdown_context(void (*doshutdown)(processor_t), processor_t processor);
void Call_continuation(thread_continue_t continuation, void *parameter,
                       wait_result_t wresult, vm_offset_t stack);

static void save_vfp_context(thread_t thread);

/**
 * arm_set_threadpid_user_readonly
 *
 * Set current thread identifier to the cthread identifier.
 */
void arm_set_threadpid_user_readonly(uint32_t * address)
{
    __asm__ __volatile__("mcr p15, 0, %0, c13, c0, 3"::"r"(address));

    return;
}

/**
 * arm_set_threadpid_priv_readwrite
 *
 * Set current thread identifier to the specified thread_t.
 */
void arm_set_threadpid_priv_readwrite(uint32_t * address)
{
    __asm__ __volatile__("mcr p15, 0, %0, c13, c0, 4"::"r"(address));

    return;
}

/**
 * machine_set_current_thread
 *
 * Set current thread to the specified thread_t.
 */
void machine_set_current_thread(thread_t thread)
{
    /*
     * Set the current thread.
     */
    arm_debug_set(thread->machine.DebugData);
    thread->machine.cpu_data = current_cpu_datap();

    arm_set_threadpid_user_readonly((uint32_t *) thread->machine.cthread_self);
    arm_set_threadpid_priv_readwrite((uint32_t *) thread);

    return;
}

void thread_set_cthread_self(uint32_t cthr)
{
    thread_t curthr = current_thread();
    assert(curthr);
    curthr->machine.cthread_self = cthr;
    arm_set_threadpid_user_readonly((uint32_t *) curthr->machine.cthread_self);

    return;
}

uint64_t thread_get_cthread_self(void)
{
    thread_t curthr = current_thread();
    assert(curthr);

    return (curthr->machine.cthread_self);
}

/**
 * machine_thread_inherit_taskwide
 */
kern_return_t machine_thread_inherit_taskwide(thread_t thread, task_t parent_task)
{
    if (parent_task->task_debug != NULL)
        return machine_thread_set_state(thread, ARM_DEBUG_STATE,
                                        parent_task->task_debug, ARM_DEBUG_STATE_COUNT);
    return KERN_SUCCESS;
}

/**
 * machine_thread_create
 *
 * Do machine-dependent initialization for a thread.
 */
kern_return_t machine_thread_create(thread_t thread, task_t task)
{
    arm_saved_state_t *sv = NULL;

    /*
     * Create a thread and set the members in the pcb.
     */
    assert(thread != NULL);
    assert(thread->machine.iss == NULL);

    /*
     * Set the members now.
     */
    thread->machine.DebugData = NULL;
    thread->machine.preempt_count = 0;
    thread->machine.abort_depth = 0;
    thread->machine.cpu_data = cpu_datap(cpu_number());
    thread->machine.vfp_enable = 0;
    thread->machine.vfp_dirty = 0;

    /*
     * Also kernel threads
     */
    thread->machine.uss = &thread->machine.user_regs;
    thread->machine.uvfp = &thread->machine.vfp_regs;

    return machine_thread_state_initialize(thread);
}

/**
 * machine_switch_context
 *
 * Switch the current executing machine context to a new one.
 */
thread_t machine_switch_context(thread_t old, thread_continue_t continuation,
                                thread_t new)
{
    pmap_t new_pmap;
    cpu_data_t *datap;
    register thread_t retval;

    kprintf("machine_switch_context: %p -> %p (cont: %p)\n", old, new, continuation);

    if (old == new)
        panic("machine_switch_context: old = new thread (%p %p)", old, new);

    datap = cpu_datap(cpu_number());
    assert(datap != NULL);

    datap->old_thread = old;
    datap->new_thread = new;
    new->machine.cpu_data = datap;

    save_vfp_context(old);

    new_pmap = vm_map_pmap(new->map);
    if (vm_map_pmap(old->map) != new_pmap) {
        if (new_pmap != NULL) {
            pmap_switch(new_pmap);
        }
    }

    arm_debug_set(new->machine.DebugData);
    retval = Switch_context(old, continuation, new);
    assert(retval != NULL);

    return (retval);
}

/* XNU 2423 ARM machine_processor_shutdown delegates to Shutdown_context.
 * Save this tree's lazy VFP state before leaving the caller's kernel stack. */
thread_t machine_processor_shutdown(thread_t thread,
                                    void (*doshutdown)(processor_t),
                                    processor_t processor)
{
    assert(thread == current_thread());
    save_vfp_context(thread);
    return Shutdown_context(doshutdown, processor);
}

void machine_stack_handoff(thread_t old, thread_t new)
{
    vm_offset_t stack;
    pmap_t new_pmap;

    assert(new);
    assert(old);

    if (old == new)
        panic("machine_stack_handoff");

    kprintf("machine_stack_handoff: %p = old, %p = new\n", old, new);

    save_vfp_context(old);

    stack = machine_stack_detach(old);
    new->kernel_stack = stack;

    uint32_t *kstack = (uint32_t *) STACK_IKS(stack);
    new->machine.iss = (arm_saved_state_t *) kstack;
    new->machine.iss->sp = (uint32_t) kstack - sizeof(arm_saved_state_t);

    old->machine.iss = NULL;

    if (stack == old->reserved_stack) {
        assert(new->reserved_stack);
        old->reserved_stack = new->reserved_stack;
        new->reserved_stack = stack;
    }

    /*
     * A full call to machine_stack_attach() is unnecessry
     * because old stack is already initialized.
     */

    new_pmap = vm_map_pmap(new->map);
    if (vm_map_pmap(old->map) != new_pmap) {
        if (new_pmap != NULL) {
            pmap_switch(new_pmap);
        }
    }

    machine_set_current_thread(new);

    return;
}

/**
 * machine_thread_init
 */
void machine_thread_init(void)
{
    arm_debug_init();
}

/**
 * save_vfp_context
 *
 * Saves current vfp context into thread state.
 */
static void save_vfp_context(thread_t thread)
{
    if (thread->machine.vfp_enable) {
        if (!thread->machine.vfp_dirty)
            vfp_context_save(thread->machine.uvfp);
        vfp_enable_exception(FALSE);
        thread->machine.vfp_enable = FALSE;
    }

    return;
}

/**
 * machine_stack_attach
 *
 * Attach a stack to a thread and populate its members.
 */
void machine_stack_attach(thread_t thread, vm_offset_t stack)
{
    assert(stack != NULL);
    assert(thread != NULL);

    kprintf("machine_stack_attach: setting stack %p for thread %p\n", stack, thread);

    uint32_t *kstack = (uint32_t *) STACK_IKS(stack);

    thread->kernel_stack = stack;
    thread->machine.iss = (arm_saved_state_t *) kstack;

    /* Zero out the frame pointer. */
    thread->machine.iss->r[7] = 0;

    /* Set appropriate mode bits (SVC mode, interrupts disabled). */
    thread->machine.iss->cpsr = 0x13;
    thread->machine.iss->cpsr |= (1 << 7); /* I-flag */

    thread->machine.iss->lr = (uint32_t) thread_continue;
    thread->machine.iss->sp = (uint32_t) kstack - sizeof(arm_saved_state_t);

    return;
}

/**
 * machine_stack_detach
 *
 * Kill the current stack.
 */
vm_offset_t machine_stack_detach(thread_t thread)
{
    vm_offset_t stack;

    assert(thread != NULL);

    kprintf("machine_stack_detach: killing stack for thread %p\n", thread);

    stack = thread->kernel_stack;
    thread->kernel_stack = 0;
    /* stack_free may immediately recycle this storage for another thread. */
    thread->machine.iss = NULL;

    return (stack);
}

/*
 * Only one real processor.
 */
processor_t machine_choose_processor(processor_set_t pset, processor_t preferred)
{
    return (preferred);
}

/**
 * call_continuation.
 *
 * Call the continuation routine for a thread, really is a shim for the
 * assembly routine.
 */
void call_continuation(thread_continue_t continuation, void *parameter,
                       wait_result_t wresult)
{
    uint32_t kss;

    thread_t self = current_thread();

    assert(self->machine.iss != NULL);
    assert(self->kernel_stack);
    assert(continuation);

    kprintf("call_continuation: calling continuation on thread %p\n", self);

    kss = (uint32_t) STACK_IKS(self->kernel_stack);

    Call_continuation(continuation, parameter, wresult, kss);

    return;
}

/**
 * machine_thread_destroy
 *
 * Destroy the machine specific thread context block.
 */
void machine_thread_destroy(thread_t thread)
{
    arm_debug_thread_clear(thread);
}

/*
 * This is where registers that are not normally specified by the mach-o
 * file on an execve would be nullified, perhaps to avoid a covert channel.
 */
kern_return_t machine_thread_state_initialize(thread_t thread)
{
    spl_t s = splsched();
    /* This port reloads VFP lazily. Revoke live ownership before clearing
     * the save area so a later save cannot restore the pre-exec registers. */
    if (thread == current_thread() && thread->machine.vfp_enable)
        vfp_enable_exception(FALSE);
    thread->machine.vfp_enable = FALSE;
    thread->machine.vfp_dirty = FALSE;
    bzero(&thread->machine.user_regs, sizeof(arm_saved_state_t));
    thread->machine.user_regs.cpsr = 0x10;
    bzero(&thread->machine.es, sizeof(thread->machine.es));
    bzero(&thread->machine.vfp_regs, sizeof(arm_vfp_state_t));
    /* Apple's ARM FPSCR default: default NaN and flush-to-zero. */
    thread->machine.vfp_regs.fpscr = 0x03000000U;
    arm_debug_thread_clear(thread);
    splx(s);
    return KERN_SUCCESS;
}

void *find_user_regs(thread_t thread)
{
    assert(thread->machine.uss == &thread->machine.user_regs);

    return ((void *) thread->machine.uss);
}

void *find_vfp_regs(thread_t thread)
{
    assert(thread->machine.uvfp == &thread->machine.vfp_regs);

    /* A current thread may still own live hardware registers. Materialize
     * them before state reads or writes, then leave lazy reload to the trap
     * path so a later context switch cannot overwrite newly supplied state. */
    spl_t s = splsched();
    if (thread == current_thread())
        save_vfp_context(thread);
    splx(s);

    return ((void *) thread->machine.uvfp);
}

kern_return_t machine_thread_dup(thread_t self, thread_t target)
{
    /*
     * Copy user registers.
     */
    ovbcopy(self->machine.uss, target->machine.uss, sizeof(arm_saved_state_t));

    /*
     * Copy vfp registers.
     */
    ovbcopy(find_vfp_regs(self), target->machine.uvfp, sizeof(arm_vfp_state_t));

    /*
     * Duplicate self.
     */
    target->machine.cthread_self = self->machine.cthread_self;
    if (self->machine.DebugData != NULL)
        return arm_debug_thread_set(target, self->machine.DebugData);
    arm_debug_thread_clear(target);
    return KERN_SUCCESS;
}

/*
 * consider_machine_collect:
 *
 *  Try to collect machine-dependent pages
 */
void consider_machine_collect(void)
{
    return;
}

void consider_machine_adjust(void)
{
    return;
}

unsigned int get_useraddr(void)
{
    thread_t thr_act = current_thread();

    return (thr_act->machine.iss->pc);
}
