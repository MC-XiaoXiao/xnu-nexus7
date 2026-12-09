/*
 * Copyright (c) 2012 Apple Inc. All rights reserved.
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


#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc_internal.h>
#include <sys/user.h>
#include <sys/file_internal.h>
#include <kern/thread.h>
#include <kern/ast.h>
#include <mach/exception_types.h>
#include <sys/sysproto.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>

/* Descriptor guard backport for original iOS6 SQLite clients.
 * Semantics and EXC_GUARD encoding follow xnu-2422.1.72 kern_guarded.c.
 * Notify from the BSD AST with no descriptor lock or retained fileproc. */

extern kern_return_t task_exception_notify(exception_type_t,
	mach_exception_data_type_t, mach_exception_data_type_t);

int
fd_guard_violation(struct proc *p, int fd, struct fileproc *fp, unsigned int operation)
{
	struct uthread *ut = get_bsdthread_info(current_thread());
	if (!(ut->uu_flag & UT_FDGUARD)) {
		ut->uu_guard_code = ((uint64_t)GUARD_TYPE_FD << 61) |
			((uint64_t)operation << 32) | (uint32_t)fd;
		ut->uu_guard_subcode = fp->f_guard;
		ut->uu_flag |= UT_FDGUARD;
	}
	act_set_astbsd(current_thread());
	printf("[fd-guard] pid=%d fd=%d operation=%x\n", p->p_pid, fd, operation);
	return EPERM;
}

void
fd_guard_userret(struct proc *p)
{
	struct uthread *ut = get_bsdthread_info(current_thread());
	if (ut->uu_flag & UT_FDGUARD) {
		uint64_t code = ut->uu_guard_code, subcode = ut->uu_guard_subcode;
		ut->uu_flag &= ~UT_FDGUARD;
		ut->uu_guard_code = ut->uu_guard_subcode = 0;
		(void)task_exception_notify(EXC_GUARD, code, subcode);
		psignal(p, SIGKILL);
	}
}


#define GUARD_ALL (GUARD_CLOSE | GUARD_DUP | GUARD_SOCKET_IPC | GUARD_FILEPORT)

int
guarded_kqueue_np(struct proc *p, struct guarded_kqueue_np_args *uap, int32_t *retval)
{
	uint64_t guard;
	int error;

	if (!(uap->guardflags & GUARD_DUP) || (uap->guardflags & ~GUARD_ALL))
		return EINVAL;
	error = copyin(uap->guard, &guard, sizeof(guard));
	if (error)
		return error;
	if (!guard)
		return EINVAL;
	return kqueue_body(p, guard, uap->guardflags, retval);
}

int
change_fdguard_np(struct proc *p, struct change_fdguard_np_args *uap,
	__unused int32_t *retval)
{
	uint64_t old_guard = 0, new_guard = 0;
	int error, new_flags = 0, old_flags;
	struct fileproc *fp;

	if (uap->guard && (error = copyin(uap->guard, &old_guard, sizeof(old_guard))))
		return error;
	if (uap->nguard && (error = copyin(uap->nguard, &new_guard, sizeof(new_guard))))
		return error;
	if (uap->fdflagsp && (error = copyin(uap->fdflagsp, &new_flags, sizeof(new_flags))))
		return error;

	proc_fdlock(p);
	error = fp_lookup(p, uap->fd, &fp, 1);
	if (error) {
		proc_fdunlock(p);
		return error;
	}
	if (uap->fdflagsp) {
		old_flags = ((*fdflags(p, uap->fd) & UF_EXCLOSE) ? FD_CLOEXEC : 0) |
			((*fdflags(p, uap->fd) & UF_FORKCLOSE) ? FD_CLOFORK : 0);
		/* Keep the fileproc I/O reference, but never fault under fdlock. */
		proc_fdunlock(p);
		error = copyout(&old_flags, uap->fdflagsp, sizeof(old_flags));
		proc_fdlock(p);
		if (error)
			goto out;
	}
	if (fp->f_guardflags) {
		if (!uap->guard || !uap->guardflags) {
			error = EINVAL;
			goto out;
		}
		if (!old_guard || old_guard != fp->f_guard || uap->guardflags != fp->f_guardflags) {
			error = EPERM;
			goto out;
		}
	} else if (uap->guard || uap->guardflags) {
		error = EINVAL;
		goto out;
	}
	if (uap->nguard) {
		if (!new_guard || !(uap->nguardflags & GUARD_DUP) ||
			(uap->nguardflags & ~GUARD_ALL)) {
			error = EINVAL;
			goto out;
		}
		if (!fp->f_guardflags && fp->f_fglob->fg_type != DTYPE_VNODE &&
			fp->f_fglob->fg_type != DTYPE_PIPE &&
			fp->f_fglob->fg_type != DTYPE_SOCKET &&
			fp->f_fglob->fg_type != DTYPE_KQUEUE) {
			error = ENOTSUP;
			goto out;
		}
		if (fp->f_guardflags & GUARD_CLOSE)
			*fdflags(p, uap->fd) &= ~UF_FORKCLOSE;
		fp->f_guard = new_guard;
		fp->f_guardflags = uap->nguardflags;
		*fdflags(p, uap->fd) |= UF_EXCLOSE |
			(((uap->nguardflags & GUARD_CLOSE) || (new_flags & FD_CLOFORK)) ? UF_FORKCLOSE : 0);
	} else if (uap->nguardflags) {
		error = EINVAL;
	} else if (fp->f_guardflags) {
		fp->f_guard = 0;
		fp->f_guardflags = 0;
		*fdflags(p, uap->fd) = (*fdflags(p, uap->fd) & ~(UF_EXCLOSE | UF_FORKCLOSE)) |
			((new_flags & FD_CLOEXEC) ? UF_EXCLOSE : 0) |
			((new_flags & FD_CLOFORK) ? UF_FORKCLOSE : 0);
	} else {
		error = EINVAL;
	}
out:
	fp_drop(p, uap->fd, fp, 1);
	proc_fdunlock(p);
	return error;
}

