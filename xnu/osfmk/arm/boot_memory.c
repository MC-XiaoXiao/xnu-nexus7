/* SPDX-License-Identifier: BSD-2-Clause */
#include <arm/boot_memory.h>
#include <pexpert/device_tree.h>
#include <kern/debug.h>
#include <kern/misc_protos.h>

#define BOOT_MEMORY_PAGE 4096U
#define BOOT_MEMORY_RANGES 8U
static struct { uint32_t first, end; } boot_memory[BOOT_MEMORY_RANGES];
static unsigned boot_memory_count;

static uint32_t boot_memory_word(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static void boot_memory_add(uint32_t base, uint32_t bytes,
                            uint32_t ram_base, uint32_t ram_end, uint32_t bootstrap_end)
{
    uint64_t first = base, end = first + bytes;
    unsigned i, j;
    if (!base && !bytes) return; /* Unused framebuffer fixup slot. */
    if (!bytes || end > 0x100000000ULL) panic("invalid boot memory reservation");
    if (first >= ram_end || end <= ram_base) return;
    first &= ~(uint64_t)(BOOT_MEMORY_PAGE-1);
    end = (end + BOOT_MEMORY_PAGE-1) & ~(uint64_t)(BOOT_MEMORY_PAGE-1);
    if (first < ram_base) first = ram_base;
    if (end > ram_end) end = ram_end;
    if (first < bootstrap_end) panic("boot memory reservation overlaps kernel/bootstrap");
    /* Maintain a sorted union, so overlapping reservations count once. */
    for (i=0; i<boot_memory_count && boot_memory[i].end < first; ++i) {}
    for (j=i; j<boot_memory_count && boot_memory[j].first <= end; ++j) {
        if (boot_memory[j].first < first) first = boot_memory[j].first;
        if (boot_memory[j].end > end) end = boot_memory[j].end;
    }
    if (j == i) {
        if (boot_memory_count == BOOT_MEMORY_RANGES) panic("too many boot memory reservations");
        for (unsigned n=boot_memory_count; n>i; --n) boot_memory[n] = boot_memory[n-1];
        ++boot_memory_count;
    } else {
        for (unsigned n=j; n<boot_memory_count; ++n) boot_memory[i+1+n-j] = boot_memory[n];
        boot_memory_count -= j-i-1;
    }
    boot_memory[i].first = (uint32_t)first;
    boot_memory[i].end = (uint32_t)end;
}

void arm_boot_memory_init(uint32_t base, uint32_t bytes, uint32_t bootstrap_end)
{
    DTEntry entry;
    uint64_t end = (uint64_t)base + bytes;
    boot_memory_count = 0;
    if (!bytes || ((base | bytes | bootstrap_end) & (BOOT_MEMORY_PAGE-1)) ||
        end > 0xffffffffULL || bootstrap_end < base || bootstrap_end >= end)
        panic("invalid physical RAM bounds");
    if (DTLookupEntry(NULL, "/chosen/memory-map", &entry) == kSuccess) {
        const char *keys[] = {"Framebuffer", "Reserved"};
        for (unsigned key=0; key<2; ++key) {
            unsigned char *value;
            unsigned size;
            if (DTGetProperty(entry, keys[key], (void **)&value, &size) != kSuccess) continue;
            if (!size || (size & 7) || size > BOOT_MEMORY_RANGES*8 || (!key && size != 8))
                panic("invalid memory-map reservation property");
            for (unsigned at=0; at<size; at+=8)
                boot_memory_add(boot_memory_word(value+at), boot_memory_word(value+at+4),
                                base, (uint32_t)end, bootstrap_end);
        }
    }
    for (unsigned i=0; i<boot_memory_count; ++i)
        kprintf("boot memory reserved: 0x%08x - 0x%08x\n", boot_memory[i].first, boot_memory[i].end);
}

int arm_boot_memory_reserved(uint64_t physical)
{
    for (unsigned i=0; i<boot_memory_count; ++i)
        if (physical >= boot_memory[i].first && physical < boot_memory[i].end) return 1;
    return 0;
}

int arm_boot_memory_reserved_range(uint32_t physical, uint32_t bytes)
{
    uint64_t end = (uint64_t)physical + bytes;
    if (!bytes || end > 0x100000000ULL) return 0;
    for (unsigned i=0; i<boot_memory_count; ++i)
        if (physical >= boot_memory[i].first && end <= boot_memory[i].end) return 1;
    return 0;
}

uint32_t arm_boot_memory_next(uint32_t physical, uint32_t end)
{
    for (unsigned i=0; i<boot_memory_count; ++i)
        if (physical >= boot_memory[i].first && physical < boot_memory[i].end)
            physical = boot_memory[i].end;
    return physical < end ? physical : end;
}

uint32_t arm_boot_memory_available(uint32_t first, uint32_t end)
{
    uint32_t bytes = end > first ? end-first : 0;
    for (unsigned i=0; i<boot_memory_count && first < end; ++i) {
        uint32_t lo = boot_memory[i].first > first ? boot_memory[i].first : first;
        uint32_t hi = boot_memory[i].end < end ? boot_memory[i].end : end;
        if (hi > lo) bytes -= hi-lo;
    }
    return bytes / BOOT_MEMORY_PAGE;
}
