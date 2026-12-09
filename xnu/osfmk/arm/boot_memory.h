/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef ARM_BOOT_MEMORY_H
#define ARM_BOOT_MEMORY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Preserve physical RAM in boot_args while excluding firmware/scanout pages
 * from the VM allocator. The immutable table is populated before VM starts. */
void arm_boot_memory_init(uint32_t base, uint32_t bytes, uint32_t bootstrap_end);
int arm_boot_memory_reserved(uint64_t physical);
int arm_boot_memory_reserved_range(uint32_t physical, uint32_t bytes);
uint32_t arm_boot_memory_next(uint32_t physical, uint32_t end);
uint32_t arm_boot_memory_available(uint32_t first, uint32_t end);
#ifdef __cplusplus
}
#endif
#endif
