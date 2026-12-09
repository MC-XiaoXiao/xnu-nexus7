/* ARM32 debug context interfaces; see debug_state.c for implementation provenance. */
#ifndef _ARM_DEBUG_H_
#define _ARM_DEBUG_H_
#include <kern/kern_types.h>
#include <mach/arm/thread_status.h>
#include <kern/zalloc.h>
/* Short-descriptor FSR status is FS[4] at bit 10 plus FS[3:0]. */
static inline int arm_debug_is_fault(unsigned int fsr)
{
    return (fsr & 0x40fU) == 2U;
}
extern zone_t ads_zone;
void arm_debug_init(void);
void arm_debug_set(arm_debug_state_t *state);
void arm_debug_set_cp14(arm_debug_state_t *state);
kern_return_t arm_debug_thread_set(thread_t thread, const arm_debug_state_t *state);
void arm_debug_thread_clear(thread_t thread);
#endif
