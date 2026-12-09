/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 2006 Apple Computer, Inc. All rights reserved.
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

#ifndef _SYS_CODESIGN_H_
#define _SYS_CODESIGN_H_

#include <sys/types.h>

/* code signing attributes of a process */
#define	CS_VALID		0x0000001	/* dynamically valid */
#define CS_ADHOC		0x0000002	/* ad hoc signed */
#define	CS_HARD			0x0000100	/* don't load invalid pages */
#define	CS_KILL			0x0000200	/* kill process if it becomes invalid */
#define CS_CHECK_EXPIRATION	0x0000400	/* force expiration checking */
#define CS_RESTRICT		0x0000800	/* tell dyld to treat restricted */
#define CS_ENFORCEMENT		0x0001000	/* require enforcement */
#define CS_ALLOWED_MACHO	0x00ffffe
#define CS_EXEC_SET_HARD	0x0100000	/* set CS_HARD on any exec'ed process */
#define CS_EXEC_SET_KILL	0x0200000	/* set CS_KILL on any exec'ed process */
#define CS_EXEC_SET_ENFORCEMENT	0x0400000	/* set CS_ENFORCEMENT on exec */
#define CS_KILLED		0x1000000	/* was killed by kernel for invalidity */

#ifdef KERNEL_PRIVATE
/* The Darwin 13 csops status word predates the current flag assignments. */
#define CS_DARWIN13_EXEC_SET_HARD	0x0001000
#define CS_DARWIN13_EXEC_SET_KILL	0x0002000
#define CS_DARWIN13_KILLED	0x0010000
#define CS_DARWIN13_RESTRICT	0x0020000
struct proc;
__BEGIN_DECLS
int cs_enforcement(struct proc *);
__END_DECLS
#endif

/* csops  operations */
#define	CS_OPS_STATUS		0	/* return status */
#define	CS_OPS_MARKINVALID	1	/* invalidate process */
#define	CS_OPS_MARKHARD		2	/* set HARD flag */
#define	CS_OPS_MARKKILL		3	/* set KILL flag (sticky) */
#define	CS_OPS_PIDPATH		4	/* get executable's pathname */
#define	CS_OPS_CDHASH		5	/* get code directory hash */
#define CS_OPS_PIDOFFSET	6	/* get offset of active Mach-o slice */
#define CS_OPS_ENTITLEMENTS_BLOB 7	/* get entitlements blob */
#define CS_OPS_MARKRESTRICT	8	/* set RESTRICT flag (sticky) */
#define CS_OPS_SET_STATUS	9	/* set codesign flags */
#define CS_OPS_BLOB		10	/* get codesign blob */
#define CS_OPS_IDENTITY		11	/* get codesign identity */

#define CS_OPS_SIGPUP_INSTALL	20
#define CS_OPS_SIGPUP_DROP	21
#define CS_OPS_SIGPUP_VALIDATE	22

struct sigpup_install_table {
	uint64_t data;
	uint64_t length;
	uint64_t path;
};

#ifndef KERNEL

__BEGIN_DECLS

/* code sign operations */
int csops(pid_t pid, unsigned int  ops, void * useraddr, size_t usersize);
/* Verify the process PID and ID version before performing the operation. */
int csops_audittoken(pid_t pid, unsigned int  ops, void * useraddr, size_t usersize, audit_token_t * token);

__END_DECLS

#else /* KERNEL */

struct vnode;
struct cscsr_functions {
	int csr_version;
#define CSCSR_VERSION 1
	int (*csr_validate_header)(const uint8_t *, size_t);
	const void *(*csr_find_file_codedirectory)(struct vnode *,
	    const uint8_t *, size_t, size_t *);
};

__BEGIN_DECLS
void cs_register_cscsr(struct cscsr_functions *);
#ifdef XNU_KERNEL_PRIVATE
void cs_init(void);
int sigpup_install(user_addr_t);
int sigpup_drop(void);
void sigpup_attach_vnode(struct vnode *);
#endif
__END_DECLS

#endif /* KERNEL */

#endif /* _SYS_CODESIGN_H_ */
