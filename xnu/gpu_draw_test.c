/* The Adreno 320 draws triangles into memory. Without the kernel, without the phone's storage and without changing a voltage.
 * The commands and shaders are Mesa's own (gpu_draw_commands.h); only addresses, corners and colours are ours. Every picture is
 * compared with one that the processor worked out, and everything around it has to stay as it was.
 *  1. A triangle in one colour, right in every pixel.
 *  2. A triangle with a different colour at each corner, within 1 of 255.
 *  3. Two triangles that share an edge which runs through the middle of pixels: each pixel belongs to exactly one.
 *  4. The GPU's cache: moved corners at the same address. Without emptying the cache it may draw the old ones, which is only noted,
 *     with place and value of pixels that are neither background nor the new colour;
 *     with put_invalidate(), as the kernel part does it, they have to be the new ones.
 *  5. The processor writes next to a triangle while the GPU draws it. Only noted: how many of these numbers get lost.
 *  6. 30 triangles, the first ones of those that user/gputest.c draws in iOS.
 *  7. A triangle that reaches beyond the picture, and how long a full picture takes. Differences are only noted.
 *  8. A picture at addresses without a page: reported, by which unit, nothing changed, and the next picture is right.
 *  9. Corners at an address without a page, last, only noted. */
#include "board.h"
#include "gpu.h"
#include "gpu_queue.h"
#include "gpu_run.h"
#include "ramlog.h"
#include "gpu_draw_picture.h"

void flush_all(void);

#define GICD 0x02000000u
#define GICC 0x02002000u
#define HOLES 64 /* pages behind the others, without one in the table */
#define AT(page) (GPU_WINDOW + (page) * 4096)
#define POOL GPU_SLICES
#define POOL_PAGES 128u
#define POOL_WORDS (POOL_PAGES * 1024)
#define COPY 0xE1400000u /* what the pool should be */
#define MAPS (COPY + POOL_PAGES * 4096) /* a byte per pixel: what cover() says, and how often a pixel was drawn */
#define covered ((uint8_t *)MAPS)
#define covered_before (covered + PIXELS)
#define times_drawn (covered + 2 * PIXELS)
_Static_assert(MAPS + 3 * PIXELS <= GPU_SLICES && COPY >= GPU_TABLES + GPU_CLIENTS * GPU_TABLE_BYTES, "the test's own memory");
#define WINDOW_WORDS ((PAGES + HOLES) * 1024)
FAST u32 page_of(u32 n) { return (n * 37 + 11) % POOL_PAGES * 4096; } /* in the pool */

/* ---- interrupts, as in gpu_queue_test.c ---- */
static const u32 lines[] = {GPU_LINE, 102, 243};
#define LINES (sizeof lines / sizeof *lines)
static volatile u32 taken[LINES], ends, errors, elsewhere, number;
static struct fault faults[UNITS];

static void on_irq(void) {
    u32 ack = REG(GICC + 0x0C), id = ack & 0x3ff, n = 0;
    if (id >= 1020) return;
    while (n < LINES && lines[n] != id) n++;
    if (n < LINES && ++taken[n] > 5000) n = LINES; /* a storm */
    if (n == LINES) REG(GICD + 0x180 + id / 32 * 4) = 1u << id % 32;
    else if (!n) {
        u32 status = gpu_interrupt();
        ends += !!(status & INT_FLUSHED);
        errors |= status & INT_ERRORS;
    } else if (protection_interrupt(n - 1, &faults[n - 1])) elsewhere += faults[n - 1].far - AT(PAGES) >= HOLES * 4096;
    REG(GICC + 0x10) = ack;
    __asm__ volatile("dsb");
}

static void lines_on(void) {
    for (u32 i = 0; i < 9; i++) REG(GICD + 0x180 + i * 4) = ~0u;
    for (u32 i = 0; i < LINES; i++) {
        u32 id = lines[i];
        *(volatile uint8_t *)(GICD + 0x400 + id) = 0x80;
        *(volatile uint8_t *)(GICD + 0x800 + id) = 1;
        REG(GICD + 0xC00 + id / 16 * 4) &= ~(2u << id % 16 * 2);
        REG(GICD + 0x280 + id / 32 * 4) = 1u << id % 32;
        REG(GICD + 0x100 + id / 32 * 4) = 1u << id % 32;
    }
    irq_handler = on_irq;
    __asm__ volatile("dsb\n cpsie i\n isb");
}

/* ---- jobs ---- */
static u32 fault_count(void) { return faults[0].count + faults[1].count; }

static void show_faults(void) {
    for (u32 unit = 0; unit < UNITS; unit++)
        say("  unit %u: %u faults, last in context %u, FSR %x FAR %x FSYNR %x %x\n", unit, faults[unit].count, faults[unit].context,
            faults[unit].fsr, faults[unit].far, faults[unit].fsynr0, faults[unit].fsynr1);
}

static void give_up(const char *why) {
    say("job %u, number in memory %x, ends %u, errors %x\n", number, REG(GPU_FENCE), ends, errors);
    show_faults();
    show_state();
    stop(why);
}

static void (*meanwhile)(void); /* what the processor does while the GPU draws */

static int ended(u32 *us) { /* the job, by its interrupt */
    u32 before = ends, start = count(DGT_COUNT), i = 0;
    put_flush(++number);
    go();
    while (ends == before && ++i < 10000) {
        if (meanwhile) meanwhile();
        else wait_us(10);
    }
    *us = (count(DGT_COUNT) - start) / 27 * 4;
    return ends != before && REG(GPU_FENCE) == number;
}

/* ---- memory, and what it should be ---- */
FAST u32 memory(u32 page, u32 word) { return POOL + page_of(page + word / 1024) + word % 1024 * 4; }
FAST u32 wanted(u32 page, u32 word) { return memory(page, word) - POOL + COPY; }
FAST void both(u32 page, u32 word, u32 value) { REG(memory(page, word)) = REG(wanted(page, word)) = value; }

static void clean(void) { /* the picture */
    for (u32 i = 0; i < PIXELS; i++) both(PICTURE_PAGE, i, EMPTY(i));
    watchdog_pet();
}

static void accept(void) { /* the picture as it is, where that is only noted */
    for (u32 i = 0; i < PIXELS; i++) REG(wanted(PICTURE_PAGE, i)) = REG(memory(PICTURE_PAGE, i));
}

static u32 compare(const char *what) {
    u32 wrong = 0, beside = 0;
    for (u32 i = 0; i < POOL_WORDS; i++) {
        u32 is = REG(POOL + i * 4), want = REG(COPY + i * 4);
        if (is == want || wrong++ >= 6) continue;
        u32 page = 0;
        while (page < PAGES && page_of(page) != i / 1024 * 4096) page++;
        if (page - PICTURE_PAGE < PICTURE_PAGES) {
            u32 pixel = (page - PICTURE_PAGE) * 1024 + i % 1024;
            say("  pixel %u, %u is %x, not %x\n", pixel % SIDE, pixel / SIDE, is, want);
        } else say("  page %u, word %u is %x, not %x\n", page, i % 1024, is, want);
    }
    for (u32 i = 0; i < WINDOW_WORDS; i++) beside += REG(GPU_WINDOW + i * 4) != EMPTY(i);
    watchdog_pet();
    if (wrong || beside) say("%s: %u words wrong, %u changed at the untranslated addresses\n", what, wrong, beside);
    return wrong + beside;
}

/* ---- triangles ---- */
static u32 expect(const struct triangle *t, u32 colour) { /* into the copy; how many pixels */
    u32 inside = 0;
    cover(t, covered);
    for (u32 i = 0; i < PIXELS; i++) {
        if (covered[i] == ON_EDGE) stop("a mistake in the test: an edge runs through the middle of a pixel");
        if (covered[i] == OUTSIDE) continue;
        REG(wanted(PICTURE_PAGE, i)) = colour;
        inside++;
    }
    return inside;
}

static void corners(const struct triangle *t) {
    u32 v[CORNER_WORDS];
    make_corners(t, v);
    for (u32 i = 0; i < CORNER_WORDS; i++) both(VERTICES, i, v[i]);
}

enum cache { MESAS, OURS, KEPT }; /* emptied by Mesa's list, by put_invalidate, or not */

static int draw(u32 colour, u32 picture, u32 vertices, enum cache cache, u32 *us) { /* colour 0: the gradient */
    static u32 list[LIST_WORDS];
    u32 words = make_list(colour, AT(LIST), picture, vertices, cache == MESAS, list);
    for (u32 i = 0; i < words; i++) both(LIST, i, list[i]);
    if (cache == OURS) put_invalidate();
    put_word(PKT3(CP_INDIRECT_BUFFER, 2)); put_word(AT(LIST)); put_word(words);
    return ended(us);
}

static u32 good_draw(const char *what, u32 colour, u32 vertices, enum cache cache) {
    u32 us, before = fault_count();
    if (!draw(colour, AT(PICTURE_PAGE), vertices, cache, &us) || errors || fault_count() != before) give_up(what);
    return us;
}

static void plain(const char *what, const struct triangle *t, u32 colour, enum cache cache) {
    corners(t);
    u32 us = good_draw(what, colour, AT(VERTICES), cache), pixels = expect(t, colour_of(colour));
    say("%s: %u pixels expected, %u us\n", what, pixels, us);
    int good = !compare(what);
    check(what, good);
    if (!good) give_up(what); /* the next ones wouldn't say more */
    clean();
}

/* ---- the parts of the test ---- */
static const struct triangle full = {{{0, 0}, {2048, 0}, {0, 2048}}};

static void gradient(void) {
    corners(&steep);
    u32 us = good_draw("gradient", 0, AT(VERTICES), OURS), inside = 0, wrong = 0;
    int e[3], area = edge(steep.corner[0], steep.corner[1], steep.corner[2]), most = 0;
    if (area < 0) area = -area;
    cover(&steep, covered);
    for (u32 i = 0; i < PIXELS; i++) {
        if (covered[i] == OUTSIDE) continue; /* these have to be as before, which compare sees */
        u32 is = REG(memory(PICTURE_PAGE, i));
        weights(&steep, i, e);
        int off = gradient_error(e, area, is), bad = GRADIENT_BAD(off, area);
        if (off > most) most = off;
        inside++;
        if (bad && wrong++ < 6) say("  pixel %u, %u is %x; parts %u %u %u of %u\n", i % SIDE, i / SIDE, is, (u32)e[0], (u32)e[1], (u32)e[2], (u32)area);
        REG(wanted(PICTURE_PAGE, i)) = is;
    }
    say("gradient: %u pixels, %u wrong, at most %u hundredths of a step off, %u us\n", inside, wrong, (u32)most / ((u32)area / 100), us);
    int good = !compare("gradient") && !wrong;
    check("gradient", good);
    if (!good) give_up("gradient");
    clean();
}

static void shared_edge(void) {
    u32 wrong = 0, diagonal = 0;
    for (u32 i = 0; i < PIXELS; i++) times_drawn[i] = 0;
    for (u32 half = 0; half < 2; half++) {
        corners(&halves[half]);
        good_draw("shared edge", 0x1324, AT(VERTICES), OURS);
        cover(&halves[half], covered);
        for (u32 i = 0; i < PIXELS; i++) {
            if (REG(memory(PICTURE_PAGE, i)) != colour_of(0x1324)) continue;
            times_drawn[i]++;
            REG(wanted(PICTURE_PAGE, i)) = colour_of(0x1324);
            wrong += covered[i] == OUTSIDE;
            diagonal += !half && i % SIDE == i / SIDE;
        }
        if (compare("shared edge")) give_up("shared edge");
        clean();
    }
    for (u32 i = 0; i < PIXELS; i++) {
        u32 want = i % SIDE - 32 < 192 && i / SIDE - 32 < 192;
        if (times_drawn[i] != want && wrong++ < 6) say("  pixel %u, %u drawn %u times, not %u\n", i % SIDE, i / SIDE, times_drawn[i], want);
    }
    say("shared edge: %u pixels wrong; of the 192 on it the first triangle got %u\n", wrong, diagonal);
    check("shared edge", !wrong);
    if (failures) give_up("shared edge");
}

/* The pixels that are neither background nor `colour`: how many have the colour of the picture before, how many share a piece of
 * a line with a drawn pixel, and where they are. */
static void odd_pixels(u32 colour, u32 before) {
    u32 all = 0, older = 0, inside_older = 0, shared[4] = {0, 0, 0, 0}, runs = 0, top = SIDE, bottom = 0;
    for (u32 i = 0; i < PIXELS; i++) {
        u32 is = REG(memory(PICTURE_PAGE, i));
        if (is == colour || is == EMPTY(i)) continue;
        all++;
        older += is == before;
        inside_older += covered_before[i] == INSIDE;
        if (i / SIDE < top) top = i / SIDE;
        bottom = i / SIDE;
        for (u32 n = 0; n < 4; n++) { /* 4, 8, 16, 32 pixels */
            u32 size = 4u << n, k = 0;
            while (k < size && REG(memory(PICTURE_PAGE, (i & ~(size - 1)) + k)) != colour) k++;
            shared[n] += k < size;
        }
        if (i % SIDE && REG(memory(PICTURE_PAGE, i - 1)) == is) continue; /* not the first of a run */
        u32 length = 1;
        while ((i + length) % SIDE && REG(memory(PICTURE_PAGE, i + length)) == is) length++;
        if (runs++ < 24) say("  row %u, from %u to %u: %x\n", i / SIDE, i % SIDE, i % SIDE + length - 1, is);
    }
    watchdog_pet();
    if (!all) return;
    say("odd pixels: %u in %u runs, rows %u to %u; %u have the colour before, %u lie in the triangle before\n", all, runs, top, bottom, older, inside_older);
    say("  with a drawn pixel in the same 16 bytes %u, 32 bytes %u, 64 bytes %u, 128 bytes %u\n", shared[0], shared[1], shared[2], shared[3]);
}

static void cache(void) {
    plain("before moving", &again, 0x4231, OURS);
    corners(&moved);
    good_draw("without emptying the cache", 0x3142, AT(VERTICES), KEPT);
    u32 old = 0, new = 0, neither = 0;
    cover(&again, covered_before);
    cover(&moved, covered);
    for (u32 i = 0; i < PIXELS; i++) {
        u32 is = REG(memory(PICTURE_PAGE, i)) == colour_of(0x3142);
        old += is != (covered_before[i] == INSIDE);
        new += is != (covered[i] == INSIDE);
        neither += !is && REG(memory(PICTURE_PAGE, i)) != EMPTY(i);
    }
    say("moved corners without emptying the cache: %s (%u pixels differ from the old triangle, %u from the new one, %u from both colours)\n",
        !old ? "THE OLD TRIANGLE, so the cache matters" : !new ? "the new triangle, so the next part shows nothing about the cache" : "neither triangle",
        old, new, neither);
    odd_pixels(colour_of(0x3142), colour_of(0x4231));
    accept();
    if (compare("without emptying the cache")) give_up("something else changed");
    clean();
    corners(&first);
    good_draw("fill the cache", 0x1234, AT(VERTICES), OURS);
    clean();
    plain("moved corners", &moved, 0x2143, OURS);
}

/* Pixels outside the triangle, but at most 15 away from it in the same row. Each gets a number once while the GPU draws. */
#define BESIDE 8192u
#define NUMBER(i) (0xA5000000u | (i))
static uint16_t beside_at[BESIDE];
static u32 beside_count, beside_next, beside_left;

static void write_beside(void) {
    for (u32 n = 0; n < 4 && beside_left; n++, beside_left--) {
        u32 i = beside_at[beside_next];
        both(PICTURE_PAGE, i, NUMBER(i));
        beside_next = (beside_next + 1) % beside_count;
    }
    __asm__ volatile("dsb");
    (void)count(DGT_COUNT); /* where the emulator delivers interrupts */
}

static void beside(void) {
    cover(&first, covered);
    for (u32 row = 0; row < PIXELS; row += SIDE) { /* its pixels in a row have no gap */
        u32 from = 0, to = SIDE;
        while (from < SIDE && covered[row + from] != INSIDE) from++;
        if (from == SIDE) continue;
        while (covered[row + to - 1] != INSIDE) to--;
        for (u32 x = from < 15 ? 0 : from - 15; x < to + 15 && x < SIDE && beside_count < BESIDE; x++)
            if (x < from || x >= to) beside_at[beside_count++] = (uint16_t)(row + x);
    }
    watchdog_pet();
    corners(&first);
    u32 written = 0, lost = 0, drawn_wrong = 0, most = 0;
    for (u32 round = 0; round < 20; round++) {
        beside_left = beside_count;
        meanwhile = write_beside;
        good_draw("the processor writes beside it", 0x2413, AT(VERTICES), OURS);
        meanwhile = 0;
        written += beside_count - beside_left;
        if (beside_count - beside_left > most) most = beside_count - beside_left;
        expect(&first, colour_of(0x2413));
        for (u32 i = 0; i < PIXELS; i++) {
            u32 is = REG(memory(PICTURE_PAGE, i)), want = REG(wanted(PICTURE_PAGE, i));
            if (is == want) continue;
            if (want == NUMBER(i)) {
                if (lost++ < 6) say("  pixel %u, %u is %x again\n", i % SIDE, i / SIDE, is);
            } else drawn_wrong++;
        }
        accept();
        if (compare("the processor writes beside it")) give_up("something else changed");
        clean();
    }
    say("the processor writes beside the triangle: %u places, %u written in 20 pictures, at most %u in one; %u LOST, %u other pixels wrong\n",
        beside_count, written, most, lost, drawn_wrong);
}

static void varied(void) { /* an edge may run through the middle of a pixel here; such a pixel may have either */
    u32 seed = 1;
    for (u32 round = 0; round < 30; round++) {
        struct triangle t = some_triangle(&seed);
        u32 colour = 0x1111 + (seed >> 8 & 0x3333);
        corners(&t);
        good_draw("varied triangles", colour, AT(VERTICES), OURS);
        cover(&t, covered);
        for (u32 i = 0; i < PIXELS; i++) {
            if (covered[i] == INSIDE || (covered[i] == ON_EDGE && REG(memory(PICTURE_PAGE, i)) == colour_of(colour))) REG(wanted(PICTURE_PAGE, i)) = colour_of(colour);
        }
        if (compare("varied triangles")) {
            say("  triangle %u: %u, %u; %u, %u; %u, %u\n", round, (u32)t.corner[0].x, (u32)t.corner[0].y, (u32)t.corner[1].x, (u32)t.corner[1].y,
                (u32)t.corner[2].x, (u32)t.corner[2].y);
            check("varied triangles", 0);
            give_up("varied triangles");
        }
        clean();
    }
    check("30 varied triangles", 1);
}

static void beyond(void) {
    corners(&full);
    u32 us = good_draw("full picture", 0x4321, AT(VERTICES), OURS), wrong = 0, most = 0, all = 0;
    for (u32 i = 0; i < PIXELS; i++) wrong += REG(memory(PICTURE_PAGE, i)) != colour_of(0x4321);
    accept();
    if (compare("full picture")) give_up("a triangle that reaches beyond the picture changed something else");
    for (u32 i = 0; i < 50; i++) {
        us = good_draw("full pictures", 0x4321, AT(VERTICES), OURS);
        all += us;
        if (us > most) most = us;
    }
    say("a triangle that reaches beyond the picture: %u pixels not drawn; 50 full pictures: %u us each, at most %u\n", wrong, all / 50, most);
    clean();
}

static void no_picture(void) {
    u32 us, before[UNITS] = {faults[0].count, faults[1].count};
    elsewhere = 0;
    corners(&small);
    int done = draw(0x1234, AT(PAGES), AT(VERTICES), OURS, &us);
    u32 all = fault_count() - before[0] - before[1];
    say("a picture without pages: %s after %u us, %u faults from unit 0, %u from unit 1, %u at other addresses\n", done ? "ended" : "NOT ENDED", us,
        faults[0].count - before[0], faults[1].count - before[1], elsewhere);
    show_faults();
    if (!done || errors) give_up("a picture without pages");
    check("reported", all && !elsewhere);
    check("nothing changed", !compare("a picture without pages"));
    if (failures) give_up("a picture without pages");
    plain("after it", &first, 0x3412, OURS);
}

static void no_corners(void) {
    u32 us, before = fault_count();
    elsewhere = 0;
    int done = draw(0x1234, AT(PICTURE_PAGE), AT(PAGES), OURS, &us);
    u32 drawn = 0;
    for (u32 i = 0; i < PIXELS; i++) drawn += REG(memory(PICTURE_PAGE, i)) != EMPTY(i);
    say("only noted, corners without a page: %s after %u us, %u faults, %u at other addresses, errors %x, %u pixels drawn\n",
        done ? "ended" : "NOT ENDED", us, fault_count() - before, elsewhere, errors, drawn);
    show_faults();
    accept();
    check("corners without a page: nothing else changed", !compare("corners without a page"));
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU DRAW TEST START\n");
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
    for (u32 i = 0; i < WINDOW_WORDS; i++) REG(GPU_WINDOW + i * 4) = EMPTY(i);
    REG(GPU_FENCE) = 0;
    for (u32 i = 0; i < 8; i++) ring_pages[i] = GPU_RING + i * 4096;
    fence_cpu = fence_gpu = GPU_FENCE;
    table_clear(0);
    for (u32 n = 0; n < PAGES; n++) table_set(0, AT(n), POOL + page_of(n));
    for (u32 n = 0; n < sizeof shaders / sizeof *shaders; n++)
        for (u32 i = 0; i < shaders[n].count; i++) both(shaders[n].page, i, shaders[n].words[i]);
    clean();
    protection_on(table_of(0));
    table_use(0);
    for (u32 unit = 0; unit < UNITS; unit++) {
        u32 wrong = 0;
        for (u32 n = 0; n < PAGES + HOLES; n++) {
            u32 par = where(unit, 0, AT(n));
            wrong += n < PAGES ? (par & 0xFFFFF001) != POOL + page_of(n) : !(par & 1);
        }
        REG(CTX(unit, 0, FSR)) = REG(CTX(unit, 0, FSR));
        say("unit %u: %u of %u pages wrong\n", unit, wrong, (u32)(PAGES + HOLES));
        check("page table", !wrong);
    }
    if (failures) stop("the page table isn't followed, so nothing more is tried");

    gpu_start(GPU_RING);
    REG(GPU(INT_CLEAR)) = ~0u;
    lines_on();
    plain("first triangle, all commands as Mesa's", &first, 0x1234, MESAS);
    say("clock control %x\n", REG(GPU(0x010)));
    check("Mesa's change of the clock control arrived", REG(GPU(0x010)) == 0xBFFCFFFF);
    gradient();
    shared_edge();
    cache();
    beside();
    varied();
    beyond();
    no_picture();
    no_corners();

    __asm__ volatile("cpsid i\n isb");
    say("interrupts: %u from the GPU, %u and %u from the protection units, for %u jobs\n", taken[0], taken[1], taken[2], number);
    show_state();
    gpu_halt();
    say("GPU DRAW TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    reset();
}
