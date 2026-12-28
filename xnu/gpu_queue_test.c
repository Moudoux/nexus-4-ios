/* What the kernel part will rely on and no run has shown yet. Without the kernel, without the phone's storage and without
 * changing a voltage. The memory is where the kernel part will have it (layout.h).
 *  1. Two programs' page tables, and the units' answers for both.
 *  2. The protection units' interrupts, made by hand: writing FSRRESTORE should set the fault bits. Linux only ever writes 0
 *     there, so if nothing happens that is only noted.
 *  3. 1000 jobs, taking turns between the two programs: the same GPU addresses, different pages. Each has to end with the
 *     GPU's interrupt.
 *  4. Writes to addresses without a page: each has to come as an interrupt, land nowhere, and end.
 *  5. A job that waits for a number: it ends when the number comes. One that never comes: the GPU is stuck, gets a reset,
 *     and has to work again.
 *  6. A read from an address without a page, which has to come as an interrupt too, and end. */
#include "board.h"
#include "gpu.h"
#include "gpu_queue.h"
#include "gpu_run.h"
#include "ramlog.h"

void flush_all(void);

#define GICD 0x02000000u
#define GICC 0x02002000u
#define PAGES 64u  /* of each program at GPU_WINDOW; page 0 holds the commands */
#define HOLES 16u  /* pages behind them that don't exist */
#define POOL_PAGES 128u
#define POOL_WORDS (POOL_PAGES * 1024)
#define COPIES 0xE1400000u /* what the pools should be */
#define EMPTY(i) (0xB3000000u | ((i) & 0x3FFFF) << 2) /* as a command: do nothing */
#define WINDOW_WORDS ((PAGES + HOLES) * 1024)

/* The first program's pages are at the start of the GPU's memory, the second one's at its very end. */
static const u32 clients[2] = {0, GPU_CLIENTS - 1};
static u32 pool(u32 who) { return who ? GPU_SLICES + GPU_CLIENTS * GPU_SLICE_BYTES - POOL_PAGES * 4096 : GPU_SLICES; }
static u32 copy(u32 who) { return COPIES + who * 0x100000; }
static u32 page_of(u32 who, u32 n) { return (n * 37 + 11 + who * 5) % POOL_PAGES * 4096; } /* in the pool */

/* ---- interrupts ---- */
static const u32 lines[] = {GPU_LINE, 102, 243, 101, 242}; /* the last two are the units' secure ones, only to see if they come instead */
#define LINES (sizeof lines / sizeof *lines)
static volatile u32 taken[LINES], ends, early, nothing, foreign, errors, number;
static struct fault faults[UNITS];

static void on_irq(void) {
    u32 ack = REG(GICC + 0x0C), id = ack & 0x3ff, n = 0;
    if (id >= 1020) return;
    while (n < LINES && lines[n] != id) n++;
    if (n == LINES) foreign = id;
    else if (++taken[n] > 5000) n = LINES; /* a storm */
    if (n == LINES) REG(GICD + 0x180 + id / 32 * 4) = 1u << id % 32;
    else if (!n) {
        u32 status = gpu_interrupt();
        if (status & INT_FLUSHED) {
            if (REG(GPU_FENCE) != number) early++;
            ends++;
        }
        errors |= status & INT_ERRORS;
        nothing += !status;
    } else nothing += !protection_interrupt(n == 2 || n == 4, &faults[n == 2 || n == 4]);
    REG(GICC + 0x10) = ack;
    __asm__ volatile("dsb");
}

static void lines_on(void) {
    say("interrupt controller %x, %x, mask %x\n", REG(GICD), REG(GICC), REG(GICC + 4));
    for (u32 i = 0; i < 9; i++) REG(GICD + 0x180 + i * 4) = ~0u;
    for (u32 i = 0; i < LINES; i++) {
        u32 id = lines[i], config = GICD + 0xC00 + id / 16 * 4;
        volatile uint8_t *priority = (volatile uint8_t *)(GICD + 0x400 + id), *target = (volatile uint8_t *)(GICD + 0x800 + id);
        say("  line %u: priority %x target %x type %x", id, *priority, *target, REG(config) >> id % 16 * 2 & 3);
        *priority = 0x80;
        *target = 1;
        REG(config) &= ~(2u << id % 16 * 2); /* on as long as the source is (gic_dist_config) */
        REG(GICD + 0x280 + id / 32 * 4) = 1u << id % 32;
        REG(GICD + 0x100 + id / 32 * 4) = 1u << id % 32;
        __asm__ volatile("dsb");
        say(", now %x %x %x, on %u\n", *priority, *target, REG(config) >> id % 16 * 2 & 3, REG(GICD + 0x100 + id / 32 * 4) >> id % 32 & 1);
    }
    irq_handler = on_irq;
    __asm__ volatile("cpsie i\n isb");
}

static void show_lines(void) {
    say("interrupts:");
    for (u32 i = 0; i < LINES; i++) say(" %u: %u,", lines[i], taken[i]);
    say(" with nothing to do %u, others %u\n", nothing, foreign);
}

/* ---- jobs ---- */
static u32 current; /* whose table is in use */
static void use(u32 who) {
    if (current != who) table_use(clients[who]);
    current = who;
}

static void both(u32 who, u32 n, u32 word, u32 value) { /* pool and its copy, by the processor */
    REG(pool(who) + page_of(who, n) + word * 4) = value;
    REG(copy(who) + page_of(who, n) + word * 4) = value;
}

static int ended(u32 before, u32 ms) { /* by the interrupt, not by looking at memory */
    for (u32 i = 0; ends == before && i < ms * 100; i++) wait_us(10);
    return ends != before;
}

static void give_up(const char *why) {
    show_lines();
    say("job %u, number in memory %x, ends %u, errors %x\n", number, REG(GPU_FENCE), ends, errors);
    show_state();
    stop(why);
}

static void finish(const char *what) {
    u32 before = ends;
    put_flush(++number);
    go();
    if (!ended(before, 100)) give_up(what);
    if (REG(GPU_FENCE) != number) wait_us(1000);
    if (REG(GPU_FENCE) != number || errors) give_up(what);
}

static void list_job(u32 who, u32 seed) { /* eight numbers in each of eight pages, by a list in the program's own page 0 */
    u32 at = 0;
    for (u32 i = 0; i < 64; i++) {
        u32 n = 1 + (seed * 8 + i / 8) % (PAGES - 1), word = (seed * 31 + i * 129) % 1024, value = (seed * 64 + i + 1) * 0x9e3779b1u;
        both(who, 0, at++, PKT3(CP_MEM_WRITE, 2));
        both(who, 0, at++, GPU_WINDOW + n * 4096 + word * 4);
        both(who, 0, at++, value);
        REG(copy(who) + page_of(who, n) + word * 4) = value;
    }
    use(who);
    put_word(PKT3(CP_INDIRECT_BUFFER, 2)); put_word(GPU_WINDOW); put_word(at);
    finish("job");
}

static void compare(const char *what) {
    u32 wrong = 0, beside = 0;
    for (u32 who = 0; who < 2; who++)
        for (u32 i = 0; i < POOL_WORDS; i++) {
            u32 is = REG(pool(who) + i * 4), want = REG(copy(who) + i * 4);
            if (is != want && wrong++ < 4) say("  program %u: %x is %x, not %x\n", who, pool(who) + i * 4, is, want);
        }
    for (u32 i = 0; i < WINDOW_WORDS; i++) beside += REG(GPU_WINDOW + i * 4) != EMPTY(i);
    watchdog_pet();
    if (!wrong && !beside) return;
    say("%s: %u words wrong, %u changed at the untranslated addresses\n", what, wrong, beside);
    give_up(what);
}

static void many(const char *what, u32 jobs) { /* a multiple of 100, so that it ends with a comparison */
    static u32 seed;
    u32 before = ends, start = count(DGT_COUNT), compared = 0;
    for (u32 i = 0; i < jobs; i++) {
        list_job(i & 1, ++seed);
        if (i % 100 == 99) {
            u32 t = count(DGT_COUNT);
            compare(what);
            compared += count(DGT_COUNT) - t;
        }
    }
    say("%s: %u jobs, %u interrupts, %u us per job with writing its list\n", what, jobs, ends - before,
        (count(DGT_COUNT) - start - compared) / 27 * 4 / jobs);
    check(what, ends - before == jobs);
    if (failures) give_up("not one interrupt per job");
}

/* ---- the parts of the test ---- */
static void ask(void) {
    u32 wrong = 0, holes = 0;
    for (u32 who = 0; who < 2; who++) {
        table_use(clients[who]);
        u32 slice = GPU_SLICES + clients[who] * GPU_SLICE_BYTES, other = GPU_SLICES + clients[!who] * GPU_SLICE_BYTES;
        for (u32 unit = 0; unit < UNITS; unit++)
            for (u32 c = 0; c < 2; c++) {
                for (u32 i = 0; i < PAGES + 9 + 57; i++) {
                    u32 address, page;
                    if (i < PAGES) { address = GPU_WINDOW + i * 4096; page = pool(who) + page_of(who, i); }
                    else if (i < PAGES + 9) address = page = GPU_RING + (i - PAGES) * 4096; /* and the number behind it */
                    else address = page = i < PAGES + 9 + 56 ? slice + (i - PAGES - 9) * 0x101000 : slice + GPU_SLICE_BYTES - 4096;
                    if (i >= PAGES + 9 && address - slice >= GPU_SLICE_BYTES) continue;
                    u32 par = where(unit, c, address);
                    if (((par & 1) || (par & 0xFFFFF000) != page) && wrong++ < 4)
                        say("  program %u unit %u context %u: %x gives PAR %x, not page %x\n", who, unit, c, address, par, page);
                }
                holes += where(unit, c, GPU_WINDOW + PAGES * 4096) & 1;
                holes += where(unit, c, other) & 1; /* the other program's memory */
                REG(CTX(unit, c, FSR)) = REG(CTX(unit, c, FSR));
            }
    }
    say("two page tables: %u answers wrong, %u of 16 holes reported\n", wrong, holes);
    check("page tables", !wrong && holes == 16);
    table_use(clients[0]);
    current = 0;
}

static void faults_by_hand(void) {
    for (u32 unit = 0; unit < UNITS; unit++) {
        u32 before = taken[1 + unit], secure = taken[3 + unit], seen = faults[unit].count;
        REG(CTX(unit, 0, FSRRESTORE)) = 1u << 1; /* TF, "no page" */
        __asm__ volatile("dsb");
        wait_us(1000);
        u32 left = REG(CTX(unit, 0, FSR));
        say("unit %u, fault made by hand: line %u came %u times, the secure one %u, FSR seen %x, left %x\n", unit, FAULT_LINE(unit),
            taken[1 + unit] - before, taken[3 + unit] - secure, faults[unit].count != seen ? faults[unit].fsr : 0, left);
        REG(CTX(unit, 0, FSR)) = left;
        if (left || taken[3 + unit] != secure) check("  the fault's interrupt", 0);
        else if (taken[1 + unit] == before) say("  making a fault by hand doesn't work, which says nothing about the line\n");
    }
    if (failures) give_up("a fault is there, but its interrupt doesn't come, or as the secure one");
}

static u32 fault_count(void) { return faults[0].count + faults[1].count; }

static void one_fault(const char *what, u32 address) {
    u32 before[UNITS] = {faults[0].count, faults[1].count}, lines_before = taken[1] + taken[2];
    finish(what);
    u32 unit = faults[1].count != before[1];
    const struct fault *f = &faults[unit];
    u32 reported = fault_count() - before[0] - before[1], came = taken[1] + taken[2] - lines_before;
    int good = reported && came && (f->fsr >> 1 & 1) && f->far >> 12 == address >> 12;
    if (good && reported == 1 && came == 1) return;
    say("%s at %x: %u faults, %u interrupts, unit %u FSR %x FAR %x\n", what, address, reported, came, unit, f->fsr, f->far);
    if (good) return; /* more than one is worth knowing, but does no harm */
    give_up("a wrong address isn't reported as it should be");
}

static void wait_for(u32 address, u32 value, u32 mask) { /* as adreno_add_read_cmds: memory, "equals" */
    put_word(PKT3(CP_WAIT_REG_MEM, 5)); put_word(0x13); put_word(address); put_word(value); put_word(mask); put_word(1);
}

static void wrong_writes(void) {
    say("who reports (unit.context):");
    for (u32 i = 0; i < 16; i++) { /* does the unit depend on the address? */
        u32 hole = GPU_WINDOW + PAGES * 4096 + (i < 8 ? i * 0x40 : (i - 8) * 0x1000) + 4, first = faults[1].count;
        put_write(hole, 0xBAD0BAD0);
        one_fault("wrong write", hole);
        u32 unit = faults[1].count != first;
        say(" %u.%u", unit, faults[unit].context);
    }
    say("\nlast: FSR %x FAR %x FSYNR %x %x\n", faults[0].fsr, faults[0].far, faults[0].fsynr0, faults[0].fsynr1);
    compare("after wrong writes");
    check("wrong writes", 1);
    many("after the wrong writes", 100);
}

static void wrong_read(void) {
    both(current, 5, 7, 0x600DCAFE); /* first a read that works */
    wait_for(GPU_WINDOW + 5 * 4096 + 7 * 4, 0x600DCAFE, ~0u);
    finish("right read");
    u32 hole = GPU_WINDOW + PAGES * 4096 + 0x204;
    wait_for(hole, 0, 0); /* whatever it reads will do */
    one_fault("wrong read", hole);
    check("wrong read", 1);
    compare("after the wrong read");
    many("after the wrong read", 100);
}

static void stuck(void) {
    u32 before = ends, word = GPU_WINDOW + 6 * 4096 + 9 * 4;
    use(0);
    both(0, 6, 9, 0);
    wait_for(word, 0x11111111, ~0u);
    put_flush(++number);
    go();
    int soon = ended(before, 20);
    both(0, 6, 9, 0x11111111);
    int then = ended(before, 100);
    say("a job that waits: %s before its number came, %s after\n", soon ? "ended" : "not ended", then ? "ended" : "not ended");
    check("waiting", !soon && then);
    if (failures) give_up("waiting");

    before = ends;
    wait_for(word, 0x22222222, ~0u);
    put_flush(++number);
    go();
    soon = ended(before, 100);
    say("a job that never ends, after 100 ms:\n");
    show_state();
    check("stuck", !soon && REG(GPU_FENCE) != number);
    if (failures) give_up("it should have been stuck");

    say("reset\n");
    __asm__ volatile("cpsid i\n isb");
    gpu_halt();
    gpu_start(GPU_RING);
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            u32 table = REG(CTX(unit, c, TTBR0)), on = REG(CTX(unit, c, SCTLR));
            if (!(on & 1) || (table & 0xFFFFC000) != table_of(clients[0])) {
                say("  unit %u context %u: SCTLR %x TTBR0 %x\n", unit, c, on, table);
                check("the units keep their table", 0);
            }
        }
    both(0, 6, 9, 0x22222222); /* what the old job waited for: it must not come back */
    __asm__ volatile("cpsie i\n isb");
    wait_us(10000);
    check("the old job is gone", REG(GPU_FENCE) != number && ends == before);
    if (failures) give_up("reset");
    many("after the reset", 1000);
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU QUEUE TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
    flush_all(); /* nothing the bootloader left in a cache may land on the tables */

    gpu_on();
    set(AHB_EN, 1u << 6); /* imem_p, which Linux calls mem_iface_clk */
    clear(RESET_AHB, 1u << 8);
    core_clock(&fast);
    protection_clock();
    for (u32 unit = 0; unit < UNITS; unit++) protection_check(unit);
    if (failures) stop("the memory protection doesn't answer as Linux wants, so the GPU gets no memory");
    watchdog_pet();

    for (u32 i = 0; i < POOL_WORDS; i++)
        for (u32 who = 0; who < 2; who++) REG(pool(who) + i * 4) = REG(copy(who) + i * 4) = EMPTY(i);
    for (u32 i = 0; i < WINDOW_WORDS; i++) REG(GPU_WINDOW + i * 4) = EMPTY(i);
    REG(GPU_FENCE) = 0;
    for (u32 i = 0; i < 8; i++) ring_pages[i] = GPU_RING + i * 4096;
    fence_cpu = fence_gpu = GPU_FENCE;
    watchdog_pet();
    u32 start = count(DGT_COUNT);
    for (u32 who = 0; who < 2; who++) {
        u32 slice = GPU_SLICES + clients[who] * GPU_SLICE_BYTES;
        table_clear(clients[who]);
        for (u32 at = 0; at < GPU_SLICE_BYTES; at += 4096) table_set(clients[who], slice + at, slice + at);
        for (u32 n = 0; n < PAGES; n++) table_set(clients[who], GPU_WINDOW + n * 4096, pool(who) + page_of(who, n));
    }
    say("two page tables written in %u us\n", (count(DGT_COUNT) - start) / 27 * 4);
    watchdog_pet();
    protection_on(table_of(clients[0]));
    ask();
    if (failures) stop("the page tables aren't followed, so nothing more is tried");

    lines_on();
    faults_by_hand();
    __asm__ volatile("cpsid i\n isb");
    gpu_start(GPU_RING);
    __asm__ volatile("cpsie i\n isb");
    many("two programs", 1000);
    wrong_writes();
    stuck();
    wrong_read(); /* last, because least is known about it */

    __asm__ volatile("cpsid i\n isb");
    show_lines();
    say("interrupts before their number was in memory: %u\n", early);
    if (!taken[2]) say("NOT SHOWN: line 243, no fault ever came from the second unit\n");
    show_state();
    gpu_halt();
    say("GPU QUEUE TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    reset();
}
