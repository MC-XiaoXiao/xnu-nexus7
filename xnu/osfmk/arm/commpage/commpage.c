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
 * ARM commpage support. Time is still broken though, willfix.
 */

#include <mach/mach_types.h>
#include <mach/machine.h>
#include <mach/vm_map.h>
#include <machine/commpage.h>
#include <machine/pmap.h>
#include <kern/processor.h>
#include <vm/vm_map.h>
#include <vm/vm_kern.h>
#include <vm/vm_object.h>
#include <ipc/ipc_port.h>
#include <machine/cpu_capabilities.h>
#include <arm/cpuid.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
#include <arm/user_abi.h>

void *common_page_ptr = NULL;
decl_simple_lock_data(static,commpage_active_cpus_lock)

static void *commpage_addr_of(uintptr_t address)
{
    return (void *)((uintptr_t)common_page_ptr +
                   (address - _COMM_PAGE_BASE_ADDRESS));
}

#if !BOARD_CONFIG_ARMPBA8 && !BOARD_CONFIG_QSD8250_LEO
extern vm_map_t commpage32_map;

/* Publish the same wired VM object through the named commpage submap.
 * Keep a writable kernel alias independent of the current TTBR0 split. */
static void *commpage_allocate(vm_map_t submap, vm_size_t area_used)
{
    vm_offset_t address = 0, zero = 0;
    vm_size_t size = area_used;
    vm_map_entry_t entry;
    ipc_port_t handle;
    kern_return_t kr;
    ppnum_t pn;

    if (submap == VM_MAP_NULL)
        panic("commpage_allocate: missing shared submap");
    kr = vm_map(kernel_map, &address, area_used, 0, VM_FLAGS_ANYWHERE,
                NULL, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
                VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS)
        panic("commpage_allocate: kernel allocation failed");
    kr = vm_map_wire(kernel_map, address, address + area_used,
                     VM_PROT_READ | VM_PROT_WRITE, FALSE);
    if (kr != KERN_SUCCESS)
        panic("commpage_allocate: wiring failed");
    vm_map_lock_read(kernel_map);
    if (!vm_map_lookup_entry(kernel_map, vm_map_trunc_page(address), &entry) ||
        entry->is_sub_map)
        panic("commpage_allocate: missing kernel object");
    vm_object_lock(entry->object.vm_object);
    entry->object.vm_object->copy_strategy = MEMORY_OBJECT_COPY_NONE;
    vm_object_unlock(entry->object.vm_object);
    vm_map_unlock_read(kernel_map);
    kr = mach_make_memory_entry(kernel_map, &size, address,
                                VM_PROT_READ, &handle, NULL);
    if (kr != KERN_SUCCESS || size < area_used)
        panic("commpage_allocate: memory entry failed");
    kr = vm_map_64(submap, &zero, area_used, 0, VM_FLAGS_FIXED,
                   handle, 0, FALSE, VM_PROT_READ, VM_PROT_READ,
                   VM_INHERIT_SHARE);
    ipc_port_release(handle);
    if (kr != KERN_SUCCESS)
        panic("commpage_allocate: shared mapping failed");
    memset((void *)address, 0, area_used);
    pn = pmap_find_phys(kernel_pmap, address);
    if (!pn)
        panic("commpage_allocate: missing wired page");
    pmap_enter(kernel_pmap, _COMM_PAGE_BASE_ADDRESS, pn,
               VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
               0, TRUE);
    /* User ABI comes from the firmware, independently of our kernel version. */
#if ARM_USER_ABI
    unsigned int user_darwin = arm_user_abi_get()->darwin_major;
    vm_offset_t alias = arm_user_abi_get()->commpage_address;
#else
    unsigned int user_darwin = 13;
    if (!PE_parse_boot_argn("arm_user_darwin", &user_darwin, sizeof(user_darwin)))
        PE_parse_boot_argn("nexus7_user_darwin", &user_darwin, sizeof(user_darwin));
    if (user_darwin != 13 && user_darwin != 14)
        panic("commpage: arm_user_darwin must be 13 or 14");
    vm_offset_t alias = user_darwin == 13 ? _COMM_PAGE_IOS6_BASE_ADDRESS :
                                         _COMM_PAGE_IOS7_BASE_ADDRESS;
#endif
    pmap_enter(kernel_pmap, alias, pn,
               VM_PROT_READ, VM_PROT_READ, 0, TRUE);
    printf("[commpage] user Darwin %u alias at 0x%08x\n", user_darwin, (unsigned int)alias);
    return (void *)address;
}
#endif

/* Match the ARM MIDR family table used by the user ABI. Variant and revision
 * do not change the family; unrelated implementers remain unknown. */
static uint32_t commpage_cpu_family(void)
{
    uint32_t midr = arm_processor_id.processor_midr;
    if ((midr >> 24) == 0x61 && !(midr & 0xfff0U))
        return 0x1e2d6381U; /* Apple Swift. */
    if ((midr >> 24) != 0x41)
        return CPUFAMILY_UNKNOWN;
    switch ((midr >> 4) & 0xfffU) {
    case 0x920: case 0x926: return CPUFAMILY_ARM_9;
    case 0xb36: case 0xb76: return CPUFAMILY_ARM_11;
    case 0xc05: return 0xbd1b0ae9U; /* Cortex-A5. */
    case 0xc08: return CPUFAMILY_ARM_13;
    case 0xc09: return CPUFAMILY_ARM_14;
    default: return CPUFAMILY_UNKNOWN;
    }
}

void commpage_update_active_cpus(void)
{
    if(!common_page_ptr)
        return;

    /* Lock the lock and update the global page value */
    simple_lock(&commpage_active_cpus_lock);
    assert(processor_avail_count > 0 && processor_avail_count <= UINT8_MAX);
    *(uint8_t*)commpage_addr_of(_COMM_PAGE_NCPUS) = (uint8_t)processor_avail_count;
    *(uint8_t*)commpage_addr_of(_COMM_PAGE_BASE_ADDRESS + 0x34) = (uint8_t)processor_avail_count;


    /* This ARM port has no SMT: physical and logical online counts match. */
    *(uint8_t*)commpage_addr_of(_COMM_PAGE_BASE_ADDRESS + 0x35) = (uint8_t)processor_avail_count;
    *(uint8_t*)commpage_addr_of(_COMM_PAGE_BASE_ADDRESS + 0x36) = (uint8_t)processor_avail_count;
    /* Done. */
    simple_unlock(&commpage_active_cpus_lock);
}

void commpage_populate(void)
{
    uint64_t ram_size;

#if BOARD_CONFIG_ARMPBA8 || BOARD_CONFIG_QSD8250_LEO
    pmap_create_sharedpage();
    common_page_ptr = (void *)_COMM_PAGE_BASE_ADDRESS;
#else
    common_page_ptr = commpage_allocate(commpage32_map, _COMM_PAGE_AREA_USED);
#endif

    /* Get the ram size */
    ram_size = ml_cpu_cache_size(0);

    /* Start stuffing things into the commonpage. */
    *(uint32_t*)commpage_addr_of(_COMM_PAGE_CPUFAMILY) = commpage_cpu_family();
    *(uint16_t*)commpage_addr_of(_COMM_PAGE_MYSTERY_VALUE) = 3;                /* It's a mystery! */
    unsigned int max_cpus = ml_get_max_cpus();
    assert(max_cpus > 0);
    if (max_cpus > UINT8_MAX)
        max_cpus = UINT8_MAX;
    *(uint32_t*)commpage_addr_of(_COMM_PAGE_CPU_CAPABILITIES) =
        (max_cpus == 1 ? kUP : 0) | (max_cpus << 16);
    *(uint64_t*)commpage_addr_of(_COMM_PAGE_MEMORY_SIZE) = ram_size;           /* Set our ram size */

    /* Update CPU count */
    simple_lock_init(&commpage_active_cpus_lock, 0);
    commpage_update_active_cpus();
    assert(machine_info.physical_cpu <= UINT8_MAX && machine_info.logical_cpu <= UINT8_MAX);
    ml_cpu_info_t cpu_info;
    ml_cpu_get_info(&cpu_info);
    uint32_t cache_cap = 0;
    switch (cpu_info.cache_line_size) {
    case 32: cache_cap = 0x10U; break;
    case 64: cache_cap = 0x20U; break;
    case 128: cache_cap = 0x40U; break;
    }
    *(uint32_t*)commpage_addr_of(_COMM_PAGE_CPU_CAPABILITIES) |= cache_cap;
    *(uint16_t*)commpage_addr_of(_COMM_PAGE_BASE_ADDRESS + 0x26) =
        cache_cap ? (uint16_t)cpu_info.cache_line_size : 0;
    *(uint32_t*)commpage_addr_of(_COMM_PAGE_BASE_ADDRESS + 0x2c) = 1;

    if(*(uint8_t*)commpage_addr_of(_COMM_PAGE_NCPUS) == 0) {
    	panic("commpage number_of_cpus == 0");
    }

    return;
}

void commpage_set_timestamp(uint64_t tbr, uint64_t secs, uint32_t ticks_per_sec)
{
    assert(common_page_ptr);

    /* Update the timestamp value. */
    commpage_timeofday_data_t* tofd = (commpage_timeofday_data_t*)commpage_addr_of(_COMM_PAGE_TIMEOFDAY_DATA);

    tofd->TimeBase = tbr;
    tofd->TimeStamp_sec = secs;
    tofd->TimeBaseTicks_per_sec = 0;

    return;
}
