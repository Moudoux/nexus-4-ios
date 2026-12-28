/* The kernel's "clean the whole data cache" routines only know the iPhone's level 1 cache; its level 2 cache is a
 * separate device with a driver of its own. Krait's level 2 is an ordinary cache level, so what had moved on to it never
 * reached RAM: pages the kernel had cleared and then handed out uncached got their old contents over the new.
 * Sizes measured by the loader (docs/NOTES.md). */
#include "storage.h"
#include "layout.h"

extern uintptr_t tmr;
static uint32_t flushes, ticks, longest, longest_away, longest_pid, longest_from;

/* In place of all four routines, clean and invalidate. An interrupt in between does no harm. */
void flush_whole_cache(void) {
    uint32_t start = tmr ? dgt() : 0, watch = watch_begin();
    __asm__ volatile("dsb" : : : "memory");
    for (uint32_t set = 0; set < 64; set++)
        for (uint32_t way = 0; way < 4; way++) __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" : : "r"(way << 30 | set << 6));
    __asm__ volatile("dsb");
    for (uint32_t set = 0; set < 2048; set++)
        for (uint32_t way = 0; way < 8; way++) __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" : : "r"(way << 29 | set << 7 | 1 << 1));
    __asm__ volatile("dsb" : : : "memory");
    flushes++;
    uint32_t away = watch_end(watch);
    if (!start) return;
    uint32_t took = dgt() - start;
    ticks += took;
    if (took <= longest) return;
    longest = took;
    longest_away = away;
    longest_pid = process_now();
    longest_from = (uint32_t)__builtin_return_address(0);
}

/* One page of iOS's RAM, clean and invalidate, through the kernel's fixed mapping of all RAM: it doesn't matter which program is
 * running. By address this reaches level 2 as well (Linux does the same on Krait: v7_dma_flush_range). It never loses data,
 * so a page too many does no harm. */
void flush_page(uint32_t physical) {
    uintptr_t at = physical - PHYS + VIRT;
    __asm__ volatile("dsb" : : : "memory");
    for (uint32_t line = 0; line < 4096; line += 64) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(at + line));
    __asm__ volatile("dsb" : : : "memory");
}

void cache_report(void) {
    if (!flushes) return;
    put("[shim] whole cache flushed "); put_number(flushes);
    put(" times, "); put_number(ticks / 6750);
    put(" ms, longest "); put_number(longest * 4 / 27);
    put(" us, of these about "); put_number(longest_away);
    put(" ms without the processor, by process "); put_number(longest_pid);
    put(" from "); put_hex(longest_from);
    put("\n");
}
