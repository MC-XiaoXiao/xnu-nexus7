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
 * Unimplemented stubs.
 */

#include <arm/arch.h>
#include <config_dtrace.h>

#define _genQuoteString(x) #x
#define genString(x) _genQuoteString(x is not implemented.)

#define UNIMPLEMENTED_STUB(Function)            \
    .align 4;                                   \
    .globl Function                         ;   \
    Function:                               ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        nop                                 ;   \
        ldr     r0, ps_ptr_ ##Function      ;   \
        blx     _panic                      ;   \
    ps_ptr_ ##Function:                     ;   \
        .long   panicString_ ##Function     ;   \
    panicString_ ##Function:                ;   \
        .asciz  genString(Function)         ;

#ifndef _ARM_ARCH_7
#undef UNIMPLEMENTED_STUB
#define UNIMPLEMENTED_STUB(Function)            \
    .align 4;                                   \
    .globl Function                         ;   \
    Function:                               ;   \
        ldr     r0, ps_ptr_ ##Function      ;   \
        blx     _panic                      ;   \
    ps_ptr_ ##Function:                     ;   \
        .long   panicString_ ##Function     ;   \
    panicString_ ##Function:                ;   \
        .asciz  genString(Function)         ;
#endif

UNIMPLEMENTED_STUB(_fasttrap_pid_getarg)
UNIMPLEMENTED_STUB(_fasttrap_pid_probe)
UNIMPLEMENTED_STUB(_fasttrap_return_probe)
UNIMPLEMENTED_STUB(_fasttrap_tracepoint_init)
UNIMPLEMENTED_STUB(_fasttrap_tracepoint_install)
UNIMPLEMENTED_STUB(_fasttrap_tracepoint_remove)
UNIMPLEMENTED_STUB(_fasttrap_usdt_getarg)
#if !CONFIG_DTRACE
UNIMPLEMENTED_STUB(_fbt_invop)
#endif
#if !CONFIG_DTRACE
UNIMPLEMENTED_STUB(_fbt_perfCallback)
#endif
#if !CONFIG_DTRACE
UNIMPLEMENTED_STUB(_fbt_provide_module)
#endif
/* Image writer uses these as a byte range, not callable entrypoints.
 * Keep both boundaries page aligned; four ARM pages match INTSTACK_SIZE.
 * The restore stack must survive replacement of normal kernel data. */
.section __HIB,__data
.align 12
.globl _gIOHibernateRestoreStack
_gIOHibernateRestoreStack:
    .space 16384
.globl _gIOHibernateRestoreStackEnd
_gIOHibernateRestoreStackEnd:
.text
UNIMPLEMENTED_STUB(_hibernate_machine_entrypoint)
UNIMPLEMENTED_STUB(_hibernate_restore_phys_page)
#if !CONFIG_DTRACE
UNIMPLEMENTED_STUB(_sdt_invop)
#endif
