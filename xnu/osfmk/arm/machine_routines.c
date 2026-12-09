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
 * @OSF_COPYRIGHT@
 */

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
 * ARM machine routines
 */

#include <arm/arch.h>
#include <arm/machine_routines.h>
#include <arm/io_map_entries.h>
#include <arm/cpu_affinity.h>
#include <arm/mp.h>
#include <libkern/OSAtomic.h>
#include <mach/processor.h>
#include <kern/processor.h>
#include <kern/machine.h>
#include <kern/clock.h>
#include <arm/misc_protos.h>
#include <kern/cpu_data.h>
#include <kern/cpu_number.h>
#include <kern/thread.h>

#include <vm/pmap.h>
#include <vm/vm_page.h>

#include <arm/trap.h>
#include <mach/vm_param.h>
#include <arm/pmap.h>

#include <pexpert/arm/boot.h>

#include <arm/cpuid.h>

#define DBG(x...)	kprintf("DBG: " x)

uint32_t MutexSpin;
uint32_t LockTimeOut;

/**
 * ml_io_map
 *
 * Map memory mapped IO space to a virtual address.
 */
vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size)
{
    return (io_map(phys_addr, size, VM_WIMG_IO));
}

/**
 * ml_static_malloc
 *
 * Unused.
 */
vm_offset_t ml_static_malloc(__unused vm_size_t size)
{
    return ((vm_offset_t) NULL);
}

/**
 * ml_vtophys
 *
 * Shim for kvtophys.
 */
vm_offset_t ml_vtophys(vm_offset_t vaddr)
{
    return (vm_offset_t) kvtophys(vaddr);
}

/**
 * ml_stack_remaining
 *
 * return the remaining kernel stack size
 */
vm_offset_t ml_stack_remaining(void)
{
    uintptr_t local = (uintptr_t)&local;

    if (ml_at_interrupt_context() != 0) {
        return (local - (current_cpu_datap()->cpu_int_stack_top - INTSTACK_SIZE));
    } else {
        return (local - current_thread()->kernel_stack);
    }
}

/**
 * ml_init_interrupt
 *
 * Preserve the caller's interrupt mask during CPU initialization.
 */
void ml_init_interrupt(void)
{
    /* iOS 6 ARM leaves this hook empty. slave_machine_init still has to
     * initialize clocks at splsched; normal dispatch restores IRQs later. */
}

/**
 * ml_cpu_up
 *
 * This is called from the machine-independent routine cpu_up()
 * to perform machine-dependent info updates. Defer to cpu_thread_init().
 */
void ml_cpu_up(void)
{
    (void) hw_atomic_add(&machine_info.physical_cpu, 1);
    (void) hw_atomic_add(&machine_info.logical_cpu, 1);
    return;
}

/**
 * ml_cpu_down
 *
 * This is called from the machine-independent routine cpu_down()
 * to perform machine-dependent info updates.
 */
void ml_cpu_down(void)
{
    (void) hw_atomic_sub(&machine_info.physical_cpu, 1);
    (void) hw_atomic_sub(&machine_info.logical_cpu, 1);
    return;
}

/**
 * ml_cpu_cache_size
 *
 * Get the cpu memory size based on the level requested.
 * 0 == ram, 1 == L1 cache, 2 == L2 cache, ect.
 */
extern int arm_pdcache_line_size, arm_picache_line_size, arm_pdcache_size, arm_picache_size;
extern int arm_pcache_unified;

uint64_t ml_cpu_cache_size(unsigned int level)
{
    if (level == 0) {
        return machine_info.max_mem;
    } else if (level == 1 && arm_processor_id.cache_levels[0].size == 0) {
        /* Legacy CP15 discovery publishes L1 data/unified geometry in
         * these globals rather than the ARMv7 cache-level table. */
        return arm_pdcache_size;
    } else if ( 1 <= level && level <= MAX_CACHE_DEPTH) {
        return arm_processor_id.cache_levels[level - 1].size;
    } else {
        return 0;
    }
}

/**
 * ovbcopy
 *
 * Overlapped bcopy.
 */
void ovbcopy(void *from, void *to, vm_size_t bytes)
{
    bcopy(from, to, bytes);
}

/**
 * bzero_phys
 *
 * Zero out a physical address. 
 */
void bzero_phys(addr64_t src64, uint32_t bytes)
{
#ifndef __LP64__
    bzero((void *)phys_to_virt((uint32_t) src64), bytes);
#else
    bzero((void *)phys_to_virt((uint64_t) src64), bytes);
#endif
}

/**
 * bcopy_phys
 *
 * The equivalent of bzero_phys but with additional copying features.
 * (patent pending)
 */
void bcopy_phys(addr64_t src64, addr64_t dst64, vm_size_t bytes)
{
#ifndef __LP64__
    bcopy((void *)phys_to_virt((uint32_t) src64), (void *)phys_to_virt((uint32_t) dst64), bytes);
#else
    bcopy((void *)phys_to_virt((uint64_t) src64), (void *)phys_to_virt((uint64_t) dst64), bytes);
#endif
    return;
}

/**
 * ml_init_lock_timeout
 */
void ml_init_lock_timeout(void)
{
    uint64_t abstime;
    uint32_t mtxspin;
    uint64_t default_timeout_ns = NSEC_PER_SEC >> 2;
    uint32_t slto;
    uint32_t prt;

    if (PE_parse_boot_argn("slto_us", &slto, sizeof(slto)))
        default_timeout_ns = slto * NSEC_PER_USEC;

    /*
     * LockTimeOut is absolutetime
     */
    nanoseconds_to_absolutetime(default_timeout_ns, &abstime);
    LockTimeOut = (uint32_t) abstime;

    if (PE_parse_boot_argn("mtxspin", &mtxspin, sizeof(mtxspin))) {
        if (mtxspin > USEC_PER_SEC >> 4)
            mtxspin = USEC_PER_SEC >> 4;
        nanoseconds_to_absolutetime(mtxspin * NSEC_PER_USEC, &abstime);
    } else {
        nanoseconds_to_absolutetime(10 * NSEC_PER_USEC, &abstime);
    }

    MutexSpin = (unsigned int) abstime;
}

/* CPU discovery runs on an IOKit matching thread. As on Apple's x86 path,
 * block commpage consumers until the platform publishes the configured limit.
 * Interrupt exclusion protects the event protocol on this ARM UP port. */
static boolean_t max_cpus_initialized;

int ml_get_max_cpus(void)
{
    boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
    while (!max_cpus_initialized) {
        assert_wait((event_t)&max_cpus_initialized, THREAD_UNINT);
        thread_block(THREAD_CONTINUE_NULL);
    }
    (void)ml_set_interrupts_enabled(interrupts);
    return machine_info.max_cpus;
}

void ml_init_max_cpus(unsigned long max_cpus)
{
    boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
    if (!max_cpus_initialized) {
        if (max_cpus == 0 || max_cpus > MAX_CPUS)
            panic("Invalid platform CPU count: %lu", max_cpus);
        machine_info.max_cpus = max_cpus;
        machine_info.physical_cpu_max = max_cpus;
        machine_info.logical_cpu_max = max_cpus;
        max_cpus_initialized = TRUE;
        thread_wakeup((event_t)&max_cpus_initialized);
    }
    (void)ml_set_interrupts_enabled(interrupts);
}

void ml_install_interrupt_handler(void *nub, int source, void *target,
                                  IOInterruptHandler handler, void *refCon)
{
    boolean_t current_state;
    cpu_data_t *datap;

    current_state = ml_get_interrupts_enabled();

    datap = current_cpu_datap();
    assert(datap);
    datap->nub = nub;
    datap->target = target;
    datap->handler = handler;
    datap->refCon = refCon;

    (void) ml_set_interrupts_enabled(current_state);

    initialize_screen(NULL, kPEAcquireScreen);
}

/**
 * ml_processor_register
 *
 * Register a processor with the system and add it to the master list.
 */

/*
 * initialize and bring up the CPU.
 */
kern_return_t ml_processor_register(cpu_id_t cpu_id,
                                    processor_t * processor_out,
                                    ipi_handler_t * ipi_handler)
{
    /* Bind the already bootstrapped single ARM master to IOKit.  This is the
     * UP registration path; no board identity is needed to publish it. */
    cpu_data_t *data = current_cpu_datap();
    if (!cpu_id || !processor_out || !ipi_handler || !data ||
        cpu_number() != master_cpu || master_cpu != 0 ||
        master_processor == PROCESSOR_NULL ||
        data->cpu_processor != master_processor)
        return KERN_INVALID_ARGUMENT;
    if (data->cpu_id && data->cpu_id != cpu_id)
        return KERN_FAILURE;
    data->cpu_id = cpu_id;
    *processor_out = master_processor;
    *ipi_handler = NULL; /* UP has no supported target-IPI transport. */
    return KERN_SUCCESS;
}

/* iOS6 ARM leaves network workloop policy to the generic scheduler; the
 * x86-specific one-point priority adjustment does not apply here. */
void ml_thread_policy(__unused thread_t thread, __unused unsigned policy_id,
                      __unused unsigned policy_info)
{
}

int ml_get_max_affinity_sets(void)
{
    return 1;
}

processor_set_t ml_affinity_to_pset(uint32_t affinity_num)
{
    return processor_pset(master_processor);
}

vm_offset_t ml_static_ptovirt(vm_offset_t paddr)
{
    return phys_to_virt(paddr);
}

/* Number of CPUs inside the scheduler's platform-idle interval. */
volatile uint32_t cpu_idle_count;

void ml_get_power_state(boolean_t *icp, boolean_t *pidlep)
{
    *icp = ml_at_interrupt_context();
    *pidlep = (cpu_idle_count == real_ncpus);
}

void machine_track_platform_idle(boolean_t entry)
{
    OSMemoryBarrier();
    if (entry)
        (void)OSIncrementAtomic(&cpu_idle_count);
    else
        (void)OSDecrementAtomic(&cpu_idle_count);
    OSMemoryBarrier();
}

void ml_static_mfree(vm_offset_t vaddr, vm_size_t size)
{
#if BOARD_CONFIG_QSD8250_LEO

    addr64_t vaddr_cur;
    ppnum_t ppn;
    uint32_t freed_pages = 0;
    assert(vaddr >= VM_MIN_KERNEL_ADDRESS);

    assert((vaddr & (PAGE_SIZE-1)) == 0); /* must be page aligned */

    /* Disconnect all mappings for the pages. */
    for (vaddr_cur = vaddr;
         vaddr_cur < round_page_64(vaddr+size);
         vaddr_cur += PAGE_SIZE) {
        ppn = pmap_find_phys(kernel_pmap, vaddr_cur);
        if (ppn != (vm_offset_t)NULL) {
#if !BOARD_CONFIG_QSD8250_LEO
                kernel_pmap->pm_stats.resident_count++;
            if (kernel_pmap->pm_stats.resident_count >
                kernel_pmap->pm_stats.resident_max) {
                kernel_pmap->pm_stats.resident_max =
                    kernel_pmap->pm_stats.resident_count;
            }
#endif
            pmap_remove(kernel_pmap, vaddr_cur, vaddr_cur+PAGE_SIZE);
            freed_pages++;
        }
    }

#if DEBUG
    kprintf("ml_static_mfree: Released 0x%x pages at VA %p, size:0x%llx, last ppn: 0x%x\n", freed_pages, (void *)vaddr, (uint64_t)size, ppn);
#endif

#else
    uint64_t end = ((uint64_t)vaddr + size) & ~(uint64_t)PAGE_MASK;
    uint64_t at;
    ppnum_t pn;
    vm_offset_t linear;
    unsigned int freed_pages = 0;

    if (vaddr < VM_MIN_KERNEL_ADDRESS || end > (1ULL << 32))
        return;
    assert(!(vaddr & PAGE_MASK));
    for (at = vaddr; at < end; at += PAGE_SIZE) {
        pn = pmap_find_phys(kernel_pmap, at);
        if (!pn || !pmap_claim_bootstrap_page(pn))
            continue;
        if (ml_static_protect((vm_offset_t)at, PAGE_SIZE,
                              VM_PROT_READ | VM_PROT_WRITE) != KERN_SUCCESS)
            panic("ml_static_mfree: cannot restore static page protections");
        linear = ml_static_ptovirt(pn << PAGE_SHIFT);
        if (linear != (vm_offset_t)at &&
            ml_static_protect(linear, PAGE_SIZE,
                              VM_PROT_READ | VM_PROT_WRITE) != KERN_SUCCESS)
            panic("ml_static_mfree: cannot restore physical-linear protections");
        /* The physical-linear mapping persists for VM page access. */
        vm_page_create(pn, pn + 1);
        freed_pages++;
    }
    if (freed_pages) {
        vm_page_lockspin_queues();
        assert(vm_page_wire_count >= freed_pages);
        assert(vm_page_wire_count_initial >= freed_pages);
        vm_page_wire_count -= freed_pages;
        vm_page_wire_count_initial -= freed_pages;
        vm_page_unlock_queues();
    }
#endif
}

/*
 *	kvtophys(addr)
 *
 *	Convert a kernel virtual address to a physical address
 */
addr64_t kvtophys(vm_offset_t addr)
{
    pmap_paddr_t pa;
    pa = ((pmap_paddr_t) pmap_extract(kernel_pmap, addr));
    return (addr64_t) pa;
}

/*
 *	Routine:        ml_nofault_copy
 *	Function:	Perform a physical mode copy if the source and
 *			destination have valid translations in the kernel pmap.
 *			If translations are present, they are assumed to
 *			be wired; i.e. no attempt is made to guarantee that the
 *			translations obtained remained valid for
 *			the duration of the copy process.
 */

vm_size_t ml_nofault_copy(vm_offset_t virtsrc, vm_offset_t virtdst, vm_size_t size)
{
    addr64_t cur_phys_dst, cur_phys_src;
    uint32_t count, nbytes = 0;

    while (size > 0) {
        if (!(cur_phys_src = kvtophys(virtsrc)))
            break;
        if (!(cur_phys_dst = kvtophys(virtdst)))
            break;
        if (!pmap_valid_page(atop(cur_phys_dst))
            || !pmap_valid_page(atop(cur_phys_src)))
            break;
        count = (uint32_t) (PAGE_SIZE - (cur_phys_src & PAGE_MASK));
        if (count > (PAGE_SIZE - (cur_phys_dst & PAGE_MASK)))
            count = (uint32_t) (PAGE_SIZE - (cur_phys_dst & PAGE_MASK));
        if (count > size)
            count = (uint32_t) size;

        bcopy_phys(cur_phys_src, cur_phys_dst, count);

        nbytes += count;
        virtsrc += count;
        virtdst += count;
        size -= count;
    }

    return nbytes;
}

/* Legacy stackshot records contain (PC, frame pointer) pairs. A blocked
 * thread's Switch_context registers are stable while KDP stops the CPUs.
 * Continuation threads have relinquished their stack; user stacks require
 * a separate pmap-aware walker and remain unsupported here. */
int machine_trace_thread(thread_t thread, char *tracepos, char *tracebound,
                         int nframes, boolean_t user_p)
{
    arm_saved_state_t saved;
    vm_offset_t bottom, top, frame;
    char *start = tracepos;
    if (user_p || !thread || thread == current_thread() ||
        thread->continuation || !thread->kernel_stack || !thread->machine.iss ||
        tracepos > tracebound || nframes <= 0)
        return 0;
    if (ml_nofault_copy((vm_offset_t)thread->machine.iss,
                       (vm_offset_t)&saved, sizeof(saved)) != sizeof(saved))
        return 0;
    bottom = thread->kernel_stack;
    top = bottom + KERNEL_STACK_SIZE;
    frame = saved.r[7];
    if (nframes > 128) nframes = 128;
    while (nframes-- && tracebound - tracepos >= 8) {
        uint32_t pair[2] = {saved.lr, frame};
        uint32_t link[2];
        if (!saved.lr || saved.lr < VM_MIN_KERNEL_ADDRESS) break;
        bcopy(pair, tracepos, sizeof(pair));
        tracepos += sizeof(pair);
        if ((frame & 3U) || frame < bottom || frame > top - sizeof(link) ||
            ml_nofault_copy(frame, (vm_offset_t)link, sizeof(link)) != sizeof(link) ||
            link[0] <= frame)
            break;
        saved.lr = link[1];
        frame = link[0];
    }
    return (int)(tracepos - start);
}

boolean_t ml_thread_is64bit(thread_t thread)
{
    return FALSE;
}

/*
 *  Routine:        ml_cpu_get_info
 *  Function:
 */
void ml_cpu_get_info(ml_cpu_info_t * ml_cpu_info)
{
    if (ml_cpu_info == 0)
        return;

    ml_cpu_info->vector_unit = 1;

    /* Both cache register formats publish distinct L1 I/D geometry.  A
     * data/unified cache_levels entry cannot describe a separate I-cache. */
    ml_cpu_info->cache_line_size = arm_pdcache_line_size != 0 ?
        (uint32_t)arm_pdcache_line_size : (uint32_t)arm_picache_line_size;
    ml_cpu_info->l1_icache_size = arm_pcache_unified ? arm_pdcache_size : arm_picache_size;
    ml_cpu_info->l1_dcache_size = arm_pdcache_size;

    ml_cpu_info->l2_settings = (arm_processor_id.cache_levels[1].size > 0) ? 1 : 0;
    ml_cpu_info->l2_cache_size = (arm_processor_id.cache_levels[1].size > 0) ? arm_processor_id.cache_levels[1].size : 0xFFFFFFFF;

    ml_cpu_info->l3_settings = (arm_processor_id.cache_levels[2].size > 0) ? 1 : 0;
    ml_cpu_info->l3_cache_size = (arm_processor_id.cache_levels[2].size > 0) ? arm_processor_id.cache_levels[2].size : 0xFFFFFFFF;

    return;
}

/* Called by the platform during UP CPU registration, before publishing it.
 * iOS 6 converts the platform's nanosecond idle latency into absolute time. */
void ml_init_delay_spin_threshold(uint32_t latency_ns)
{
    nanoseconds_to_absolutetime((uint64_t)latency_ns,
                              &current_cpu_datap()->cpu_idle_latency);
}

boolean_t ml_delay_should_spin(uint64_t interval)
{
    uint64_t latency = current_cpu_datap()->cpu_idle_latency;
    return latency != 0 && interval < latency;
}

/*
 * Not right now.
 */
boolean_t ml_at_interrupt_context(void)
{
    boolean_t ret;
    cpu_data_t* datap = current_cpu_datap();
    assert(datap);

    ret = (datap->cpu_interrupt_level) ? TRUE : FALSE;

    return(ret);
}

/**
 * ml_cpu_cache_sharing
 */
uint64_t ml_cpu_cache_sharing(unsigned int level)
{
    if (level == 0)
        return machine_info.max_cpus;
    if (level == 1 && (arm_pdcache_size || arm_picache_size))
        return 1;
    if (level <= MAX_CACHE_DEPTH && arm_processor_id.cache_levels[level - 1].size)
        /* CPU registration currently supports one CPU. Cache size discovery
         * alone does not identify sharing domains on a multiprocessor. */
        return 1;
    return 0;
}

/*
 * ml_phys_read_*.
 */

#define ml_phys_read_write_comb_gen(ret, cast, type, suffix)        \
    ret ml_phys_read ##suffix (type paddr) {                        \
        return (ret)(*(volatile cast*)(phys_to_virt(paddr)));      \
    }                                                               \
    void ml_phys_write ##suffix (type paddr, ret data) {            \
        (*(volatile cast*)(phys_to_virt(paddr))) = (cast)data;      \
    }

ml_phys_read_write_comb_gen(unsigned int, unsigned char, vm_offset_t, _byte)
ml_phys_read_write_comb_gen(unsigned int, unsigned char, addr64_t, _byte_64)

ml_phys_read_write_comb_gen(unsigned int, unsigned short, vm_offset_t, _half)
ml_phys_read_write_comb_gen(unsigned int, unsigned short, addr64_t, _half_64)

ml_phys_read_write_comb_gen(unsigned int, unsigned int, vm_offset_t,)
ml_phys_read_write_comb_gen(unsigned int, unsigned int, addr64_t, _64)
ml_phys_read_write_comb_gen(unsigned int, unsigned int, vm_offset_t, _word)
ml_phys_read_write_comb_gen(unsigned int, unsigned int, addr64_t, _word_64)

ml_phys_read_write_comb_gen(unsigned long long, unsigned long long, vm_offset_t, _double) 
ml_phys_read_write_comb_gen(unsigned long long, unsigned long long, addr64_t, _double_64)

/* ARM has no deferred x86-style TLB shootdown queue. pmap invalidates
 * synchronously with the required barriers (see pmap_flush_tlbs()). */
void handle_pending_TLB_flushes(void)
{
}

/* ARM spin waits do not use the x86 debugger/virtualization timeout policy. */
boolean_t machine_timeout_suspended(void)
{
    return FALSE;
}

/* XNU 2423 slave_machine_init: cpu_machine_init followed by the clock-list
 * initialization (inlined clock_init/clock_oldinit in the reference binary).
 */
void slave_machine_init(void *machine_param)
{
    (void)machine_param;
    cpu_machine_init();
    clock_init();
}
