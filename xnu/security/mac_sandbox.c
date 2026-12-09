/* SPDX-License-Identifier: BSD-2-Clause
 * Non-enforcing Sandbox syscall compatibility, selected with CONFIG_MACF.
 * A real Sandbox MAC policy always takes precedence in __mac_syscall.
 *
 * Profile initialization and queries follow iLEmu's compatibility boundary.
 * No private policy bytecode is interpreted and no restrictions are installed.
 * With no policy present, extensions use the native libsandbox "invalid"
 * no-token marker. Its native consumer returns handle zero, which has nothing
 * to release. These calls describe an unrestricted kernel, not secure grants.
 * The iOS6 ABI uses 64-bit slots even in ARM32 processes.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc_internal.h>
#include <security/mac_internal.h>

int
mac_sandbox_compat(proc_t p, int call, user_addr_t argument)
{
	u_int64_t request[6] = { 0 };
	const u_int64_t no_handle = 0;
	const char no_token[] = "invalid";
	user_addr_t limit = IS_64BIT_PROCESS(p) ? ~(user_addr_t)0 : 0xffffffffULL;
	size_t slots, bytes, length;
	char text[MAXPATHLEN];
	int error;

	switch (call) {
	case 0: slots = 2; break;
	case 1: slots = 1; break;
	case 2: slots = 6; break;
	case 5: slots = 5; break;
	case 6: case 7: slots = 3; break;
	default: return ENOPOLICY;
	}
	bytes = slots * sizeof(request[0]);
	if (!argument || argument > limit - (bytes - 1))
		return EFAULT;
	error = copyin(argument, request, bytes);
	if (error)
		return error;

	if (call == 0) {
		/* Validate the entire opaque profile without allocating a copy. */
		if (!request[1] || request[1] > 1024 * 1024)
			return EINVAL;
		if (!request[0] || request[0] > limit - (request[1] - 1))
			return EFAULT;
		for (length = 0; length < request[1]; length += bytes) {
			bytes = MIN(sizeof(text), request[1] - length);
			error = copyin((user_addr_t)(request[0] + length), text, bytes);
			if (error)
				return error;
		}
		return 0;
	}

	if (call == 5) {
		if (request[1] > 1 || (request[3] & ~3ULL))
			return EINVAL;
		if (!request[0] || request[0] > limit ||
		    !request[2] || request[2] > limit ||
		    !request[4] || request[4] > limit - (sizeof(no_token) - 1))
			return EFAULT;
		error = copyinstr((user_addr_t)request[0], text, 256, &length);
		if (error)
			return error;
		if (length <= 1)
			return EINVAL;
		error = copyinstr((user_addr_t)request[2], text, sizeof(text), &length);
		if (error)
			return error;
		if (length <= 1 || (request[1] == 0 && text[0] != '/'))
			return EINVAL;
		/* The native issuer allocates a 2048-byte token buffer. */
		return copyout(no_token, (user_addr_t)request[4], sizeof(no_token));
	}

	if (call == 6) {
		if (!request[1] || request[1] > 2048)
			return EINVAL;
		if (!request[0] || request[0] > limit ||
		    !request[2] || request[2] > limit - (sizeof(no_handle) - 1))
			return EFAULT;
		error = copyinstr((user_addr_t)request[0], text,
		                 MIN(sizeof(text), request[1]), &length);
		if (error)
			return error;
		if (length != sizeof(no_token) || strcmp(text, no_token))
			return EINVAL;
		return copyout(&no_handle, (user_addr_t)request[2], sizeof(no_handle));
	}

	if (call == 7) {
		if (request[0] || request[1])
			return EINVAL;
		if (request[2]) {
			if (request[2] > limit)
				return EFAULT;
			error = copyinstr((user_addr_t)request[2], text, sizeof(text), &length);
			if (error)
				return error;
			if (length <= 1 || text[0] != '/')
				return EINVAL;
		}
		return 0;
	}

	if (!request[call == 1 ? 0 : 2] || request[call == 1 ? 0 : 2] > limit)
		return EFAULT;
	error = copyinstr((user_addr_t)request[call == 1 ? 0 : 2], text,
	                 sizeof(text), &length);
	if (error)
		return error;
	if (length <= 1)
		return EINVAL;
	if (call == 1)
		return 0;
	if (request[3] == 1) {
		if (!request[4] || request[4] > limit)
			return EFAULT;
		error = copyinstr((user_addr_t)request[4], text, sizeof(text), &length);
		if (error)
			return error;
	}
	/* No policy is present to deny this operation. */
	if (!request[0] || request[0] > limit - (sizeof(no_handle) - 1))
		return EFAULT;
	return copyout(&no_handle, (user_addr_t)request[0], sizeof(no_handle));
}
