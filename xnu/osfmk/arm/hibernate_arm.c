/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 2004 Apple Computer, Inc. All rights reserved.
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

/* ARM physical memory bank adapter for the Apple hibernation page-list ABI.
 * Retain RAM including kernel/bootstrap pages. Firmware/scanout reservations
 * are holes in the bank list, excluding them from both image and restore scratch.
 */
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <kern/kalloc.h>
#include <arm/cpu_data.h>
#include <arm/boot_memory.h>
#include <kern/misc_protos.h>
#include <IOKit/IOHibernatePrivate.h>

extern unsigned long gPhysBase;
extern uint32_t mem_size;

hibernate_page_list_t *
hibernate_page_list_allocate(boolean_t log)
{
    uint64_t first, end;
    uint32_t pages = 0, count = 0;
    struct { uint32_t first, last, words; } banks[9];
    vm_size_t size;
    hibernate_page_list_t *list;
    hibernate_bitmap_t *bitmap;

    /* Round inward to full physical pages. Use 64-bit arithmetic so a bank
     * ending at 4 GiB does not wrap into a zero-length/low-address bank. */
    first = ((uint64_t)gPhysBase + PAGE_SIZE - 1) >> PAGE_SHIFT;
    end = ((uint64_t)gPhysBase + mem_size) >> PAGE_SHIFT;
    if (end <= first || end > (1ULL << (32 - PAGE_SHIFT)))
        return NULL;
    size = sizeof(*list);
    while (first < end) {
        while (first < end && arm_boot_memory_reserved(first << PAGE_SHIFT)) ++first;
        if (first == end) break;
        uint64_t start = first++;
        while (first < end && !arm_boot_memory_reserved(first << PAGE_SHIFT)) ++first;
        if (count == sizeof(banks)/sizeof(banks[0])) return NULL;
        uint32_t length = (uint32_t)(first-start);
        banks[count].first = (uint32_t)start;
        banks[count].last = (uint32_t)(first-1);
        banks[count].words = (length+31) >> 5;
        size += sizeof(*bitmap) + banks[count].words * sizeof(uint32_t);
        pages += length;
        ++count;
    }
    if (!count) return NULL;
    list = kalloc(size);
    if (list == NULL)
        return NULL;
    list->list_size = size;
    list->page_count = pages;
    list->bank_count = count;
    bitmap = &list->bank_bitmap[0];
    for (uint32_t i=0; i<count; ++i) {
        bitmap->first_page = banks[i].first;
        bitmap->last_page = banks[i].last;
        bitmap->bitmapwords = banks[i].words;
        if (log)
            kprintf("hib bank: 0x%x000 end 0x%xfff\n", bitmap->first_page, bitmap->last_page);
        bitmap = (hibernate_bitmap_t *)&bitmap->bitmap[bitmap->bitmapwords];
    }
    /* As in Apple's allocator, the bitmap payload is initialized by the
     * generic page-list collection phase, not during allocation. */
    return list;
}

/* Same per-CPU ownership rule as Apple's hibernate_i386.c. A normal CPU
 * offline operation must not acquire the hibernation VM queue locks.
 * The image-save setup/resume path owns cpu_hibernate; zero at bootstrap.
 */
void hibernate_vm_lock(void)
{
    if (current_cpu_datap()->cpu_hibernate)
        hibernate_vm_lock_queues();
}

void hibernate_vm_unlock(void)
{
    if (current_cpu_datap()->cpu_hibernate)
        hibernate_vm_unlock_queues();
}

/* ARM has no firmware-owned page-table or runtime-service pages in this
 * configuration. The generic VM pass has already classified all managed
 * pages, so there is no machine-specific set to remove or reserve. */
void hibernate_page_list_setall_machine(hibernate_page_list_t *page_list,
                                        hibernate_page_list_t *page_list_wired,
                                        boolean_t preflight,
                                        uint32_t *pagesOut)
{
    (void)page_list; (void)page_list_wired; (void)preflight; (void)pagesOut;
}

void hibernate_page_list_set_volatile(hibernate_page_list_t *page_list,
                                      hibernate_page_list_t *page_list_wired,
                                      uint32_t *pagesOut)
{
    (void)page_list; (void)page_list_wired; (void)pagesOut;
}

kern_return_t hibernate_processor_setup(IOHibernateImageHeader *header)
{
    if (header == NULL)
        return KERN_INVALID_ARGUMENT;
    current_cpu_datap()->cpu_hibernate = 1;
    header->processorFlags = 0;
    return KERN_SUCCESS;
}

/* ARM boot arguments do not expose EFI runtime services. The generic
 * handoff may still carry a memory-map record, but there is no runtime table
 * to remap on this platform. */
void hibernate_newruntime_map(__unused void *map, __unused vm_size_t map_size,
                              __unused uint32_t system_table_offset)
{
}
