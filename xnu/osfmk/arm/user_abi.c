#include <arm/user_abi.h>
#include <kern/debug.h>
#include <pexpert/pexpert.h>

static const arm_user_abi_t ios6 = ARM_USER_ABI_IOS6;
static const arm_user_abi_t ios7 = ARM_USER_ABI_IOS7;
#if ARM_USER_DARWIN_DEFAULT == 14
static const arm_user_abi_t *selected = &ios7;
#else
static const arm_user_abi_t *selected = &ios6;
#endif
static int initialized;

/* Called by pmap bootstrap before secondary CPUs or user tasks exist. */
void
arm_user_abi_init(void)
{
	unsigned int generic = ARM_USER_DARWIN_DEFAULT, legacy = ARM_USER_DARWIN_DEFAULT;
	int has_generic, has_legacy;

	if (initialized)
		return;
	has_generic = PE_parse_boot_argn("arm_user_darwin", &generic, sizeof(generic));
	has_legacy = PE_parse_boot_argn("nexus7_user_darwin", &legacy, sizeof(legacy));
	if ((has_generic && generic != 13 && generic != 14) ||
		(has_legacy && legacy != 13 && legacy != 14))
		panic("ARM userspace ABI: Darwin must be 13 (iOS 6) or 14 (iOS 7)");
	if (has_generic && has_legacy && generic != legacy)
		panic("ARM userspace ABI: conflicting Darwin boot arguments");
	selected = (has_generic ? generic : legacy) == 14 ? &ios7 : &ios6;
	initialized = 1;
}

const arm_user_abi_t *
arm_user_abi_get(void)
{
	return selected;
}
