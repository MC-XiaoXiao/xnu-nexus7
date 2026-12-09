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
 * ARM trap handlers.
 */

#include <mach/mach_types.h>
#include <mach/mach_traps.h>
#include <mach/thread_status.h>
#include <mach_assert.h>
#include <config_dtrace.h>
#include <mach_kdp.h>
#include <kdp/kdp.h>
#include <kern/thread.h>
#include <kern/kalloc.h>
#include <kern/debug.h>
#include <stdarg.h>
#include <vm/vm_kern.h>
#include <vm/pmap.h>
#include <stdarg.h>
#include <machine/machine_routines.h>
#include <arm/misc_protos.h>
#include <arm/debug.h>
#include <arm/trap.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm/boot.h>
#include <pexpert/arm/protos.h>
#include <vm/vm_fault.h>
#if BOARD_CONFIG_TEGRA30_NEXUS7
#include <vm/vm_page.h>
#endif
#include <vm/vm_kern.h>         /* For kernel_map */
#include <libkern/OSByteOrder.h>
#include <libsa/string.h>
#include <arm/armops.h>
#if defined(BOARD_CONFIG_QSD8250_LEO)
#include "ios7lab_fault_witness.h"
#endif
/* Writable DTrace FBT hook, NULL until a provider installs it. The reference
 * ARM32 kernel exports this as data (0x804e5934), not executable code. */
perfCallback tempDTraceTrapHook = NULL;

struct proc;
extern char *proc_name_address(void *p);
extern int proc_pid(struct proc *p);

#define ANSI_COLOR_RED     "\x1b[31m"
#define ANSI_COLOR_GREEN   "\x1b[32m"
#define ANSI_COLOR_YELLOW  "\x1b[33m"
#define ANSI_COLOR_BLUE    "\x1b[34m"
#define ANSI_COLOR_MAGENTA "\x1b[35m"
#define ANSI_COLOR_CYAN    "\x1b[36m"
#define ANSI_COLOR_RESET   "\x1b[0m"


/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)

#include <kern/misc_protos.h>
#include <libkern/OSAtomic.h>
#include <sys/errno.h>
static volatile UInt32 ios7leo_dyld_phase;
static task_t ios7leo_dyld_task;
static arm_saved_state_t ios7leo_dyld_state;
static boolean_t ios7leo_dyld_matches(thread_t thread,arm_saved_state_t *state,uint32_t instruction)
{
    uint64_t info;
    if(!thread || !thread->task || !thread->task->bsd_info ||
       (state->cpsr & 0x3fU)!=0x10U || instruction!=0xfedeffe7U ||
       proc_pid(thread->task->bsd_info)!=1 ||
       strcmp(proc_name_address(thread->task->bsd_info),"launchd")!=0 ||
       thread->task->all_image_info_size!=0xa4U) return FALSE;
    info=thread->task->all_image_info_addr;
    /* Current pinned dyld offsets; no assumed ASLR slide or direct user dereference. */
    if(info<0x20bc8U+0x1000U || info>=0x40000000ULL ||
       info+0xa4U>0x40000000ULL || info+0x278d8U+512U>0x40000000ULL) return FALSE;
    return state->pc==info-0x20bc8U && state->r[0]==info+0x278d8U;
}

static boolean_t ios7leo_dyld_repeat(task_t task,arm_saved_state_t *state)
{
    if(ios7leo_dyld_phase!=2U) return FALSE;
    OSMemoryBarrier();
    return task==ios7leo_dyld_task && bcmp(state,&ios7leo_dyld_state,sizeof(*state))==0;
}
__attribute__((noinline)) static void ios7leo_dyld_witness(task_t task,arm_saved_state_t *state)
{
    char message[512];vm_size_t copied=0;unsigned used=0,index;int error;
    if(!OSCompareAndSwap(0U,1U,&ios7leo_dyld_phase)) return;
    ios7leo_dyld_task=task;ios7leo_dyld_state=*state;
    bzero(message,sizeof(message));
    error=copyinstr((user_addr_t)state->r[0],message,sizeof(message),&copied);
    message[sizeof(message)-1]=0;
    printf("Leo DYLD witness err=%d len=%u trunc=%u\n",error,(unsigned)copied,(unsigned)(error==ENAMETOOLONG));
    if(error==0 || error==ENAMETOOLONG) {
        while(used<sizeof(message)-1 && message[used]) {
            unsigned char ch=(unsigned char)message[used];
            if(ch<0x20U || ch>0x7eU) message[used]='?';
            ++used;
        }
        for(index=0;index<used;index+=48U) {
            unsigned count=used-index;if(count>48U)count=48U;
            printf("dyld> %.*s\n",(int)count,message+index);
        }
        if(!used)printf("dyld> <empty>\n");
    } else printf("dyld> <copy failed; no data printed>\n");
    OSMemoryBarrier();ios7leo_dyld_phase=2U;
}

#endif
/* IOS7LEO_DYLD_END */
typedef enum {
    SLEH_ABORT_TYPE_PREFETCH_ABORT = 3,
    SLEH_ABORT_TYPE_DATA_ABORT = 4,
} sleh_abort_reasons;

void doexception(int exc, mach_exception_code_t code,
                 mach_exception_subcode_t sub)
{
    mach_exception_data_type_t codes[EXCEPTION_CODE_MAX];

    codes[0] = code;
    codes[1] = sub;
    exception_triage(exc, codes, 2);
}

/* Failed cache traps use the same user exception framework as data aborts.
 * Keep the PC on the trapping instruction so an exception handler can retry. */
void arm_cache_exception(uint32_t address)
{
    thread_t thread = current_thread();
    arm_saved_state_t *state = thread->machine.uss;

    state->pc -= (state->cpsr & (1U << 5)) ? 2 : 4;
    thread->machine.es.far = address;
    doexception(EXC_BAD_ACCESS, KERN_INVALID_ADDRESS, address);
}

/**
 * ifsr_to_human
 *
 * Return a human readable representation of the IFSR bits.
 */
static char *ifsr_to_human(uint32_t ifsr)
{
    switch ((ifsr & 0xF)) {
    case 0:
        return "No function, reset value";
    case 1:
        return "Alignment fault";
    case 2:
        return "Debug event fault";
    case 3:
        return "Access flag fault on section";
    case 4:
        return "No function";
    case 5:
        return "Translation fault on section";
    case 6:
        return "Access flag fault on page";
    case 7:
        return "Translation fault on page";
    case 8:
        return "Precise external abort";
    case 9:
        return "Domain fault on section";
    case 10:
        return "No function";
    case 11:
        return "Domain fault on page";
    case 12:
        return "External abort on translation, level one";
    case 13:
        return "Permission fault on section";
    case 14:
        return "External abort on translation, level two";
    case 15:
        return "Permission fault on page";
    default:
        return "Unknown";
    }
    return "Unknown";
}

/**
 * sleh_fatal_exception
 */
void sleh_fatal_exception(abort_information_context_t * arm_ctx, char *message)
{
#if defined(BOARD_CONFIG_QSD8250_LEO)
    extern int ios7leo_fatal_report(unsigned int,unsigned int,unsigned int,
        unsigned int,unsigned int,unsigned int,unsigned int,const char *);
    /* Saved exception fields from the original vector context, no new probes.
     * Ordinary fatal handler/Debugger/Halt_system below stays byte-for-byte. */
    if(arm_ctx) ios7leo_fatal_report(0xf102U,
       ((unsigned int)__builtin_return_address(0)) & ~1U,
       arm_ctx->pc,arm_ctx->lr,arm_ctx->far,arm_ctx->fsr,15U,message);
    else ios7leo_fatal_report(0xf102U,
       ((unsigned int)__builtin_return_address(0)) & ~1U,0,0,0,0,0,message);
#endif
    debug_mode = TRUE;
    printf("Fatal exception: %s\n", message);
    printf("ARM register state: (saved state %p)\n"
           "  r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
           "  r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
           "  r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
           " r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
           "cpsr: 0x%08x fsr: 0x%08x far: 0x%08x\n", arm_ctx,
           arm_ctx->r[0], arm_ctx->r[1], arm_ctx->r[2], arm_ctx->r[3],
           arm_ctx->r[4], arm_ctx->r[5], arm_ctx->r[6], arm_ctx->r[7],
           arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10], arm_ctx->r[11],
           arm_ctx->r[12], arm_ctx->sp, arm_ctx->lr, arm_ctx->pc, arm_ctx->cpsr,
           arm_ctx->fsr, arm_ctx->far);
    printf("Current thread: %p\n", current_thread());

    uint32_t ttbcr, ttbr0, ttbr1;
    __asm__ __volatile__("mrc p15, 0, %0, c2, c0, 0":"=r"(ttbr0));
    __asm__ __volatile__("mrc p15, 0, %0, c2, c0, 1":"=r"(ttbr1));
    __asm__ __volatile__("mrc p15, 0, %0, c2, c0, 2":"=r"(ttbcr));

    printf("Control registers:\n"
           "  ttbcr: 0x%08x  ttbr0:  0x%08x  ttbr1:  0x%08x\n",
           ttbcr, ttbr0, ttbr1);
    Debugger("fatal exception");
    printf("We are hanging here ...\n");

    Halt_system();
}

/**
 * sleh_abort
 *
 * Handle prefetch and data aborts. (EXC_BAD_ACCESS IS NOT HERE YET)
 */
/* IOS7LEO_INSTALLD_WITNESS_BEGIN */
#if BOARD_CONFIG_QSD8250_LEO
static volatile UInt32 ios7leo_installd_observed;
__attribute__((noinline)) static void
ios7leo_installd_fault(thread_t thread, const abort_information_context_t *ctx,
                      kern_return_t fault_result)
{
    uint32_t instruction[4] = {0,0,0,0};
    uint32_t pc=ctx->pc, far=ctx->far, fsr=ctx->fsr, psr=ctx->cpsr;
    int error;
    if(!thread || !thread->task || !thread->task->bsd_info ||
       (psr & 0x1fU)!=0x10U ||
       strcmp(proc_name_address(thread->task->bsd_info), "installd")!=0 ||
       !OSCompareAndSwap(0U,1U,&ios7leo_installd_observed)) return;
    /* One existing failed data abort, after the original IRQ-enable point.
     * No recovery/retry or protection change; preserve exception delivery. */
    printf("Leo installd fault result=%d FSR=%08x FAR=%08x\n",
           (int)fault_result,(unsigned)fsr,(unsigned)far);
    printf("Leo installd PC=%08x CPSR=%08x WNR=%u\n",
           (unsigned)pc,(unsigned)psr,(unsigned)((fsr>>11)&1U));
    if(pc<0x1004U || pc>0x40000000U-12U) {
        printf("Leo installd instruction range rejected\n");
        return;
    }
    error=copyin((user_addr_t)(pc-4U),instruction,sizeof(instruction));
    printf("Leo installd instruction copyin=%d start=%08x bytes=16\n",
           error,(unsigned)(pc-4U));
    if(error==0)
        printf("Leo installd LE32 %08x %08x %08x %08x\n",
               (unsigned)instruction[0],(unsigned)instruction[1],
               (unsigned)instruction[2],(unsigned)instruction[3]);
}
#endif
/* IOS7LEO_INSTALLD_WITNESS_END */

#if BOARD_CONFIG_QSD8250_LEO
#include "ios7leo_data_abort037.h"
#include "IOS7LeoAppFault057.h"
#endif

static unsigned int bootstrap_abort_count;
void sleh_abort(void *context, int reason)
{
#if BOARD_CONFIG_QSD8250_LEO
    kern_return_t leo_installd_fault_result=KERN_SUCCESS;
    boolean_t leo_installd_failed=FALSE;
    ios7leo037_data_snapshot_t leo037_data_snapshot;
    kern_return_t leo037_data_error=KERN_SUCCESS;
    uint32_t leo037_data_bad_address=0U;
    leo037_data_snapshot.valid=0U;
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO)
    kern_return_t ios7lab_exception_code=KERN_SUCCESS;
    uint32_t leo037_prefetch_bad_address=0U;
#endif
    uint32_t dfsr = 0, dfar = 0, ifsr = 0, ifar = 0, cpsr, exception_type =
        0, exception_subcode = 0;
    uint32_t exception_address = 0;
#if !BOARD_CONFIG_QSD8250_LEO
    vm_prot_t data_access;
#endif
    abort_information_context_t *arm_ctx =
        (abort_information_context_t *) context;
    thread_t thread = current_thread();
    /* IRQs may schedule another thread while this fault is being handled. */
    unsigned int *abort_count = thread ? &thread->machine.abort_depth : &bootstrap_abort_count;

    /*
     * Make sure we get the correct registers only if required.
     */
#if 0
    kprintf("sleh_abort: pc %x lr %x far %x fsr %x psr %x\n", arm_ctx->pc, arm_ctx->lr, arm_ctx->far, arm_ctx->fsr, arm_ctx->cpsr);
#endif
    if (reason == SLEH_ABORT_TYPE_DATA_ABORT) {
        current_cpu_datap()->data_ex_cnt++;
        dfsr = arm_ctx->fsr;
        dfar = arm_ctx->far;
#if BOARD_CONFIG_QSD8250_LEO
        if((arm_ctx->cpsr&0x1fU)==0x10U) {
            ios7leo037_data_entry(&leo037_data_snapshot,arm_ctx,thread);
            leo037_data_bad_address=dfar;
        }
#endif
    } else if (reason == SLEH_ABORT_TYPE_PREFETCH_ABORT) {
        current_cpu_datap()->instr_ex_cnt++;
        ifsr = arm_ctx->fsr;
        ifar = arm_ctx->far;
#if BOARD_CONFIG_QSD8250_LEO
        leo037_prefetch_bad_address=arm_ctx->pc;
#endif
    } else {
        sleh_fatal_exception(arm_ctx, "sleh_abort: weird abort");
    }

    /*
     * We do not want anything entering sleh_abort recursively.
     */
    if ((*abort_count) != 0) {
        sleh_fatal_exception(arm_ctx, "sleh_abort: recursive abort");
    }
    (*abort_count)++;

    /* Alignment is an application exception in user mode. Decode the FSR
     * status independently of WnR/domain bits before considering VM faults. */
#if BOARD_CONFIG_QSD8250_LEO
    if ((ifsr == 1) || (dfsr == 1)) {
#else
    uint32_t fault_fsr = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfsr : ifsr;
    /* Apple's ARM handler treats these external aborts as hardware errors,
     * even if the interrupted instruction belonged to a user task. */
    if ((fault_fsr & 0x40fU) == 8U ||
        (fault_fsr & 0x40fU) == 0x408U ||
        (fault_fsr & 0x40fU) == 0x409U) {
        sleh_fatal_exception(arm_ctx, "sleh_abort: external abort");
        return;
    }
    if ((fault_fsr & 0x40fU) == 1U) {
#endif
        current_cpu_datap()->unaligned_cnt++;
#if !BOARD_CONFIG_QSD8250_LEO
        if ((arm_ctx->cpsr & 0x1fU) == 0x10U && thread) {
            uint32_t fault_address = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfar : ifar;
            thread->machine.es.exception = reason;
            thread->machine.es.fsr = fault_fsr;
            thread->machine.es.far = fault_address;
            (*abort_count)--;
            ml_set_interrupts_enabled(TRUE);
            doexception(EXC_BAD_ACCESS, EXC_ARM_DA_ALIGN, fault_address);
            return;
        }
#endif
        sleh_fatal_exception(arm_ctx, "sleh_abort: alignment fault");
    }

    if (!kernel_map) {
        sleh_fatal_exception(arm_ctx,
                             "sleh_abort: kernel map is NULL, probably a fault before vm_bootstrap?");
    }

    if (!thread) {
        sleh_fatal_exception(arm_ctx, "sleh_abort: current thread is null?");
    }

    if(ml_at_interrupt_context()) {
        sleh_fatal_exception(arm_ctx, "sleh_abort: Abort in interrupt handler");
    }

#if !BOARD_CONFIG_QSD8250_LEO
    {
        uint32_t fsr = (reason == SLEH_ABORT_TYPE_DATA_ABORT) ? dfsr : ifsr;
        uint32_t status = fsr & 0x40fU;
        vm_map_offset_t va = (reason == SLEH_ABORT_TYPE_DATA_ABORT) ? dfar : ifar;
        /* Only translation, access, permission and I-cache maintenance
         * faults can be resolved by VM. Domain and other hardware faults
         * must not be retried just because a mapping already exists. */
        boolean_t vm_fault_status = status == 3U || status == 4U ||
            status == 5U || status == 6U || status == 7U ||
            status == 0xdU || status == 0xfU;
        if (!vm_fault_status && !arm_debug_is_fault(fsr)) {
            if ((arm_ctx->cpsr & 0x1fU) == 0x10U) {
                thread->machine.es.exception = reason;
                thread->machine.es.fsr = fsr;
                thread->machine.es.far = va;
                (*abort_count)--;
                ml_set_interrupts_enabled(TRUE);
                doexception(EXC_BAD_ACCESS,
                            status == 9U || status == 0xbU ? KERN_INVALID_ADDRESS : KERN_FAILURE,
                            va);
                return;
            }
            sleh_fatal_exception(arm_ctx, "sleh_abort: non-VM kernel fault");
            return;
        }
    }

    /* Debug monitor events cannot be repaired by VM. Keep IRQs masked
     * while KDP owns the saved frame, then restore the handler's state. */
    if ((arm_ctx->cpsr & 0x1fU) != 0x10U &&
        arm_debug_is_fault(fault_fsr)) {
        boolean_t intr = ml_set_interrupts_enabled(FALSE);
        (*abort_count)--;
        if (current_debugger) {
#if MACH_KDP
            extern int kdp_snapshot;
            uint32_t snapshot_pc = arm_ctx->pc, instruction = 0;
            unsigned int width = (arm_ctx->cpsr & (1U << 5)) ? 2U : 4U;
            boolean_t snapshot_breakpoint = kdp_snapshot > 0 &&
                reason == SLEH_ABORT_TYPE_PREFETCH_ABORT &&
                !panic_active() && panic_caller == 0;
            if (snapshot_breakpoint) {
                /* A prefetch debug event has already fetched resident kernel
                 * text. ml_nofault_copy rejects reserved bootstrap text pages
                 * via pmap_valid_page, so read this instruction in place. */
                instruction = width == 2U ? *(volatile uint16_t *)snapshot_pc :
                                           *(volatile uint32_t *)snapshot_pc;
                snapshot_breakpoint = instruction ==
                    (width == 2U ? 0xbe00U : 0xe1200070U);
            }
#endif
            kdp_raise_exception(EXC_BREAKPOINT, 0, 0, arm_ctx);
#if MACH_KDP
            /* ARM resumes a debug abort at BKPT itself. An internal
             * stackshot has consumed that trap; skip it once, leaving real
             * debugger events and debugger-written PCs under KDP control. */
            if (snapshot_breakpoint && arm_ctx->pc == snapshot_pc)
                arm_ctx->pc += width;
#endif
            ml_set_interrupts_enabled(intr);
            return;
        }
        sleh_fatal_exception(arm_ctx, "sleh_abort: unhandled kernel debug abort");
        return;
    }

    /* Kernel text must already be resident. Do not let a prefetch abort
     * succeed through either the ref/mod fast path or demand paging.
     * Debug monitor events have a separate exception policy. */
    if ((arm_ctx->cpsr & 0x1fU) != 0x10U &&
        reason == SLEH_ABORT_TYPE_PREFETCH_ABORT &&
        !arm_debug_is_fault(ifsr)) {
        sleh_fatal_exception(arm_ctx, "sleh_abort: prefetch abort in kernel mode");
        return;
    }

    /* Exception entry masks IRQs. Inherit the interrupted context's IRQ
     * state before pmap/VM work, which can block while resolving a fault. */
    if (!(arm_ctx->cpsr & 0x80U))
        ml_set_interrupts_enabled(TRUE);

    data_access = (dfsr & 0x800U) ?
        (VM_PROT_READ | VM_PROT_WRITE) : VM_PROT_READ;
    if (reason == SLEH_ABORT_TYPE_DATA_ABORT &&
        !(arm_ctx->cpsr & (1U << 5)) &&
        !arm_debug_is_fault(dfsr)) {
        uint32_t instruction;
        int error;
        /* Both user and kernel ARM instructions need WnR correction.
         * Permit the instruction copy's own nested recovery path. */
        (*abort_count)--;
        if ((arm_ctx->cpsr & 0x1fU) == 0x10U)
            error = copyin((const void *)(uintptr_t)arm_ctx->pc,
                           &instruction, sizeof(instruction));
        else
            error = copyin_kern((const void *)(uintptr_t)arm_ctx->pc,
                                &instruction, sizeof(instruction));
        (*abort_count)++;
        if (error) {
            (*abort_count)--;
            return;
        }
        if (!(dfsr & 0x800U)) {
            /* SWP/SWPB can report a read fault for their write access. */
            if ((instruction & 0x0fb00ff0U) == 0x01000090U)
                data_access = VM_PROT_WRITE;
        } else if ((instruction & 0x0ff00f00U) == 0x0c400f00U ||
                   (instruction & 0x0f100f10U) == 0x0e000f10U) {
            /* CP15 cache maintenance reports WnR even for read access. */
            data_access = VM_PROT_READ;
        }
    }
#endif

    /*
     * See if the abort was in Kernel or User mode.
     */
    cpsr = arm_ctx->cpsr & 0x1F;
#if !BOARD_CONFIG_QSD8250_LEO
    {
        uint32_t fsr = (reason == SLEH_ABORT_TYPE_DATA_ABORT) ? dfsr : ifsr;
        uint32_t status = fsr & 0x40fU;
        vm_map_offset_t va = (reason == SLEH_ABORT_TYPE_DATA_ABORT) ? dfar : ifar;
        vm_prot_t access = (reason == SLEH_ABORT_TYPE_PREFETCH_ABORT) ?
            (VM_PROT_READ | VM_PROT_EXECUTE) :
            data_access;
        vm_map_t map = (cpsr == 0x10 || va < VM_MIN_KERNEL_ADDRESS) ?
            thread->map : kernel_map;
        if (status == 0xf && map &&
            arm_fast_fault(map->pmap, va, access, cpsr == 0x10) == KERN_SUCCESS) {
            (*abort_count)--;
            if (cpsr == 0x10)
                ml_set_interrupts_enabled(TRUE);
            return;
        }
    }
#endif

    /*
     * Kernel mode. (ARM Supervisor)
     */
    if (cpsr == 0x13) {
        switch (reason) {
            /*
             * Prefetch aborts always include the IFSR and IFAR.
             */
        case SLEH_ABORT_TYPE_PREFETCH_ABORT:{
                /*
                 * Die in a fire.
                 */
                vm_map_t map;
                kern_return_t code;

                /*
                 * Get the kernel thread map.
                 */
                map = kernel_map;

                /*
                 * Attempt to fault the page.
                 */
                (*abort_count)--;
                code =
                    vm_fault(map, vm_map_trunc_page(arm_ctx->pc),
                             (VM_PROT_EXECUTE | VM_PROT_READ), FALSE,
                             THREAD_UNINT, NULL, vm_map_trunc_page(0));

                if (code != KERN_SUCCESS) {

                    if (current_debugger) {
                        printf("Kernel prefetch fault: pc=%08x lr=%08x cpsr=%08x ifsr=%08x ifar=%08x vm=%x r0=%08x r1=%08x r7=%08x\n",
                               arm_ctx->pc, arm_ctx->lr, arm_ctx->cpsr,
                               ifsr, ifar, code, arm_ctx->r[0], arm_ctx->r[1], arm_ctx->r[7]);
                        kdp_raise_exception(EXC_BREAKPOINT, 0, 0, arm_ctx);
                        return;
                    }

                    /*
                     * Still, die in a fire.
                     */
                    panic_context(0, (void *) arm_ctx,
                                  "Kernel prefetch abort. (faulting address: 0x%08x, saved state 0x%08x)\n"
                                  "  r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
                                  "  r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
                                  "  r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
                                  " r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
                                  "cpsr: 0x%08x fsr: 0x%08x far: 0x%08x\n",
                                  ifar, arm_ctx, arm_ctx->r[0], arm_ctx->r[1],
                                  arm_ctx->r[2], arm_ctx->r[3], arm_ctx->r[4],
                                  arm_ctx->r[5], arm_ctx->r[6], arm_ctx->r[7],
                                  arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10],
                                  arm_ctx->r[11], arm_ctx->r[12], arm_ctx->sp,
                                  arm_ctx->lr, arm_ctx->pc, arm_ctx->cpsr, ifsr,
                                  ifar);
                }
                return;
            }
        case SLEH_ABORT_TYPE_DATA_ABORT:{
#if !BOARD_CONFIG_QSD8250_LEO
                /* Match Apple's recovery protocol: select the map by the
                 * fault address and hide the outer recovery point while VM
                 * resolves the fault. A failed kernel-map copy can recover too. */
                vm_map_t map = dfar >= VM_MIN_KERNEL_ADDRESS ? kernel_map : thread->map;
                vm_offset_t recover = thread->recover;
                kern_return_t code;
                thread->recover = 0;
                (*abort_count)--;
                code = map ? vm_fault(map, vm_map_trunc_page(dfar),
                                      data_access,
                                      FALSE, THREAD_UNINT, NULL, vm_map_trunc_page(0))
                           : KERN_INVALID_ADDRESS;
                thread->recover = recover;
                if (code == KERN_SUCCESS)
                    return;
                if (recover) {
                    arm_ctx->pc = recover & ~1U;
                    arm_ctx->cpsr = (arm_ctx->cpsr & ~(1U << 5)) | ((recover & 1U) << 5);
                    return;
                }
                sleh_fatal_exception(arm_ctx, "sleh_abort: unrecoverable kernel data abort");
                return;
#else
                vm_map_t map;
                kern_return_t code;

                /*
                 * Get the current thread map.
                 */
                map = thread->map;

                /*
                 * Attempt to fault the page.
                 */
                (*abort_count)--;
                code =
                    vm_fault(map, vm_map_trunc_page(dfar),
                             (dfsr & 0x800) ? (VM_PROT_READ | VM_PROT_WRITE)
                             : (VM_PROT_READ), FALSE, THREAD_UNINT, NULL,
                             vm_map_trunc_page(0));

                if (code != KERN_SUCCESS) {
                    /*
                     * Still, die in a fire.
                     */
                    code =
                        vm_fault(kernel_map, vm_map_trunc_page(dfar),
                                 (dfsr & 0x800) ? (VM_PROT_READ | VM_PROT_WRITE)
                                 : (VM_PROT_READ), FALSE, THREAD_UNINT, NULL,
                                 vm_map_trunc_page(0));
                    if (code != KERN_SUCCESS) {
                        /*
                         * Attempt to fault the page against the kernel map.
                         */
                        if (!thread->recover) {
                            panic_context(0, (void *) arm_ctx,
                                          "Kernel data abort. (faulting address: 0x%08x, saved state 0x%08x)\n"
                                          "  r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
                                          "  r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
                                          "  r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
                                          " r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
                                          "cpsr: 0x%08x fsr: 0x%08x far: 0x%08x\n",
                                          dfar, arm_ctx, arm_ctx->r[0], arm_ctx->r[1],
                                          arm_ctx->r[2], arm_ctx->r[3],
                                          arm_ctx->r[4], arm_ctx->r[5],
                                          arm_ctx->r[6], arm_ctx->r[7],
                                          arm_ctx->r[8], arm_ctx->r[9],
                                          arm_ctx->r[10], arm_ctx->r[11],
                                          arm_ctx->r[12], arm_ctx->sp,
                                          arm_ctx->lr, arm_ctx->pc,
                                          arm_ctx->cpsr, dfsr, dfar);
                        } else {
                            /*
                             * If there's a recovery routine, use it.
                             */
                            if (thread->map == kernel_map)
                                panic
                                    ("Attempting to use a recovery routine on a kernel map thread");

                            if (!thread->map)
                                sleh_fatal_exception(arm_ctx,
                                                     "Current thread has no thread map, what?");

                            arm_ctx->pc = thread->recover;
                            arm_ctx->cpsr &= ~(1 << 5);
                            thread->recover = NULL;
                            return;
                        }
                    }
                }
                return;
#endif
            }
        default:
            panic("sleh_abort: unknown kernel mode abort, type %d\n", reason);
        }
        /*
         * User mode (ARM User)
         */
    } else if (cpsr == 0x10) {
        /* Debug aborts are monitor events, not translation faults. Preserve
         * the hardware FAR in the Mach exception instead of trying vm_fault. */
        if (arm_debug_is_fault(arm_ctx->fsr)) {
            /* The entry frame's FSR/FAR words overlap the exception save
             * area in this ABI. Use the snapshots taken before publishing. */
            uint32_t debug_fsr = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfsr : ifsr;
            uint32_t debug_far = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfar : ifar;
            thread->machine.es.fsr = debug_fsr;
            thread->machine.es.far = debug_far;
            thread->machine.es.exception = reason;
            (*abort_count)--;
            ml_set_interrupts_enabled(TRUE);
            doexception(EXC_BREAKPOINT, EXC_ARM_DA_DEBUG, debug_far);
            return;
        }
        switch (reason) {
            /*
             * User prefetch abort
             */
        case SLEH_ABORT_TYPE_PREFETCH_ABORT:{
                /*
                 * Attempt to fault it. Same as data except address comes from IFAR.
                 */
                vm_map_t map;
#if BOARD_CONFIG_QSD8250_LEO
                vm_map_offset_t fault_address = arm_ctx->pc;
#else
                vm_map_offset_t fault_address = ifar;
#endif
                kern_return_t code;

                /*
                 * Get the current thread map.
                 */
                map = thread->map;
                /*
                 * Attempt to fault the page.
                 */
                assert(get_preemption_level() == 0);
                (*abort_count)--;
                code =
                    vm_fault(map, vm_map_trunc_page(fault_address),
                             (VM_PROT_EXECUTE | VM_PROT_READ), FALSE,
                             THREAD_UNINT, NULL, vm_map_trunc_page(0));

                /*
                 * Additionally, see if we can fault one page higher as the instruction
                 * may be on a page split boundary. libobjc and all require this???
                 *
                 * Prefaulting the instruction before allows the prefetch mechanism
                 * to not abort.
                 */
#if BOARD_CONFIG_QSD8250_LEO
                if((arm_ctx->pc & 0xfff) >= 0xff0)
                    vm_fault(map, vm_map_trunc_page(arm_ctx->pc) + PAGE_SIZE,
                             (VM_PROT_EXECUTE | VM_PROT_READ), FALSE,
                             THREAD_UNINT, NULL, vm_map_trunc_page(0));

#endif

                if ((code != KERN_SUCCESS) && (code != KERN_ABORTED)) {
                    exception_type = EXC_BAD_ACCESS;
                    exception_subcode = 0;
#if !BOARD_CONFIG_QSD8250_LEO
                    exception_subcode = code;
                    exception_address = ifar;
#endif
#if defined(BOARD_CONFIG_QSD8250_LEO)
                    ios7lab_exception_code = code;
#endif

                    /*
                     * Debug only.
                     */
                    printf
                        (ANSI_COLOR_RED "%s[%d]: " ANSI_COLOR_YELLOW "usermode prefetch abort, EXC_BAD_ACCESS at 0x%08x in map %p (pmap %p) (%s)" ANSI_COLOR_RESET" \n",
                         proc_name_address(thread->task->bsd_info),
                         proc_pid(thread->task->bsd_info), arm_ctx->pc, map,
                         map->pmap, ifsr_to_human(ifsr));
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
                    {
                        uint32_t words[12] = { 0 };
                        uint32_t address = (arm_ctx->lr & ~3U) - 16U;
                        int error = copyin((const void *)address, words, 32);
                        printf("[nexus7-prefetch] lr_code=%08x error=%d\n",address,error);
                        for (unsigned i=0;i<8;i++) printf(" %08x",words[i]);
                        printf("\n");
                        address = arm_ctx->r[7] - 16U;
                        error = copyin((const void *)address, words, sizeof(words));
                        printf("[nexus7-prefetch] frame=%08x error=%d\n",address,error);
                        for (unsigned i=0;i<12;i++) printf(" %08x",words[i]);
                        printf("\n");
                    }
#endif
#if BOARD_CONFIG_QSD8250_LEO
                    {
                        const abort_information_context_t *diag =
                            (reason == SLEH_ABORT_TYPE_DATA_ABORT && leo037_data_snapshot.valid)
                            ? &leo037_data_snapshot.entry : arm_ctx;
                        printf("APPCTX057 EXC_BAD_ACCESS PID=%d SRC=%s PC=%08x LR=%08x SP=%08x R0_R3=%08x,%08x,%08x,%08x PSR=%08x FSR=%08x FAR=%08x RESULT=%x\n",
                            proc_pid(thread->task->bsd_info),
                            (reason == SLEH_ABORT_TYPE_DATA_ABORT && leo037_data_snapshot.valid) ? "ENTRY" : "CURRENT",
                            (unsigned)diag->pc,(unsigned)diag->lr,(unsigned)diag->sp,
                            (unsigned)diag->r[0],(unsigned)diag->r[1],(unsigned)diag->r[2],(unsigned)diag->r[3],
                            (unsigned)diag->cpsr,(unsigned)diag->fsr,(unsigned)diag->far,(unsigned)code);
                    }
#endif
                    printf("Thread has ARM register state:\n"
                           "    r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
                           "    r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
                           "    r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
                           "   r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
                           "  cpsr: 0x%08x\n", arm_ctx->r[0], arm_ctx->r[1],
                           arm_ctx->r[2], arm_ctx->r[3], arm_ctx->r[4],
                           arm_ctx->r[5], arm_ctx->r[6], arm_ctx->r[7],
                           arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10],
                           arm_ctx->r[11], arm_ctx->r[12], arm_ctx->sp,
                           arm_ctx->lr, arm_ctx->pc, arm_ctx->cpsr);
                    printf("dyld_all_image_info_addr: 0x%08x   dyld_all_image_info_size: 0x%08x\n",
                            thread->task->all_image_info_addr, thread->task->all_image_info_size);

                } else {
                    /*
                     * Retry execution of instruction.
                     */
                    ml_set_interrupts_enabled(TRUE);
                    return;
                }
                break;
            }
            /*
             * User Data Abort
             */
        case SLEH_ABORT_TYPE_DATA_ABORT:{
                /*
                 * Attempt to fault it. Same as instruction except address comes from DFAR.
                 */
                vm_map_t map;
                kern_return_t code;

                /*
                 * Get the current thread map.
                 */
                map = thread->map;

                /*
                 * Attempt to fault the page.
                 */
                assert(get_preemption_level() == 0);
                (*abort_count)--;
                code =
                    vm_fault(map, vm_map_trunc_page(dfar),
#if BOARD_CONFIG_QSD8250_LEO
                             (dfsr & 0x800) ? (VM_PROT_READ | VM_PROT_WRITE)
                             : (VM_PROT_READ),
#else
                             data_access,
#endif
                             FALSE, THREAD_UNINT, NULL,
                             vm_map_trunc_page(0));
#if BOARD_CONFIG_TEGRA30_NEXUS7
                /* Diagnose a repeatedly retried user instruction without
                 * logging ordinary demand paging or changing fault policy. */
                {
                    static uint32_t last_pc, last_far, repeats, reports;
                    if (last_pc == arm_ctx->pc && last_far == dfar)
                        ++repeats;
                    else {
                        last_pc = arm_ctx->pc;
                        last_far = dfar;
                        repeats = 0;
                    }
                    if (reports < 16 && repeats >= 1024 &&
                        !(repeats & (repeats - 1))) {
                        int trace = 0;
                        if (PE_parse_boot_argn("nexus7_trace_user", &trace, sizeof(trace)) && trace) {
                            pt_entry_t *pte = (pt_entry_t *)pmap_pte(map->pmap, dfar);
                            uint32_t ttbr0, ttbr1, contextid, dacr;
                            __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(ttbr0));
                            __asm__ volatile("mrc p15, 0, %0, c2, c0, 1" : "=r"(ttbr1));
                            __asm__ volatile("mrc p15, 0, %0, c13, c0, 1" : "=r"(contextid));
                            __asm__ volatile("mrc p15, 0, %0, c3, c0, 0" : "=r"(dacr));
                            ++reports;
                            printf("[nexus7-fault] pc=%08x far=%08x fsr=%08x r1=%08x access=%x result=%x repeats=%u pmap=%p pte=%08x l1=%08x ttbr0=%08x ttbr1=%08x context=%08x dacr=%08x\n",
                                   arm_ctx->pc, dfar, dfsr, arm_ctx->r[1], data_access,
                                   code, repeats, map->pmap, pte ? *pte : 0,
                                   map->pmap->pm_l1_phys, ttbr0, ttbr1, contextid, dacr);
                        }
                    }
                }
#endif
                if ((code != KERN_SUCCESS) && (code != KERN_ABORTED)) {
#if BOARD_CONFIG_QSD8250_LEO
                    leo_installd_fault_result=code;
                    leo_installd_failed=TRUE;
                    leo037_data_error=code;
                    if(leo037_data_snapshot.valid)
                        ios7leo037_data_after_vm(&leo037_data_snapshot,arm_ctx,thread);
#endif
#if BOARD_CONFIG_ARMPBA8
                    /* Bounded ordinary crash backtrace for the lab's UI process.
                     * Copy only frame links from the faulting thread's own stack;
                     * preserve the original exception path and stop on any error. */
                    {
                        static unsigned ios7lab_ui_crash_traces;
                        if (!strncmp(proc_name_address(thread->task->bsd_info), "SpringBoard", 12) &&
                            ios7lab_ui_crash_traces < 2 && arm_ctx->sp < 0x3fff0000U) {
                            uint32_t frame = arm_ctx->r[7];
                            uint32_t ceiling = arm_ctx->sp + 65536U;
                            unsigned depth;
                            ++ios7lab_ui_crash_traces;
                            for (depth = 0; depth < 10; ++depth) {
                                uint32_t link[2];
                                if ((frame & 3U) || frame < arm_ctx->sp || frame > ceiling - sizeof(link)) break;
                                if (copyin((void *)(uintptr_t)frame, link, sizeof(link))) break;
                                printf("IOS7LAB UI crash frame=%u return=%08x\n", depth, link[1]);
                                if (link[0] <= frame) break;
                                frame = link[0];
                            }
                        }
                    }
#endif
                    exception_type = EXC_BAD_ACCESS;
                    exception_subcode = 0;
#if !BOARD_CONFIG_QSD8250_LEO
                    exception_subcode = code;
                    exception_address = dfar;
#endif

                    /*
                     * Only for debug.
                     */
                    printf
                        (ANSI_COLOR_RED "%s[%d]: " ANSI_COLOR_BLUE "usermode data abort, EXC_BAD_ACCESS at 0x%08x in map %p (pmap %p) (%s)" ANSI_COLOR_RESET "\n",
                         proc_name_address(thread->task->bsd_info),
                         proc_pid(thread->task->bsd_info), dfar, map, map->pmap,
                         ifsr_to_human(dfsr));
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
                    {
                        uint32_t words[5] = { 0 };
                        int error = copyin((const void *)(arm_ctx->pc - 8U), words, sizeof(words));
                        printf("[nexus7-abort] copyin=%d words=%08x %08x %08x %08x %08x\n",
                               error, words[0], words[1], words[2], words[3], words[4]);
                        {
                            static unsigned setup_crash_reports;
                            int trace = 0;
                            if (setup_crash_reports < 4 &&
                                PE_parse_boot_argn("nexus7_setup_trace", &trace, sizeof(trace)) && trace &&
                                arm_ctx->sp < 0x3fff0000U) {
                                uint32_t frame = arm_ctx->r[7], ceiling = arm_ctx->sp + 65536U;
                                uint32_t stack[32]; unsigned depth;
                                ++setup_crash_reports;
                                for (depth = 0; depth < 12; ++depth) {
                                    uint32_t link[2];
                                    if ((frame & 3U) || frame < arm_ctx->sp || frame > ceiling - sizeof(link)) break;
                                    if (copyin((const void *)(uintptr_t)frame, link, sizeof(link))) break;
                                    printf("[nexus7-setup-frame] depth=%u frame=%08x return=%08x\n", depth, frame, link[1]);
                                    if (link[0] <= frame) break;
                                    frame = link[0];
                                }
                                if (!copyin((const void *)(uintptr_t)arm_ctx->sp, stack, sizeof(stack)))
                                    for (depth = 0; depth < 32; depth += 4)
                                        printf("[nexus7-setup-stack] word=%u %08x %08x %08x %08x\n", depth,
                                               stack[depth], stack[depth+1], stack[depth+2], stack[depth+3]);
                            }
                        }
                    }
#endif
#if BOARD_CONFIG_QSD8250_LEO
                    {
                        const abort_information_context_t *diag =
                            (reason == SLEH_ABORT_TYPE_DATA_ABORT && leo037_data_snapshot.valid)
                            ? &leo037_data_snapshot.entry : arm_ctx;
                        printf("APPCTX057 EXC_BAD_ACCESS PID=%d SRC=%s PC=%08x LR=%08x SP=%08x R0_R3=%08x,%08x,%08x,%08x PSR=%08x FSR=%08x FAR=%08x RESULT=%x\n",
                            proc_pid(thread->task->bsd_info),
                            (reason == SLEH_ABORT_TYPE_DATA_ABORT && leo037_data_snapshot.valid) ? "ENTRY" : "CURRENT",
                            (unsigned)diag->pc,(unsigned)diag->lr,(unsigned)diag->sp,
                            (unsigned)diag->r[0],(unsigned)diag->r[1],(unsigned)diag->r[2],(unsigned)diag->r[3],
                            (unsigned)diag->cpsr,(unsigned)diag->fsr,(unsigned)diag->far,(unsigned)code);
                    }
#endif
                    printf("Thread has ARM register state:\n"
                           "    r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
                           "    r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
                           "    r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
                           "   r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
                           "  cpsr: 0x%08x\n", arm_ctx->r[0], arm_ctx->r[1],
                           arm_ctx->r[2], arm_ctx->r[3], arm_ctx->r[4],
                           arm_ctx->r[5], arm_ctx->r[6], arm_ctx->r[7],
                           arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10],
                           arm_ctx->r[11], arm_ctx->r[12], arm_ctx->sp,
                           arm_ctx->lr, arm_ctx->pc, arm_ctx->cpsr);
                    printf("dyld_all_image_info_addr: 0x%08x   dyld_all_image_info_size: 0x%08x\n",
                            thread->task->all_image_info_addr, thread->task->all_image_info_size);
                } else {
                    /*
                     * Retry execution of instruction.
                     */
                    ml_set_interrupts_enabled(TRUE);
                    return;
                }
                break;
            }
        default:
            exception_type = EXC_BREAKPOINT;
            exception_subcode = 0;
            break;
        }
        /*
         * Unknown mode.
         */
    } else {
        panic("sleh_abort: Abort in unknown mode, cpsr: 0x%08x\n", cpsr);
    }

    /*
     * If there was a user exception, handle it.
     */
    if (exception_type) {
        ml_set_interrupts_enabled(TRUE);
#if BOARD_CONFIG_QSD8250_LEO
        if(leo_installd_failed)
            ios7leo_installd_fault(thread,arm_ctx,leo_installd_fault_result);
        if (exception_type == EXC_BAD_ACCESS &&
            reason == SLEH_ABORT_TYPE_DATA_ABORT &&
            leo037_data_snapshot.valid &&
            leo037_data_error != KERN_SUCCESS &&
            leo037_data_error != KERN_ABORTED) {
            /* Mach BAD_ACCESS code is the actual VM failure; subcode is the
             * original bad address saved before VM fault handling.  This
             * repairs delivery metadata, not the initial data access. */
            ios7leo037_failed_data_witness(thread,&leo037_data_snapshot,
                leo037_data_error,leo037_data_bad_address);
            ios7leo057_failed_app_data(thread,&leo037_data_snapshot,
                leo037_data_error,leo037_data_bad_address);
            ios7leo037_publish_exception_state(thread,arm_ctx,
                SLEH_ABORT_TYPE_DATA_ABORT,
                leo037_data_snapshot.entry.fsr,leo037_data_bad_address);
            doexception(exception_type,leo037_data_error,leo037_data_bad_address);
        } else if (exception_type == EXC_BAD_ACCESS &&
            reason == SLEH_ABORT_TYPE_PREFETCH_ABORT &&
            cpsr == 0x10U &&
            ios7lab_exception_code != KERN_SUCCESS &&
            ios7lab_exception_code != KERN_ABORTED) {
            /* EXC_BAD_ACCESS code is the kern_return_t and subcode is the
             * bad address.  Capture remains first-SB-only, but the proven
             * LEO user-prefetch exception contract is deterministic for all
             * failed user prefetches. */
            if ((arm_ctx->cpsr & 0x1fU) == 0x10U &&
                ios7lab_exception_code != KERN_SUCCESS &&
                ios7lab_exception_code != KERN_ABORTED &&
                ios7lab_fault_witness_is_springboard(thread, arm_ctx))
                (void)ios7lab_fault_witness_capture(thread, arm_ctx, ifsr, ifar,
                                                     ios7lab_exception_code,
                                                     0U, 0U);
            ios7leo037_publish_exception_state(thread,arm_ctx,
                SLEH_ABORT_TYPE_PREFETCH_ABORT,ifsr,ifar);
            doexception(exception_type, ios7lab_exception_code, leo037_prefetch_bad_address);
        } else
#endif
#if !BOARD_CONFIG_QSD8250_LEO
        thread->machine.es.exception = reason;
        thread->machine.es.fsr = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfsr : ifsr;
        thread->machine.es.far = reason == SLEH_ABORT_TYPE_DATA_ABORT ? dfar : ifar;
        doexception(exception_type, exception_subcode, exception_address);
#else
        doexception(exception_type, exception_subcode, 0);
#endif
    }

    /*
     * Done.
     */
    return;
}

/* Keep the 031 witness in the trap translation unit so its fixed BSS/ring ABI
 * is independently reviewed with trap.o and cannot drift as a second TU. */
#if defined(BOARD_CONFIG_QSD8250_LEO)
#include "ios7lab_fault_witness.c"
#endif

/**
 * irq_handler
 *
 * Handle irqs and pass them over to the platform expert.
 */
boolean_t irq_handler(void *context)
{
    /*
     * Increase/decrease CPU interrupt level.
     */
    cpu_data_t *datap = current_cpu_datap();
    assert(datap);
#if defined(BOARD_CONFIG_QSD8250_LEO)
    ios7lab_irq_observe(context);
#endif
    datap->irq_ex_cnt++;
#if BOARD_CONFIG_TEGRA30_NEXUS7
    if (datap->irq_ex_cnt % 1000 == 0 && datap->irq_ex_cnt <= 60000) {
        int trace = 0;
        if (PE_parse_boot_argn("nexus7_trace_user", &trace, sizeof(trace)) && trace == 1) {
            arm_saved_state_t *saved = context;
            thread_t running = current_thread();
            printf("[nexus7-sample] pc=%08x lr=%08x cpsr=%08x thread=%p user_pc=%08x\n",
                   saved->pc, saved->lr, saved->cpsr, running,
                   running ? running->machine.user_regs.pc : 0);
            printf("[nexus7-sample] pages free=%u active=%u inactive=%u wired=%u\n",
                   vm_page_free_count, vm_page_active_count, vm_page_inactive_count, vm_page_wire_count);
            /* Opaque BSD API: including proc.h here conflicts with libsa's
             * private types in this ARM translation unit. */
            extern struct proc *initproc;
            extern task_t proc_task(struct proc *);
            task_t init_task = initproc ? proc_task(initproc) : TASK_NULL;
            if (init_task && !queue_empty(&init_task->threads)) {
                /* Mach queues store the thread pointer, not the address of
                 * its task_threads link. */
                thread_t init = (thread_t)queue_first(&init_task->threads);
                if (init->task == init_task) {
                    printf("[nexus7-sample] init state=%x wait=%llx continuation=%p user_pc=%08x saved_lr=%08x\n",
                           init->state, init->wait_event, init->continuation,
                           init->machine.user_regs.pc, init->machine.iss ? init->machine.iss->lr : 0);
                    uint32_t frame = init->machine.iss ? init->machine.iss->r[7] : 0;
                    unsigned int depth;
                    for (depth = 0; depth < 5; ++depth) {
                        if ((frame & 3U) || frame < init->kernel_stack ||
                            frame > init->kernel_stack + KERNEL_STACK_SIZE - 8)
                            break;
                        uint32_t *link = (uint32_t *)frame;
                        printf("[nexus7-sample] init frame=%u lr=%08x\n", depth, link[1]);
                        if (link[0] <= frame) break;
                        frame = link[0];
                    }
                }
            }
        }
    }
#endif
    datap->cpu_interrupt_level++;

    /*
     * Disable system preemption, dispatch the interrupt and go.
     */
    __disable_preemption();

    /*
     * Dispatch the interrupt.
     */
    boolean_t ret = pe_arm_dispatch_interrupt(context);

    /*
     * Go.
     */
    datap->cpu_interrupt_level--;

    __enable_preemption();

    return ret;
}

void irq_iokit_dispatch(uint32_t irq)
{
    cpu_data_t *datap = current_cpu_datap();
    if(datap->handler) {
        datap->handler(datap->target, NULL, datap->nub, irq);
    }
}

#if !defined(BOARD_CONFIG_QSD8250_LEO)
/* Instruction classes used by Apple's ARM32 sleh_undef (XNU 2107/2423).
 * Thumb-2 is first halfword : second halfword. A matching class gets one
 * lazy-enable retry; a fault with VFP already enabled is an exception. */
static boolean_t arm_undef_is_vfp(uint32_t instruction, boolean_t thumb)
{
    if (thumb) {
        return (instruction & 0xef000000U) == 0xef000000U ||
               (instruction & 0xef000e10U) == 0xee000a00U ||
               (instruction & 0xee000e00U) == 0xec000a00U ||
               (instruction & 0xff100000U) == 0xf9000000U ||
               (instruction & 0xef000e10U) == 0xee000a10U ||
               (instruction & 0xefe00e00U) == 0xec400a00U;
    }
    return (instruction & 0xfe000000U) == 0xf2000000U ||
           (instruction & 0x0f000e10U) == 0x0e000a00U ||
           (instruction & 0x0e000e00U) == 0x0c000a00U ||
           (instruction & 0xff100000U) == 0xf4000000U ||
           (instruction & 0x0f000e10U) == 0x0e000a10U ||
           (instruction & 0x0fe00e00U) == 0x0c400a00U;
}

static boolean_t arm_undef_lazy_vfp(thread_t thread, arm_saved_state_t *state,
                                   uint32_t *instruction)
{
    boolean_t thumb = (state->cpsr & (1U << 5)) != 0;
    uint32_t pc = state->pc;
    *instruction = 0;
    if (pc & (thumb ? 1U : 3U))
        return FALSE;
    if (thumb) {
        uint16_t first, second;
        if (copyin((const void *)pc, &first, sizeof(first)) != 0)
            return FALSE;
        *instruction = first;
        /* No 16-bit Thumb instruction uses VFP/NEON. Do not read beyond
         * a 16-bit instruction at the end of an executable page. */
        if ((first & 0xf800U) < 0xe800U || pc > UINT32_MAX - 2U)
            return FALSE;
        if (copyin((const void *)(pc + 2U), &second, sizeof(second)) != 0)
            return FALSE;
        *instruction = ((uint32_t)first << 16) | second;
    } else if (copyin((const void *)pc, instruction, sizeof(*instruction)) != 0) {
        return FALSE;
    }
    if (!arm_undef_is_vfp(*instruction, thumb))
        return FALSE;

    spl_t s = splsched();
    boolean_t handled = FALSE;
    if (!thread->machine.vfp_enable) {
        thread->machine.vfp_dirty = 0;
        vfp_enable_exception(TRUE);
        vfp_context_load(thread->machine.uvfp);
        thread->machine.vfp_enable = TRUE;
        current_cpu_datap()->vfp_cnt++;
        handled = TRUE;
    }
    splx(s);
    return handled;
}
#endif

/**
 * sleh_undef
 *
 * Handle undefined instructions and VFP usage.
 */
/* ARMv7 integer divide is optional.  CPUs without IDIV trap here; CPUs that
 * implement it complete the instruction in hardware and never call this. */
static boolean_t arm_undef_divide(arm_saved_state_t *state, uint32_t instruction)
{
    boolean_t thumb = (state->cpsr & (1U << 5)) != 0;
    boolean_t signed_divide;
    unsigned int rd, rn, rm;
    if (thumb) {
        uint32_t opcode = instruction & 0xfff0f0f0U;
        if (opcode != 0xfbb0f0f0U && opcode != 0xfb90f0f0U)
            return FALSE;
        signed_divide = opcode == 0xfb90f0f0U;
        rd = (instruction >> 8) & 15U;
        rn = (instruction >> 16) & 15U;
        rm = instruction & 15U;
        if (rd == 13 || rn == 13 || rm == 13)
            return FALSE;
    } else {
        uint32_t opcode = instruction & 0x0ff0f0f0U;
        if ((instruction >> 28) == 15U ||
            (opcode != 0x0730f010U && opcode != 0x0710f010U))
            return FALSE;
        signed_divide = opcode == 0x0710f010U;
        rd = (instruction >> 16) & 15U;
        rn = instruction & 15U;
        rm = (instruction >> 8) & 15U;
    }
    if (rd == 15 || rn == 15 || rm == 15)
        return FALSE;
    uint32_t a = rn < 13 ? state->r[rn] : rn == 13 ? state->sp : state->lr;
    uint32_t b = rm < 13 ? state->r[rm] : rm == 13 ? state->sp : state->lr;
    boolean_t negative = signed_divide && ((a ^ b) >> 31);
    if (signed_divide) {
        if (a >> 31) a = 0U - a;
        if (b >> 31) b = 0U - b;
    }
    uint32_t result = b ? a / b : 0;
    if (negative) result = 0U - result;
    if (rd < 13) state->r[rd] = result;
    else if (rd == 13) state->sp = result;
    else state->lr = result;
    state->pc += 4;
    if (thumb) {
        /* Exception return normally retries the trapped instruction. Since
         * it is consumed here, also advance a surrounding Thumb IT block. */
        uint32_t it = ((state->cpsr >> 8) & 0xfcU) | ((state->cpsr >> 25) & 3U);
        it = (it & 7U) ? ((it & 0xe0U) | ((it << 1) & 0x1fU)) : 0;
        state->cpsr = (state->cpsr & ~0x0600fc00U) |
                      ((it & 0xfcU) << 8) | ((it & 3U) << 25);
    }
    return TRUE;
}
void sleh_undef(arm_saved_state_t * state)
{
    current_cpu_datap()->undef_ex_cnt++;
/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)
    boolean_t leo_dyld_match=FALSE,leo_dyld_skip_dump=FALSE;
    int leo_instruction_error=-1;
#endif
/* IOS7LEO_DYLD_END */

    uint32_t cpsr, exception_type = 0, exception_subcode = 0;
    uint32_t exception_instruction = 0;
    arm_saved_state_t *arm_ctx = (arm_saved_state_t *) state;
    thread_t thread = current_thread();

    if (!thread) {
        panic("sleh_undef: current thread is NULL\n");
    }

    /*
     * See if the abort was in Kernel or User mode. 
     */
    cpsr = arm_ctx->cpsr & 0x1F;
#if CONFIG_DTRACE
    /* Providers register this hook only while invalid-op probes are active. */
    if (cpsr != 0x10) {
        perfCallback callback = tempDTraceTrapHook;
        if (callback && callback(EXC_BAD_INSTRUCTION, arm_ctx, NULL, 0) == KERN_SUCCESS)
            return;
    }
#endif


    /*
     * Kernel mode. (ARM Supervisor) 
     */
    if (cpsr == 0x13) {
        /*
         * Fall through to bad kernel handler. 
         */
        panic_context(0, (void *) arm_ctx,
                      "Kernel undefined instruction. (saved state 0x%08x)\n"
                      "  r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
                      "  r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
                      "  r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
                      " r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
                      "cpsr: 0x%08x\n", arm_ctx, arm_ctx->r[0], arm_ctx->r[1],
                      arm_ctx->r[2], arm_ctx->r[3], arm_ctx->r[4],
                      arm_ctx->r[5], arm_ctx->r[6], arm_ctx->r[7],
                      arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10],
                      arm_ctx->r[11], arm_ctx->r[12], arm_ctx->sp, arm_ctx->lr,
                      arm_ctx->pc, arm_ctx->cpsr);
    } else if (cpsr == 0x10) {
        vm_map_t map;
        uint32_t instruction;
#if defined(BOARD_CONFIG_QSD8250_LEO)
        uint32_t thumb_offset;
#endif
        /*
         * Get the current thread map. 
         */
        map = thread->map;

#if defined(BOARD_CONFIG_QSD8250_LEO)
        /*
         * Get the current instruction. Do not let the pmaps change.
         */
        spl_t spl = splhigh();
        thumb_offset = (arm_ctx->cpsr & (1 << 5)) ? 1 : 0;

/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)
        leo_instruction_error =
#endif
/* IOS7LEO_DYLD_END */
        copyin((uint8_t *) (arm_ctx->pc + thumb_offset), &instruction,
               sizeof(uint32_t));
        splx(spl);

        /* i should really fix this crap properly........ */

        /*
         * Check the instruction encoding to see if it's a coprocessor instruction.
         */
        instruction = OSSwapInt32(instruction);

        /*
         * dyld's faulting one. I really just need to redo all of the VFP detection
         * code, which will happen one day... I just hate myself for this.
         */
        if(instruction != 0xfedeffe7)
        {
            /*
             * NEON instruction.
             */
            thread->machine.vfp_dirty = 0;
            if (!thread->machine.vfp_enable) {
                /*
                 * Enable VFP.
                 */
                current_cpu_datap()->vfp_cnt++;
                vfp_enable_exception(TRUE);
                vfp_context_load(&thread->machine.vfp_regs);
                /*
                 * Continue user execution.
                 */
                thread->machine.vfp_enable = TRUE;
            }
            return;
        }
#else
        if (arm_undef_lazy_vfp(thread, arm_ctx, &instruction))
            return;
        if (arm_undef_divide(arm_ctx, instruction))
            return;
        exception_instruction = instruction;
#endif


/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)
        leo_dyld_match=leo_instruction_error==0 && ios7leo_dyld_matches(thread,arm_ctx,instruction);
        leo_dyld_skip_dump=leo_dyld_match && ios7leo_dyld_repeat(thread->task,arm_ctx);
        if(!leo_dyld_skip_dump) {
#endif
/* IOS7LEO_DYLD_END */
        printf
            (ANSI_COLOR_RED "%s[%d]: " ANSI_COLOR_GREEN "usermode undefined instruction, EXC_BAD_INSTRUCTION at 0x%08x in map %p (pmap %p)" ANSI_COLOR_RESET "\n",
             proc_name_address(thread->task->bsd_info),
             proc_pid(thread->task->bsd_info), arm_ctx->pc, map, map->pmap);
#if defined(BOARD_CONFIG_TEGRA30_NEXUS7)
        {
            uint32_t words[5] = { 0 };
            int error = copyin((const void *)(arm_ctx->pc - 8U), words, sizeof(words));
            printf("[nexus7-undef] instruction=%08x copyin=%d words=%08x %08x %08x %08x %08x\n",
                   instruction, error, words[0], words[1], words[2], words[3], words[4]);
            {
                static unsigned setup_undef_reports;
                int trace = 0;
                if (setup_undef_reports < 4 &&
                    PE_parse_boot_argn("nexus7_setup_trace", &trace, sizeof(trace)) && trace &&
                    arm_ctx->sp < 0x3fff0000U) {
                    uint32_t frame = arm_ctx->r[7], ceiling = arm_ctx->sp + 65536U;
                    unsigned depth;
                    ++setup_undef_reports;
                    for (depth = 0; depth < 12; ++depth) {
                        uint32_t link[2];
                        if ((frame & 3U) || frame < arm_ctx->sp || frame > ceiling - sizeof(link)) break;
                        if (copyin((const void *)(uintptr_t)frame, link, sizeof(link))) break;
                        printf("[nexus7-setup-undef-frame] depth=%u frame=%08x return=%08x\n", depth, frame, link[1]);
                        if (link[0] <= frame) break;
                        frame = link[0];
                    }
                }
            }
            if (instruction == 0xe7ffdefeU || instruction == 0xdefeU) {
                char message[256] = { 0 };
                size_t copied = 0;
                int message_error = copyinstr((const void *)arm_ctx->r[0], message,
                                              sizeof(message) - 1, &copied);
                printf("[nexus7-dyld] halt message error=%d: %s\n", message_error, message);
            }
        }
#endif
        printf("Thread has ARM register state:\n"
               "    r0: 0x%08x  r1: 0x%08x  r2: 0x%08x  r3: 0x%08x\n"
               "    r4: 0x%08x  r5: 0x%08x  r6: 0x%08x  r7: 0x%08x\n"
               "    r8: 0x%08x  r9: 0x%08x r10: 0x%08x r11: 0x%08x\n"
               "   r12: 0x%08x  sp: 0x%08x  lr: 0x%08x  pc: 0x%08x\n"
               "  cpsr: 0x%08x\n", arm_ctx->r[0], arm_ctx->r[1], arm_ctx->r[2],
               arm_ctx->r[3], arm_ctx->r[4], arm_ctx->r[5], arm_ctx->r[6],
               arm_ctx->r[7], arm_ctx->r[8], arm_ctx->r[9], arm_ctx->r[10],
               arm_ctx->r[11], arm_ctx->r[12], arm_ctx->sp, arm_ctx->lr,
               arm_ctx->pc, arm_ctx->cpsr);
        printf("dyld_all_image_info_addr: 0x%08x   dyld_all_image_info_size: 0x%08x\n",
            thread->task->all_image_info_addr, thread->task->all_image_info_size);
/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)
        }
#endif
/* IOS7LEO_DYLD_END */


        /*
         * xxx gate
         */
        exception_type = EXC_BAD_INSTRUCTION;
        exception_subcode = 0;
#if !defined(BOARD_CONFIG_QSD8250_LEO)
        /* XNU 2107 sleh_undef reports the fetched opcode as the subcode.
         * Apple's compiler breakpoint encodings are distinct from ordinary
         * undefined instructions in both ARM and 16-bit Thumb state. */
        exception_subcode = EXC_ARM_UNDEFINED;
        if ((arm_ctx->cpsr & (1U << 5)) ?
            (instruction == 0xdefeU || instruction == 0xdeffU) :
            (instruction == 0xe7ffdefeU || instruction == 0xe7ffdeffU)) {
            exception_type = EXC_BREAKPOINT;
            exception_subcode = EXC_ARM_BREAKPOINT;
            exception_instruction = 0;
        }
#endif
    } else if (cpsr == 0x17) {
        panic("sleh_undef: undefined instruction in system mode");
    }

    /*
     * If there was a user exception, handle it.
     */
    if (exception_type) {
        ml_set_interrupts_enabled(TRUE);
/* IOS7LEO_DYLD_BEGIN */
#if defined(BOARD_CONFIG_QSD8250_LEO)
        if(leo_dyld_match) ios7leo_dyld_witness(thread->task,arm_ctx);
#endif
/* IOS7LEO_DYLD_END */

        doexception(exception_type, exception_subcode, exception_instruction);
    }

    /*
     * Done.
     */
    return;
}
