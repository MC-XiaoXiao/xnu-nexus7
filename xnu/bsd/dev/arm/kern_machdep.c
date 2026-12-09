/* HTC HD2 integration/publication changes: Garysss123, 2026-10-04. Original license notices are preserved. */
/*
 * Copyright (c) 2000-2006 Apple Computer, Inc. All rights reserved.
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
/*
 *	Copyright (C) 1990,  NeXT, Inc.
 *
 *	File:	next/kern_machdep.c
 *	Author:	John Seamons
 *
 *	Machine-specific kernel routines.
 */

#include	<sys/types.h>
#include	<mach/machine.h>
#include	<kern/cpu_number.h>
#include	<machine/exec.h>
#include	<machine/machine_routines.h>

/**********************************************************************
 * Routine:	grade_binary()
 *
 * Function:	Rank compatible ARM executable subtypes for the fat loader.
 *		Return zero when the host cannot execute the slice.
 **********************************************************************/
int grade_binary(cpu_type_t exectype, cpu_subtype_t execsubtype)
{
    /* Apple ARM grades distinguish executable compatibility from preference.
     * Rows are host V4T, V6, V5TEJ, XSCALE, V7, V7F, V7S and V7K;
     * columns are the executable CPU_SUBTYPE_ARM values 0 through 12.
     * A zero grade excludes a slice before the Mach-O loader selects it.
     */
    static const unsigned char grades[8][13] = {
        {1,0,0,0,0,2,0,0,0,0,0,0,0},
        {1,0,0,0,0,2,4,3,0,0,0,0,0},
        {1,0,0,0,0,2,0,3,0,0,0,0,0},
        {1,0,0,0,0,2,0,3,4,0,0,0,0},
        {1,0,0,0,0,2,4,3,0,5,0,0,0},
        {1,0,0,0,0,2,4,3,0,5,6,0,0},
        {1,0,0,0,0,2,4,3,0,5,0,6,0},
        {1,0,0,0,0,2,4,3,0,0,0,0,6},
    };
    cpu_subtype_t host = cpu_subtype();

    if (exectype != CPU_TYPE_ARM || host < CPU_SUBTYPE_ARM_V4T ||
        host > CPU_SUBTYPE_ARM_V7K || execsubtype < CPU_SUBTYPE_ARM_ALL ||
        execsubtype > CPU_SUBTYPE_ARM_V7K)
        return 0;
    return grades[host - CPU_SUBTYPE_ARM_V4T][execsubtype];
}

extern void md_prepare_for_shutdown(int, int, char *);

void md_prepare_for_shutdown(__unused int paniced, __unused int howto, __unused char *command)
{
}
