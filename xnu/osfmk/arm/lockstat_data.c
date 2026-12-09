/* ARM DTrace hook and lockstat storage when the provider is not built.
 * Enabled providers own these definitions in bsd/dev/dtrace/lockstat.c
 * and dtrace_subr.c.
 * Keep the types and probe count from Apple's public kernel lockstat header;
 * exported data must not point at executable panic stubs.
 */
#include <config_dtrace.h>
#if !CONFIG_DTRACE
#define NEED_DTRACE_DEFS 1
#include <../bsd/sys/lockstat.h>

dtrace_id_t lockstat_probemap[LS_NPROBES];
void (*lockstat_probe)(dtrace_id_t, uint64_t, uint64_t,
                       uint64_t, uint64_t, uint64_t);

/* Match sys/dtrace.h and dtrace_subr.c: these are callback slots, not
 * callable functions. With no DTrace provider they remain NULL. */
struct kmod_info;
int (*dtrace_modload)(struct kmod_info *, uint32_t);
int (*dtrace_modunload)(struct kmod_info *);
#endif
