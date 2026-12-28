/* The Adreno 320 through a page table, as iOS's scattered memory needs it. Without the kernel, without the phone's storage
 * and without changing a voltage. Every GPU address used here is also the address of free RAM, so if a unit ignored the
 * table, the GPU would still hit nothing but free RAM; that RAM is checked too, and what lies there does nothing as a command.
 *  1. The processor asks both units, in both contexts, where every page is. Only if all are right does the GPU start.
 *  2. Ring, commands and data lie in scattered pages. The GPU runs a list of commands that crosses a page.
 *  3. Three pages move, the units forget what they remembered, and the same addresses must reach the new pages.
 *  4. The GPU writes to an address without a page: the units must report it, and the write must land nowhere.
 * Both units and both contexts get the same table, because it isn't known which context the GPU's accesses use.
 * Source for the table and the settings: drivers/iommu/msm_iommu.c in reference/mako-kernel (__program_context, sl_4k,
 * msm_iommu_fault_handler), arch/arm/mm/proc-v7-2level.S (PRRR, NMRR). */
#include "board.h"
#include "gpu.h"
#include "gpu_run.h"
#include "ramlog.h"

void flush_all(void);

/* ---- what the GPU sees ---- */
#define RING_AT 0xB2000000u
#define DATA_AT 0xB2100000u
#define DATA_PAGES 64u /* 0, 1: commands; 2: fence; from 3 on: numbers */
#define HOLE (DATA_AT + DATA_PAGES * 4096 + 0x124) /* no page there */

/* ---- where it is ---- */
#define FIRST_LEVEL 0xB0200000u
#define SECOND_LEVEL 0xB0210000u /* one of 1 KB for the ring's megabyte, one for the data's */
#define POOL 0xB0300000u
#define COPY 0xB0400000u /* what the pool should be */
#define POOL_PAGES 128u
#define POOL_WORDS (POOL_PAGES * 1024)
/* If the GPU ever took this for a command, it would be type 2, "do nothing" (the top bits are 10); as an address it is free RAM. */
#define EMPTY(i) (0xB3000000u | ((i) & 0x3FFFF) << 2)

static u32 data_page[DATA_PAGES];

static u32 scattered(u32 i) { return POOL + (i * 37 + 11) % POOL_PAGES * 4096; }

static void map(u32 address, u32 page) {
    u32 second = SECOND_LEVEL + (address >> 20 & 1) * 1024;
    REG(FIRST_LEVEL + (address >> 20) * 4) = second | 1;
    REG(second + (address >> 12 & 0xFF) * 4) = page | SMALL_PAGE;
}

static void ask(const char *what) {
    u32 wrong = 0, holes = 0;
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            for (u32 i = 0; i < 8 + DATA_PAGES; i++) {
                u32 address = i < 8 ? RING_AT + i * 4096 : DATA_AT + (i - 8) * 4096, page = i < 8 ? ring_pages[i] : data_page[i - 8];
                u32 par = where(unit, c, address);
                if (((par & 1) || (par & 0xFFFFF000) != page) && wrong++ < 4)
                    say("  unit %u context %u: %x gives PAR %x, not page %x\n", unit, c, address, par, page);
            }
            u32 par = where(unit, c, HOLE);
            holes += par & 1;
            if (!unit && !c) say("  first page PAR %x, hole PAR %x\n", where(unit, c, DATA_AT), par);
            REG(CTX(unit, c, FSR)) = REG(CTX(unit, c, FSR)); /* in case asking for the hole left a fault */
        }
    say("%s: %u of %u answers wrong, %u of 4 holes reported\n", what, wrong, (8 + DATA_PAGES) * 4, holes);
    check(what, !wrong && holes == 4);
    if (failures) stop("the page table isn't followed, so nothing more is tried");
}

static u32 window(u32 i) { return i < 8192 ? RING_AT + i * 4 : DATA_AT + (i - 8192) * 4; } /* the same addresses without a table */
#define WINDOW_WORDS (8192u + (DATA_PAGES + 4) * 1024)

static void compare(const char *what) {
    u32 wrong = 0, beside = 0;
    for (u32 i = 0; i < POOL_WORDS; i++) {
        int ring = 0;
        for (u32 r = 0; r < 8; r++) ring |= POOL + i / 1024 * 4096 == ring_pages[r];
        if (ring) { i |= 1023; continue; }
        if (REG(POOL + i * 4) != REG(COPY + i * 4) && wrong++ < 4) say("  %x is %x, not %x\n", POOL + i * 4, REG(POOL + i * 4), REG(COPY + i * 4));
    }
    for (u32 i = 0; i < WINDOW_WORDS; i++) beside += REG(window(i)) != EMPTY(i);
    say("%s: %u words wrong, %u changed at the untranslated addresses\n", what, wrong, beside);
    check(what, !wrong && !beside);
    watchdog_pet();
}

static u32 list_at;
static void both(u32 page, u32 word, u32 value) { /* pool and its copy, by the processor */
    REG(data_page[page] + word * 4) = value;
    REG(data_page[page] - POOL + COPY + word * 4) = value;
}
static void list(u32 value) {
    both(list_at / 1024, list_at % 1024, value);
    list_at++;
}

/* Numbers into pages first to last, eight each, by a list of commands that the ring only points to. */
static void numbers(u32 first, u32 last, u32 seed) {
    list_at = 0;
    for (u32 page = first; page <= last; page++)
        for (u32 i = 0; i < 8; i++) {
            u32 word = (page * 131 + i * 129) % 1024, value = (seed + page * 8 + i) * 0x9e3779b1u;
            list(PKT3(CP_MEM_WRITE, 2)); list(DATA_AT + page * 4096 + word * 4); list(value);
            REG(data_page[page] - POOL + COPY + word * 4) = value;
        }
    put_word(PKT3(CP_INDIRECT_BUFFER, 2)); put_word(DATA_AT); put_word(list_at);
    flush_and_wait();
    REG(fence_cpu - POOL + COPY) = REG(fence_cpu);
}

static void wrong_address(void) {
    u32 found = 0;
    put_write(HOLE, 0xBAD0BAD0);
    go();
    for (u32 i = 0; i < 10000 && !found; i++) {
        for (u32 unit = 0; unit < UNITS; unit++)
            for (u32 c = 0; c < 2; c++) found |= (REG(CTX(unit, c, FSR)) != 0) << (unit * 2 + c);
        wait_us(10);
    }
    say("faults seen %x (bits: unit 0 context 0, unit 0 context 1, unit 1 context 0, unit 1 context 1)\n", found);
    u32 good = 0, reports = 0;
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            if (!(found >> (unit * 2 + c) & 1)) continue;
            u32 fsr = REG(CTX(unit, c, FSR)), far = REG(CTX(unit, c, FAR));
            say("  unit %u context %u: FSR %x FAR %x FSYNR %x %x\n", unit, c, fsr, far, REG(CTX(unit, c, FSYNR0)), REG(CTX(unit, c, FSYNR0 + 4)));
            reports++;
            good += (fsr >> 1 & 1) && far >> 12 == HOLE >> 12;
            REG(CTX(unit, c, FSR)) = fsr; /* msm_iommu_fault_handler */
            REG(CTX(unit, c, RESUME)) = 1;
        }
    __asm__ volatile("dsb");
    check("the wrong address is reported", good && good == reports);
    /* Android's driver may reset the GPU after a fault, so going on is good to know but not demanded. */
    int on = finished();
    say("after the fault the GPU %s\n", on ? "goes on" : "doesn't go on");
    if (!on) { show_state(); return; }
    numbers(3, 63, 5000);
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU TABLE TEST START\n");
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

    for (u32 i = 0; i < POOL_WORDS; i++) REG(POOL + i * 4) = REG(COPY + i * 4) = EMPTY(i);
    for (u32 i = 0; i < WINDOW_WORDS; i++) REG(window(i)) = EMPTY(i);
    for (u32 i = 0; i < 4096; i++) REG(FIRST_LEVEL + i * 4) = 0;
    for (u32 i = 0; i < 512; i++) REG(SECOND_LEVEL + i * 4) = 0;
    for (u32 i = 0; i < 8; i++) map(RING_AT + i * 4096, ring_pages[i] = scattered(i));
    for (u32 i = 0; i < DATA_PAGES; i++) map(DATA_AT + i * 4096, data_page[i] = scattered(8 + i));
    fence_cpu = data_page[2];
    fence_gpu = DATA_AT + 2 * 4096;
    watchdog_pet();
    protection_on(FIRST_LEVEL);
    ask("page table");

    gpu_start(RING_AT);
    numbers(3, 63, 1000);
    say("commands in a list of %u words\n", list_at);
    compare("scattered pages");
    if (failures) { show_state(); stop("translated writes went wrong"); }

    /* Two pages change places, one moves to a page that had no address. */
    u32 other = data_page[10];
    data_page[10] = data_page[20];
    data_page[20] = other;
    data_page[30] = scattered(100);
    static const u32 moved[] = {10, 20, 30};
    for (u32 i = 0; i < 3; i++) map(DATA_AT + moved[i] * 4096, data_page[moved[i]]);
    forget();
    ask("moved pages");
    numbers(3, 63, 3000);
    compare("after moving");
    if (failures) { show_state(); stop("the moved pages went wrong"); }

    wrong_address();
    compare("after the wrong address");
    show_state();
    REG(GPU(ME_CNTL)) = 1u << 28; /* stop */
    say("GPU TABLE TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    reset();
}
