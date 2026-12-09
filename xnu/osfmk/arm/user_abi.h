#ifndef _ARM_USER_ABI_H_
#define _ARM_USER_ABI_H_

#include <stdint.h>
#include <sys/cdefs.h>

__BEGIN_DECLS

/* May be supplied by the build entry point; both ABIs remain in the image. */
#ifndef ARM_USER_DARWIN_DEFAULT
#define ARM_USER_DARWIN_DEFAULT 13
#endif
#if ARM_USER_DARWIN_DEFAULT != 13 && ARM_USER_DARWIN_DEFAULT != 14
#error ARM_USER_DARWIN_DEFAULT must be 13 or 14
#endif

/* Boot-wide ARM32 userspace contract. Kernel and board identity are separate. */
typedef struct arm_user_abi {
	uint32_t darwin_major;
	uint32_t commpage_address;
	uint32_t shared_region_base;
	uint32_t shared_region_size;
	uint32_t user_stack;
	uint32_t nesting_size_min;
	uint32_t cs_blob_limit;
} arm_user_abi_t;

#define ARM_USER_ABI_IOS6 \
	{13, 0xffff1000U, 0x30000000U, 0x10000000U, 0x2fe00000U, \
	 0x00100000U, 1280U * 1024U}
#define ARM_USER_ABI_IOS7 \
	{14, 0xffff4000U, 0x2c000000U, 0x14000000U, 0x2be00000U, \
	 0x00400000U, 2U * 1024U * 1024U}

#if ARM_USER_ABI
void arm_user_abi_init(void);
const arm_user_abi_t *arm_user_abi_get(void);
#else
static inline void arm_user_abi_init(void) {}
static inline const arm_user_abi_t *arm_user_abi_get(void)
{
	static const arm_user_abi_t ios6 = ARM_USER_ABI_IOS6;
	return &ios6;
}
#endif

static inline int arm_user_abi_is_ios7(void)
{
	return arm_user_abi_get()->darwin_major == 14;
}

__END_DECLS

#endif
