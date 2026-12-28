/* Starts the patched iPhone 4S kernel: takes the payload that build.py put behind
 * us, checks it, copies it to its place and jumps to it.
 * With CHECKS it doesn't jump, but tests what the kernel's patches rely on. */
#include "board.h"
#include "layout.h"
#include "ramlog.h"

struct payload { u32 magic, size, target, hash, entry, boot_args, disk_size, disk_target, disk_hash, spare[7]; };
#define MAGIC 0x35554e58u /* "XNU5" */
#define ATAG_INITRD2 0x54420005u

#define GICD 0x02000000u
#define GICC 0x02002000u
#define DGT_IRQ 17u

void flush_all(void);

/* FNV-1a over words; build.py computes the same. */
static u32 hash(const u32 *p, u32 bytes) {
    u32 h = 0x811c9dc5u;
    for (const u32 *end = p + bytes / 4; p < end; p++) h = (h ^ *p) * 0x01000193u;
    return h;
}

static void copy(u32 *to, const u32 *from, u32 bytes) { /* a multiple of 32 */
    __asm__ volatile("1: ldmia %1!, {r3-r10}\n stmia %0!, {r3-r10}\n subs %2, %2, #32\n bhi 1b\n dsb"
        : "+r"(to), "+r"(from), "+r"(bytes) : : "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "cc", "memory");
}

static u32 since; /* GPT count, for timing the steps */
static u32 ms(void) {
    u32 now = count(GPT_COUNT), d = now - since;
    since = now;
    return d * 1000 / GPT_HZ;
}

/* Copy to its place, with a checksum before and after. */
static void move(const char *name, u32 target, const u32 *from, u32 bytes, u32 want) {
    u32 h = hash(from, bytes);
    say("%s: %u bytes at %x, hash %x, %s, %u ms\n", name, bytes, (u32)from, h, h == want ? "OK" : "WRONG", ms());
    if (h != want) reset();
    copy((u32 *)target, from, bytes);
    h = hash((const u32 *)target, bytes);
    say("%s: copied to %x, hash %x, %s, %u ms\n", name, target, h, h == want ? "OK" : "WRONG", ms());
    if (h != want) reset();
    watchdog_pet();
}

#ifdef CHECKS
/* ---- which private registers fault ---- */
#define TRY(name, op) do { \
    u32 v_ = 0; \
    say(name " "); \
    faulted = 0; probing = 1; \
    __asm__ volatile("mrc p15, " op "\n isb" : "+r"(v_)); \
    probing = 0; \
    if (faulted) say("undefined\n"); else say("%x\n", v_); \
} while (0)

static void registers(void) {
    TRY("ACTLR", "0, %0, c1, c0, 1");
    TRY("A9 c15,c0,0", "0, %0, c15, c0, 0");
    TRY("A9 c15,c0,1", "0, %0, c15, c0, 1");
    TRY("A9 c15,c12,0", "0, %0, c15, c12, 0");
    TRY("PMCR", "0, %0, c9, c12, 0");
    TRY("ID_PFR0", "0, %0, c0, c1, 0");
    TRY("ID_DFR0", "0, %0, c0, c1, 2");
    TRY("ID_MMFR3", "0, %0, c0, c1, 7");
    TRY("ID_ISAR0", "0, %0, c0, c2, 0");
    for (u32 level = 0; level < 2; level++) {
        __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n isb" : : "r"(level << 1));
        u32 v;
        __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(v));
        say("L%u cache %x: %u sets, %u ways, %u byte lines\n", level + 1, v,
            ((v >> 13) & 0x7fff) + 1, ((v >> 3) & 0x3ff) + 1, 16u << (v & 7));
    }
    __asm__ volatile("mcr p15, 2, %0, c0, c0, 0\n isb" : : "r"(0));
}

/* ---- does the DGT interrupt reach us as an IRQ ---- */
static volatile u32 irqs, others, last_ack, last_peek, period;
static void on_irq(void) {
    last_peek = REG(GICC + 0x18);
    u32 ack = REG(GICC + 0x0C);
    if ((ack & 0x3ff) == DGT_IRQ) {
        irqs++;
        last_ack = ack;
        if (period) REG(DGT_MATCH) = count(DGT_COUNT) + period;
        if (irqs >= 1000) REG(GICD + 0x180) = 1u << DGT_IRQ; /* a storm */
    } else others++;
    if ((ack & 0x3ff) < 1020) REG(GICC + 0x10) = ack;
    __asm__ volatile("dsb");
}

static void wait_ms(u32 n) {
    u32 t = count(GPT_COUNT);
    while (count(GPT_COUNT) - t < n * GPT_HZ / 1000) {}
}

static void timer_interrupt(void) {
    show("GICD_ICFGR1", GICD + 0xC04);
    show("GICD_ISENABLER0", GICD + 0x100);
    REG(GICD + 0x180) = 0xffff0000; /* all per-core interrupts off, except the software ones */
    REG(GICD + 0x280) = 1u << DGT_IRQ;
    irq_handler = on_irq;
    for (u32 round = 0; round < 2; round++) {
        irqs = others = 0;
        period = round ? 67500 : 0; /* 10 ms */
        REG(DGT_MATCH) = count(DGT_COUNT) + 67500;
        REG(GICD + 0x100) = 1u << DGT_IRQ;
        __asm__ volatile("dsb\n cpsie i");
        wait_ms(1005);
        __asm__ volatile("cpsid i\n isb");
        REG(GICD + 0x180) = 1u << DGT_IRQ;
        say("%s: %u timer interrupts, %u others, peek %x, ack %x, pending after %x\n",
            round ? "match moved each time (100 expected)" : "match set once (1 expected)",
            irqs, others, last_peek, last_ack, REG(GICD + 0x200));
    }
    irq_handler = 0;
    REG(DGT_MATCH) = 0xffffffff;
}

#else
/* Spare RAM in place of the iPhone's devices. The kernel waits for bit 2 of the
 * serial port's status, "everything sent". */
static void fake_devices(void) {
    for (u32 a = 0; a < 0x10000; a += 4) REG(FAKE_IO + FAKE_AIC + a) = REG(PRAM + a) = 0;
    for (u32 a = 0; a < 0x1000; a += 4) REG(FAKE_IO + FAKE_UART + a) = 0;
    REG(FAKE_IO + FAKE_UART + 0x10) = 6;
}

/* The buffers for iOS's frames: black, and proof that this range is ordinary RAM. */
static void clear_buffers(void) {
    u32 wrong = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 at = 0; at < 2 * FB_BYTES; at += 4) REG(FB_FIRST + at) = pass ? 0 : at ^ 0x5a5a5a5a;
        for (u32 at = 0; at < 2 * FB_BYTES; at += 4) wrong += REG(FB_FIRST + at) != (pass ? 0 : at ^ 0x5a5a5a5a);
        watchdog_pet();
    }
    say("frame buffers at %x: %u words wrong, %u ms\n", FB_FIRST, wrong, ms());
}
#endif

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(30);
    reset_not_off();
    const u32 *tags = find_tags();
    ramlog_init((void *)log_address(tags));
    say("LOADER START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
#ifdef CHECKS
    registers();
    timer_interrupt();
    watchdog_pet();
#endif

    const struct payload *p = (const struct payload *)PAYLOAD;
    const u32 *from = (const u32 *)(p + 1);
    say("payload magic %x, %u bytes for %x\n", p->magic, p->size, p->target);
    if (p->magic != MAGIC || p->size & 31 || p->size > 0x1500000) { say("bad payload\n"); reset(); }
    FOR_TAGS(t, tags)
        if (t[1] == ATAG_INITRD2) say("the bootloader reports a ramdisk at %x, %u bytes\n", t[2], t[3]);
    flush_all(); /* nothing the bootloader left in a cache may land on the copies */
    ms();
    move("kernel", p->target, from, p->size, p->hash);
    if (p->disk_size) {
        if (p->disk_size & 31 || p->disk_size > 0x4000000) { say("bad ramdisk size\n"); reset(); }
        move("ramdisk", p->disk_target, (const u32 *)RAMDISK, p->disk_size, p->disk_hash);
    }
#ifdef CHECKS
    say("LOADER END\n");
    reset();
#else
    fake_devices();
    clear_buffers();
    u32 *log = (u32 *)(SHIM_DATA - VIRT + PHYS);
    log[0] = LOG_MAGIC;
    log[LOG_STAGE / 4] = STAGE_LOADER;
    log[LOG_SCREEN / 4] = (u32)fb;
    say("LOADER END, jumping to %x with boot arguments at %x\n", p->entry, p->boot_args);
    flush_all();
    watchdog_start(20); /* the shim feeds it from the timer */
    ((void (*)(u32))p->entry)(p->boot_args);
#endif
}
