/*
 * CDDL HEADER START
 *
 * The contents of this file are subject to the terms of the
 * Common Development and Distribution License, Version 1.0 only
 * (the "License").  You may not use this file except in compliance
 * with the License.
 *
 * You can obtain a copy of the license at usr/src/OPENSOLARIS.LICENSE
 * or http://www.opensolaris.org/os/licensing.
 * See the License for the specific language governing permissions
 * and limitations under the License.
 *
 * When distributing Covered Code, include this CDDL HEADER in each
 * file and include the License file at usr/src/OPENSOLARIS.LICENSE.
 * If applicable, add the following below this CDDL HEADER, with the
 * fields enclosed by brackets "[]" replaced with your own identifying
 * information: Portions Copyright [yyyy] [name of copyright owner]
 *
 * CDDL HEADER END
 */
/*
 * Copyright 2005 Sun Microsystems, Inc.  All rights reserved.
 * Use is subject to license terms.
 */

/* #pragma ident	"@(#)fbt.c	1.15	05/09/19 SMI" */


#include <config_dtrace.h>
#if CONFIG_DTRACE
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/dtrace.h>
#include <sys/dtrace_impl.h>
#include <sys/dtrace_glue.h>
#include <sys/fbt.h>
extern int gIgnoreFBTBlacklist;
static const char * critical_blacklist[] =
{
	"bcopy_phys",
	"console_cpu_alloc", 
	"console_cpu_free", 
	"cpu_IA32e_disable", 
	"cpu_IA32e_enable", 
	"cpu_NMI_interrupt", 
	"cpu_control", 
	"cpu_data_alloc", 
	"cpu_desc_init",
	"cpu_desc_init64", 	
	"cpu_desc_load",
	"cpu_desc_load64", 	
	"cpu_exit_wait", 
	"cpu_info", 
	"cpu_info_count", 
	"cpu_init", 
	"cpu_interrupt", 
	"cpu_machine_init", 
	"cpu_mode_init", 
	"cpu_processor_alloc", 
	"cpu_processor_free", 
	"cpu_signal_handler", 
	"cpu_sleep", 
	"cpu_start", 
	"cpu_subtype", 
	"cpu_thread_alloc", 
	"cpu_thread_halt", 
	"cpu_thread_init", 
	"cpu_threadtype", 
	"cpu_to_processor", 
	"cpu_topology_sort",
	"cpu_topology_start_cpu", 	
	"cpu_type", 
	"cpuid_cpu_display",
	"cpuid_extfeatures",
	"handle_pending_TLB_flushes",
	"hw_compare_and_store",
	"machine_idle_cstate",
	"mca_cpu_alloc",
	"mca_cpu_init",
	"ml_nofault_copy",
	"pmap_cpu_alloc", 
	"pmap_cpu_free", 
	"pmap_cpu_high_map_vaddr", 
	"pmap_cpu_high_shared_remap", 
	"pmap_cpu_init",
	"register_cpu_setup_func",
	"unregister_cpu_setup_func",
	"vstart"
};
#define CRITICAL_BLACKLIST_COUNT (sizeof(critical_blacklist)/sizeof(critical_blacklist[0]))

/*
 * The transitive closure of entry points that can be reached from probe context.
 * (Apart from routines whose names begin with dtrace_).
 */
static const char * probe_ctx_closure[] =
{
	"Debugger",
	"IS_64BIT_PROCESS",
	"OSCompareAndSwap",
	"absolutetime_to_microtime",
	"act_set_astbsd",
	"ast_pending",
	"clock_get_calendar_nanotime_nowait",
	"copyin",
	"copyin_user",
	"copyinstr",
	"copyout",
	"copyoutstr",
	"cpu_number",
	"current_proc",
	"current_processor",
	"current_task",
	"current_thread",
	"debug_enter",
	"find_user_regs",
	"flush_tlb64",
	"get_bsdtask_info",
	"get_bsdthread_info",
	"hw_atomic_and",
	"kauth_cred_get",
	"kauth_getgid",
	"kauth_getuid",
	"kernel_preempt_check",
	"mach_absolute_time",
	"max_valid_stack_address",
	"ml_at_interrupt_context",
	"ml_phys_write_byte_64",
	"ml_phys_write_half_64",
	"ml_phys_write_word_64",
	"ml_set_interrupts_enabled",
	"panic",
	"pmap64_pde",
	"pmap64_pdpt",
	"pmap_find_phys",
	"pmap_get_mapwindow",
	"pmap_pde",
	"pmap_pte",
	"pmap_put_mapwindow",
	"pmap_valid_page",
	"prf",
	"proc_is64bit",
	"proc_selfname",
	"proc_selfpid",
	"proc_selfppid",
	"psignal_lock",
	"rtc_nanotime_load",
	"rtc_nanotime_read",
	"sdt_getargdesc",
	"strlcpy",
	"sync_iss_to_iks_unconditionally",
	"systrace_stub",
	"timer_grab"
};
#define PROBE_CTX_CLOSURE_COUNT (sizeof(probe_ctx_closure)/sizeof(probe_ctx_closure[0]))


static int _cmp(const void *a, const void *b)
{
	return strncmp((const char *)a, *(const char **)b, strlen((const char *)a) + 1);
}

static const void * bsearch(
	register const void *key,
	const void *base0,
	size_t nmemb,
	register size_t size,
	register int (*compar)(const void *, const void *)) {

	register const char *base = base0;
	register size_t lim;
	register int cmp;
	register const void *p;

	for (lim = nmemb; lim != 0; lim >>= 1) {
		p = base + (lim >> 1) * size;
		cmp = (*compar)(key, p);
		if (cmp == 0)
			return p;
		if (cmp > 0) {	/* key > p: move right */
			base = (const char *)p + size;
			lim--;
		}		/* else move left */
	}
	return (NULL);
}

/*
 * Module validation
 */ 
static int
is_module_valid(struct modctl* ctl)
{
	ASSERT(!MOD_FBT_PROBES_PROVIDED(ctl));
	ASSERT(!MOD_FBT_INVALID(ctl));
	
	if (0 == ctl->mod_address || 0 == ctl->mod_size) {
		return FALSE;
	}
	
	if (0 == ctl->mod_loaded) {
	        return FALSE;
	}
	
	if (strstr(ctl->mod_modname, "CHUD") != NULL)
		return FALSE;
	
        /*
	 * If the user sets this, trust they know what they are doing.
	 */
	if (gIgnoreFBTBlacklist)   /* per boot-arg set in fbt_init() */
		return TRUE;

	/*
	 * These drivers control low level functions that when traced
	 * cause problems, especially in the sleep/wake paths.
	 * If somebody really wants to drill in on one of these kexts, then
	 * they can override blacklisting using the boot-arg above.
	 */

	if (strstr(ctl->mod_modname, "AppleACPIEC") != NULL)
		return FALSE;

	if (strstr(ctl->mod_modname, "AppleACPIPlatform") != NULL)
		return FALSE;	

	if (strstr(ctl->mod_modname, "AppleRTC") != NULL)
		return FALSE;

	if (strstr(ctl->mod_modname, "IOACPIFamily") != NULL)
		return FALSE;

	if (strstr(ctl->mod_modname, "AppleIntelCPUPowerManagement") != NULL)
		return FALSE;
	
	if (strstr(ctl->mod_modname, "AppleProfile") != NULL)
		return FALSE;

	if (strstr(ctl->mod_modname, "AppleIntelProfile") != NULL)
		return FALSE;	
	
	

	return TRUE;
}

/*
 * FBT probe name validation
 */
static int
is_symbol_valid(const char* name)
{
	/*
	 * If the user set this, trust they know what they are doing.
	 */
	if (gIgnoreFBTBlacklist)
		return TRUE;
		
	if (LIT_STRNSTART(name, "dtrace_") && !LIT_STRNSTART(name, "dtrace_safe_")) {
		/*
		 * Anything beginning with "dtrace_" may be called
		 * from probe context unless it explitly indicates
		 * that it won't be called from probe context by
		 * using the prefix "dtrace_safe_".
		 */
		return FALSE;
	}
	
	if (LIT_STRNSTART(name, "fasttrap_") ||
	    LIT_STRNSTART(name, "fuword") ||
	    LIT_STRNSTART(name, "suword") ||
	    LIT_STRNEQL(name, "sprlock") ||
	    LIT_STRNEQL(name, "sprunlock") ||
	    LIT_STRNEQL(name, "uread") ||
	    LIT_STRNEQL(name, "uwrite")) {
		return FALSE; /* Fasttrap inner-workings. */
	}
	
	/* ARM exception, translation and probe-context helpers cannot be patched. */
    if (LIT_STRNSTART(name, "fleh_") || LIT_STRNSTART(name, "sleh_") ||
        LIT_STRNSTART(name, "arm_") || LIT_STRNSTART(name, "hw_") ||
        LIT_STRNSTART(name, "cpu_") || LIT_STRNEQL(name, "get_cpu_number") ||
        LIT_STRNEQL(name, "current_cpu_datap"))
        return FALSE;

    if (LIT_STRNSTART(name, "dsmos_")) 
		return FALSE; /* Don't Steal Mac OS X! */
	
        if (LIT_STRNSTART(name, "_dtrace"))
		return FALSE; /* Shims in dtrace.c */
	
	if (LIT_STRNSTART(name, "chud"))
		return FALSE; /* Professional courtesy. */
	
	if (LIT_STRNSTART(name, "hibernate_"))
		return FALSE; /* Let sleeping dogs lie. */

	if (LIT_STRNEQL(name, "_ZNK6OSData14getBytesNoCopyEv"))
		return FALSE;  /* Data::getBytesNoCopy, IOHibernateSystemWake path */
	
	if (LIT_STRNEQL(name, "_ZN9IOService14newTemperatureElPS_") || /* IOService::newTemperature */
	    LIT_STRNEQL(name, "_ZN9IOService26temperatureCriticalForZoneEPS_")) { /* IOService::temperatureCriticalForZone */
		return FALSE; /* Per the fire code */
	}
	
	/*
	 * Place no probes (illegal instructions) in the exception handling path!
	 */
	if (LIT_STRNEQL(name, "t_invop") ||
	    LIT_STRNEQL(name, "enter_lohandler") ||
	    LIT_STRNEQL(name, "lo_alltraps") ||
	    LIT_STRNEQL(name, "kernel_trap") ||
	    LIT_STRNEQL(name, "interrupt") ||		  
	    LIT_STRNEQL(name, "i386_astintr")) {
		return FALSE;
	}
	
	if (LIT_STRNEQL(name, "current_thread") ||
	    LIT_STRNEQL(name, "ast_pending") ||
	    LIT_STRNEQL(name, "fbt_perfCallback") ||
	    LIT_STRNEQL(name, "machine_thread_get_kern_state") ||
	    LIT_STRNEQL(name, "get_threadtask") ||
	    LIT_STRNEQL(name, "ml_set_interrupts_enabled") ||
	    LIT_STRNEQL(name, "dtrace_invop") ||
	    LIT_STRNEQL(name, "fbt_invop") ||
	    LIT_STRNEQL(name, "sdt_invop") ||
	    LIT_STRNEQL(name, "max_valid_stack_address")) {
		return FALSE;
	}
	
	/*
	 * Voodoo.
	 */
	if (LIT_STRNSTART(name, "machine_stack_") ||
	    LIT_STRNSTART(name, "mapping_") ||
	    LIT_STRNEQL(name, "tmrCvt") ||
	    
	    LIT_STRNSTART(name, "tsc_") ||
	    
	    LIT_STRNSTART(name, "pmCPU") ||
	    LIT_STRNEQL(name, "pmKextRegister") ||
	    LIT_STRNEQL(name, "pmMarkAllCPUsOff") ||
	    LIT_STRNEQL(name, "pmSafeMode") ||
	    LIT_STRNEQL(name, "pmTimerSave") ||
	    LIT_STRNEQL(name, "pmTimerRestore") ||
	    LIT_STRNEQL(name, "pmUnRegister") ||
	    LIT_STRNSTART(name, "pms") ||
	    LIT_STRNEQL(name, "power_management_init") ||
	    LIT_STRNSTART(name, "usimple_") ||
	    LIT_STRNSTART(name, "lck_spin_lock") ||
	    LIT_STRNSTART(name, "lck_spin_unlock") ||		  
	    
	    LIT_STRNSTART(name, "rtc_") ||
	    LIT_STRNSTART(name, "_rtc_") ||
	    LIT_STRNSTART(name, "rtclock_") ||
	    LIT_STRNSTART(name, "clock_") ||
	    LIT_STRNSTART(name, "absolutetime_to_") ||
	    LIT_STRNEQL(name, "setPop") ||
	    LIT_STRNEQL(name, "nanoseconds_to_absolutetime") ||
	    LIT_STRNEQL(name, "nanotime_to_absolutetime") ||
	    
	    LIT_STRNSTART(name, "etimer_") ||
	    
	    LIT_STRNSTART(name, "commpage_") ||
	    LIT_STRNSTART(name, "pmap_") ||
	    LIT_STRNSTART(name, "ml_") ||
	    LIT_STRNSTART(name, "PE_") ||
	    LIT_STRNEQL(name, "kprintf") ||
	    LIT_STRNSTART(name, "lapic_") ||
	    LIT_STRNSTART(name, "act_machine") ||
	    LIT_STRNSTART(name, "acpi_")  ||
	    LIT_STRNSTART(name, "pal_")){
		return FALSE;
	}

	/*
         * Avoid machine_ routines. PR_5346750.
         */
        if (LIT_STRNSTART(name, "machine_"))
		return FALSE;
	
	if (LIT_STRNEQL(name, "handle_pending_TLB_flushes"))
		return FALSE;
	
        /*
         * Place no probes on critical routines. PR_5221096
         */
        if (bsearch( name, critical_blacklist, CRITICAL_BLACKLIST_COUNT, sizeof(name), _cmp ) != NULL)
                return FALSE;
	
        /*
	 * Place no probes that could be hit in probe context.
	 */
	if (bsearch( name, probe_ctx_closure, PROBE_CTX_CLOSURE_COUNT, sizeof(name), _cmp ) != NULL) {
		return FALSE;
	}
	
	/*
	 * Place no probes that could be hit on the way to the debugger.
	 */
	if (LIT_STRNSTART(name, "kdp_") ||
	    LIT_STRNSTART(name, "kdb_") ||
	    LIT_STRNSTART(name, "kdbg_") ||
	    LIT_STRNSTART(name, "kdebug_") ||
	    LIT_STRNSTART(name, "kernel_debug") ||
	    LIT_STRNEQL(name, "Debugger") ||
	    LIT_STRNEQL(name, "Call_DebuggerC") ||
	    LIT_STRNEQL(name, "lock_debugger") ||
	    LIT_STRNEQL(name, "unlock_debugger") ||
	    LIT_STRNEQL(name, "SysChoked"))  {
		return FALSE;
	}
	
	
	/*
	 * Place no probes that could be hit on the way to a panic.
	 */
	if (NULL != strstr(name, "panic_") ||
	    LIT_STRNEQL(name, "panic") ||
	    LIT_STRNEQL(name, "preemption_underflow_panic")) {
		return FALSE;
	}
	
	return TRUE;
}



/* Module publication uses the same modctl state machine as XNU's x86 FBT
 * provider. Only Thumb __text symbols may reach the ARM halfword decoder.
 * Bounds below are checked before reading Mach-O commands or symbol tables. */
static int fbt_range(uint64_t start, uint64_t size, uint64_t base, uint64_t length)
{
    return start >= base && start - base <= length &&
        size <= length - (start - base) && start + size <= (1ULL << 32);
}

static int fbt_name_terminated(const char *name, size_t size)
{
    size_t i;
    for (i = 0; i < size; i++)
        if (name[i] == 0)
            return TRUE;
    return FALSE;
}

static void fbt_kernel_symbols(struct modctl *ctl)
{
    struct mach_header *mh = (void *)ctl->mod_address;
    struct segment_command *linkedit = NULL;
    struct symtab_command *symtab = NULL;
    struct load_command *cmd;
    uint64_t low = 0, high = 0, commands;
    unsigned int text_section = 0, section_number = 0, i, j;

    if (ctl->mod_size < sizeof(*mh) || mh->magic != MH_MAGIC ||
        mh->sizeofcmds > ctl->mod_size - sizeof(*mh))
        return;
    commands = (uint64_t)ctl->mod_address + sizeof(*mh) + mh->sizeofcmds;
    cmd = (void *)(mh + 1);
    for (i = 0; i < mh->ncmds; i++) {
        uint64_t at = (uintptr_t)cmd;
        if (at > commands || commands - at < sizeof(*cmd) ||
            cmd->cmdsize < sizeof(*cmd) || cmd->cmdsize > commands - at)
            return;
        if (cmd->cmd == LC_SEGMENT) {
            struct segment_command *seg = (void *)cmd;
            struct section *sections;
            if (cmd->cmdsize < sizeof(*seg) ||
                seg->nsects > (cmd->cmdsize - sizeof(*seg)) / sizeof(struct section))
                return;
            if (!strncmp(seg->segname, SEG_LINKEDIT, sizeof(seg->segname)))
                linkedit = seg;
            sections = (void *)(seg + 1);
            for (j = 0; j < seg->nsects; j++) {
                section_number++;
                if ((!strncmp(seg->segname, SEG_TEXT, sizeof(seg->segname)) ||
                     seg->segname[0] == 0) &&
                    !strncmp(sections[j].sectname, SECT_TEXT, sizeof(sections[j].sectname))) {
                    low = sections[j].addr;
                    high = low + sections[j].size;
                    text_section = section_number;
                }
            }
        } else if (cmd->cmd == LC_SYMTAB) {
            if (cmd->cmdsize < sizeof(*symtab))
                return;
            symtab = (void *)cmd;
        }
        cmd = (void *)((uintptr_t)cmd + cmd->cmdsize);
    }
    if (!linkedit || !symtab || !text_section || low >= high ||
        !fbt_range(low, high - low, ctl->mod_address, ctl->mod_size))
        return;
    if (symtab->symoff < linkedit->fileoff || symtab->stroff < linkedit->fileoff)
        return;
    uint64_t symbols_address = (uint64_t)linkedit->vmaddr + symtab->symoff - linkedit->fileoff;
    uint64_t strings_address = (uint64_t)linkedit->vmaddr + symtab->stroff - linkedit->fileoff;
    if (!fbt_range(symbols_address, (uint64_t)symtab->nsyms * sizeof(struct nlist),
                   linkedit->vmaddr, linkedit->vmsize) ||
        !fbt_range(strings_address, symtab->strsize, linkedit->vmaddr, linkedit->vmsize))
        return;
    struct nlist *symbols = (void *)(uintptr_t)symbols_address;
    const char *strings = (void *)(uintptr_t)strings_address;
    for (i = 0; i < symtab->nsyms; i++) {
        struct nlist *symbol = &symbols[i];
        unsigned int type = symbol->n_type & (N_TYPE | N_EXT);
        unsigned int index = symbol->n_un.n_strx;
        if ((type != (N_SECT | N_EXT) && type != (N_ABS | N_EXT)) ||
            symbol->n_sect != text_section || !(symbol->n_desc & N_ARM_THUMB_DEF) ||
            !index || index >= symtab->strsize)
            continue;
        const char *name = strings + index;
        if (!fbt_name_terminated(name, symtab->strsize - index))
            continue;
        if (*name == '_')
            name++;
        uintptr_t start = symbol->n_value & ~(uintptr_t)1;
        if (!*name || start < low || start >= high ||
            (MOD_IS_MACH_KERNEL(ctl) && !is_symbol_valid(name)))
            continue;
        fbt_provide_probe(ctl, ctl->mod_modname, name,
                          (machine_inst_t *)start, (machine_inst_t *)(uintptr_t)(high & ~1ULL));
    }
}

static void fbt_user_symbols(struct modctl *ctl)
{
    dtrace_module_symbols_t *symbols = ctl->mod_user_symbols;
    uint64_t i;
    if (!symbols)
        return;
    for (i = 0; i < symbols->dtmodsyms_count; i++) {
        dtrace_symbol_t *symbol = &symbols->dtmodsyms_symbols[i];
        const char *name = symbol->dtsym_name;
        uint64_t start = symbol->dtsym_addr & ~1ULL;
        if (!fbt_name_terminated(name, sizeof(symbol->dtsym_name)) ||
            !fbt_range(start, symbol->dtsym_size, ctl->mod_address, ctl->mod_size))
            continue;
        if (*name == '_')
            name++;
        if (!*name || !symbol->dtsym_size ||
            (MOD_IS_MACH_KERNEL(ctl) && !is_symbol_valid(name)))
            continue;
        fbt_provide_probe(ctl, ctl->mod_modname, name,
                          (machine_inst_t *)(uintptr_t)start,
                          (machine_inst_t *)(uintptr_t)((start + symbol->dtsym_size) & ~1ULL));
    }
}

extern int dtrace_kernel_symbol_mode;
void fbt_provide_module(void *arg, struct modctl *ctl)
{
    (void)arg;
    ASSERT(ctl != NULL);
    ASSERT(dtrace_kernel_symbol_mode != DTRACE_KERNEL_SYMBOLS_NEVER);
    lck_mtx_assert(&mod_lock, LCK_MTX_ASSERT_OWNED);
    if (MOD_FBT_DONE(ctl))
        return;
    if (!is_module_valid(ctl)) {
        ctl->mod_flags |= MODCTL_FBT_INVALID;
        return;
    }
    if (MOD_HAS_KERNEL_SYMBOLS(ctl)) {
        fbt_kernel_symbols(ctl);
        ctl->mod_flags |= MODCTL_FBT_PROBES_PROVIDED;
    } else if (MOD_HAS_USERSPACE_SYMBOLS(ctl)) {
        fbt_user_symbols(ctl);
        ctl->mod_flags |= MODCTL_FBT_PROBES_PROVIDED;
    }
}
#endif /* CONFIG_DTRACE */

