/*
 * Copyright (c) 2000-2012 Apple Inc. All rights reserved.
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
#include <sys/codesign.h>
#include <sys/kauth.h>
#include <sys/malloc.h>
#include <sys/sysctl.h>
#include <sys/ubc.h>
#include <sys/ubc_internal.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <kern/assert.h>
#include <kern/locks.h>
#include <libkern/OSAtomic.h>
#include <mach/mach_vm.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>

/* Keep the existing VM initialization and boot-argument policy. */
#if CONFIG_ENFORCE_SIGNED_CODE
extern int cs_enforcement_disable;
#else
extern const int cs_enforcement_disable;
#endif

/* Assumes p (if passed in) is locked with proc_lock(). */
int
cs_enforcement(struct proc *p)
{

	if (!cs_enforcement_disable)
		return 1;
	
	if (p == NULL)
		p = current_proc();

	if (p != NULL && (p->p_csflags & CS_ENFORCEMENT))
		return 1;

	return 0;
}

static lck_grp_t *cs_lockgrp;
static lck_rw_t *SigPUPLock;
static struct {
	struct cscsr_functions *funcs;
	vm_map_offset_t csr_map_base;
	vm_map_size_t csr_map_size;
	uint32_t inuse;
	int disabled;
} csr_state;

SYSCTL_INT(_vm, OID_AUTO, sigpup_disable, CTLFLAG_RW | CTLFLAG_LOCKED,
    &csr_state.disabled, 0, "");

void
cs_init(void)
{
	lck_grp_attr_t *attr;

	if (SigPUPLock != NULL)
		panic("cs_init: signature lock already initialized");
	attr = lck_grp_attr_alloc_init();
	cs_lockgrp = lck_grp_alloc_init("KERNCS", attr);
	SigPUPLock = lck_rw_alloc_init(cs_lockgrp, NULL);
	if (SigPUPLock == NULL)
		panic("cs_init: signature lock allocation failed");
}

void
cs_register_cscsr(struct cscsr_functions *funcs)
{
	if (funcs == NULL || funcs->csr_version < CSCSR_VERSION ||
	    funcs->csr_validate_header == NULL ||
	    funcs->csr_find_file_codedirectory == NULL)
		return;

	/* Registration can precede cs_init(); the provider lives for kernel life. */
	(void) OSCompareAndSwapPtr(NULL, funcs, (void *volatile *)&csr_state.funcs);
}

int
sigpup_install(user_addr_t argsp)
{
	struct sigpup_install_table args;
	struct vnode_attr va;
	vfs_context_t vfs = NULL;
	vnode_t vp = NULL;
	char *buf = NULL;
	memory_object_control_t control;
	vm_map_offset_t map_base = 0;
	vm_map_size_t map_size = 0;
	uint64_t size;
	size_t len;
	int error;

	if (cs_enforcement_disable || csr_state.funcs == NULL)
		return ENOTSUP;

	lck_rw_lock_exclusive(SigPUPLock);
	if (!kauth_cred_issuser(kauth_cred_get())) {
		error = EPERM;
		goto out;
	}
	if (csr_state.csr_map_base != 0 || csr_state.inuse) {
		error = EPERM;
		goto out;
	}
	if (argsp == USER_ADDR_NULL) {
		error = EINVAL;
		goto out;
	}
	if ((error = copyin(argsp, &args, sizeof(args))) != 0)
		goto out;
	if ((uint64_t)(user_addr_t)args.path != args.path) {
		error = EFAULT;
		goto out;
	}
	MALLOC(buf, char *, MAXPATHLEN, M_TEMP, M_WAITOK);
	if (buf == NULL) {
		error = ENOMEM;
		goto out;
	}
	if ((error = copyinstr((user_addr_t)args.path, buf, MAXPATHLEN, &len)) != 0)
		goto out;
	if ((vfs = vfs_context_create(NULL)) == NULL) {
		error = ENOMEM;
		goto out;
	}
	if ((error = vnode_lookup(buf, VNODE_LOOKUP_NOFOLLOW, &vp, vfs)) != 0)
		goto out;
	if (rootvnode == NULL || rootvnode->v_mount != vp->v_mount) {
		error = EPERM;
		goto out;
	}
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_uid);
	VATTR_WANTED(&va, va_data_size);
	if ((error = vnode_getattr(vp, &va, vfs)) != 0)
		goto out;
	if (!VATTR_IS_SUPPORTED(&va, va_uid) ||
	    !VATTR_IS_SUPPORTED(&va, va_data_size)) {
		error = EINVAL;
		goto out;
	}
	if (va.va_uid != 0) {
		error = EPERM;
		goto out;
	}
	size = va.va_data_size;
	/* Reject ranges that cannot survive page rounding in this VM map. */
	if (size == 0 || size > ((vm_map_size_t)-1 & ~((vm_map_size_t)PAGE_MASK))) {
		error = EINVAL;
		goto out;
	}
	control = ubc_getobject(vp, 0);
	if (control == MEMORY_OBJECT_CONTROL_NULL) {
		error = EINVAL;
		goto out;
	}
	map_size = round_page((vm_map_size_t)size);
	if (vm_map_enter_mem_object_control(kernel_map, &map_base, map_size,
	    0, VM_FLAGS_ANYWHERE, control, 0, FALSE, VM_PROT_READ,
	    VM_PROT_READ, VM_INHERIT_DEFAULT) != KERN_SUCCESS) {
		map_base = 0;
		error = EINVAL;
		goto out;
	}
	error = csr_state.funcs->csr_validate_header((const uint8_t *)(uintptr_t)map_base,
	    map_size);
	if (error)
		goto out;

	/* Publish only validated mappings; rollback never re-enters the RW lock. */
	csr_state.csr_map_base = map_base;
	csr_state.csr_map_size = map_size;
	map_base = 0;
out:
	if (map_base != 0)
		(void) mach_vm_deallocate(kernel_map, map_base, map_size);
	lck_rw_unlock_exclusive(SigPUPLock);
	if (buf != NULL)
		FREE(buf, M_TEMP);
	if (vp != NULL)
		(void) vnode_put(vp);
	if (vfs != NULL)
		(void) vfs_context_rele(vfs);
	return error;
}

int
sigpup_drop(void)
{
	int error = 0;

	if (!kauth_cred_issuser(kauth_cred_get()))
		return EPERM;
	lck_rw_lock_exclusive(SigPUPLock);
	if (csr_state.csr_map_base == 0 || csr_state.inuse) {
		error = EINVAL;
	} else {
		(void) mach_vm_deallocate(kernel_map, csr_state.csr_map_base,
		    csr_state.csr_map_size);
		csr_state.csr_map_base = 0;
		csr_state.csr_map_size = 0;
	}
	lck_rw_unlock_exclusive(SigPUPLock);
	return error;
}

void
sigpup_attach_vnode(vnode_t vp)
{
	const void *csblob;
	size_t cslen = 0;
	uintptr_t offset;
	int error = 0;

	if (cs_enforcement_disable || csr_state.funcs == NULL ||
	    csr_state.csr_map_base == 0 || csr_state.disabled)
		return;
	lck_rw_lock_shared(SigPUPLock);
	if (csr_state.csr_map_base == 0 || csr_state.disabled)
		goto out;
	vnode_lock(vp);
	if (rootvnode == NULL || vp->v_mount != rootvnode->v_mount ||
	    (vp->v_flag & VNOCS)) {
		vnode_unlock(vp);
		goto out;
	}
	vnode_unlock(vp);

	csblob = csr_state.funcs->csr_find_file_codedirectory(vp,
	    (const uint8_t *)(uintptr_t)csr_state.csr_map_base,
	    csr_state.csr_map_size, &cslen);
	if (csblob != NULL) {
		offset = (uintptr_t)csblob - (uintptr_t)csr_state.csr_map_base;
		if ((uintptr_t)csblob < (uintptr_t)csr_state.csr_map_base ||
		    offset > csr_state.csr_map_size ||
		    cslen > csr_state.csr_map_size - offset) {
			error = EINVAL;
		} else {
			error = ubc_cs_sigpup_add(vp, (vm_address_t)csblob, cslen);
			if (error == 0)
				OSBitOrAtomic(1, &csr_state.inuse);
		}
	}
	/* Negative caching is safe once the database is pinned for kernel life. */
	if (csr_state.inuse && (error == 0 || error == EEXIST)) {
		vnode_lock(vp);
		vp->v_flag |= VNOCS;
		vnode_unlock(vp);
	}
out:
	lck_rw_unlock_shared(SigPUPLock);
}
