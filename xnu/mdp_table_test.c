/* Can the screen show a picture from scattered pages? The display unit's memory protection (screen_table.c), without the kernel, without the
 * phone's storage and without changing a voltage. Everything is in RAM and gone after the reset.
 *  1. The units go on while the bootloader's picture, with this text, is shown; it is in the table at its own address. Both units are
 *     asked in all contexts where every page is.
 *  2. A green picture from scattered pages for 3 s, while the units have to forget the table again and again.
 *  3. 3 s of two pictures in turns, as iOS would: the one that isn't shown moves to other pages each time (green, blue, yellow).
 *  4. An address without a page: which unit reports it is the proof that the screen reads through the table, and which context it uses.
 *     Then back to the text, which has to stay without another fault.
 * The addresses of the pictures are also RAM, and that is painted red. RED on the screen means that the table is ignored; stripes, that
 * a page is wrong or an old one was remembered. Every picture gets brighter from top to bottom. */
#include "board.h"
#include "gpu.h"
#include "layout.h"
#include "ramlog.h"
#include "screen_table.h"

void flush_all(void);

#define MDP 0x05100000u
#define INTR_STATUS (MDP + 0x54)
#define INTR_CLEAR (MDP + 0x58)
#define DMA_P (MDP + 0x90000) /* config, size, address, stride */
#define PRIMARY_VSYNC 0x80u
#define UNDERRUN 0x100u
#define XRGB8888 (1u << 26)

#define PAGES (FB_BYTES / 4096u)
#define PICTURES 3u /* green, blue, yellow */
#define POOL(n) (0xB0400000u + (n) * 0x400000u)
#define SLOT(n) (SCREEN_SLOTS + (n) * SCREEN_SLOT_BYTES)
#define HOLE (SLOT(2) + 0x100000u) /* nothing is mapped from SLOT(2) on */

static volatile u32 *entries[2];
static u32 text_at, text_pages, text_config, text_stride, vsyncs, underruns, faults;

void screen_wait(u32 us) { wait_us(us); }

static u32 scattered(u32 picture, u32 page) { return POOL(picture) + (page * 37 + 11) % PAGES * 4096; }

static u32 look(void) {
    u32 status = REG(INTR_STATUS) & (PRIMARY_VSYNC | UNDERRUN);
    if (!status) return 0;
    REG(INTR_CLEAR) = status;
    __asm__ volatile("dsb");
    vsyncs += (status & PRIMARY_VSYNC) != 0;
    underruns += (status & UNDERRUN) != 0;
    return status;
}

static void next_vsync(void) {
    look();
    for (u32 i = 0; i < 10000; i++) {
        if (look() & PRIMARY_VSYNC) return;
        wait_us(10);
    }
    stop("the screen's vsync doesn't come");
}

static void begin(void) { next_vsync(); vsyncs = underruns = faults = 0; }

static void any_fault(void) {
    struct screen_fault f;
    if (!screen_faulted(&f)) return;
    if (!faults++) say("  fault: unit %u context %u FSR %x FAR %x FSYNR %x\n", f.unit, f.context, f.status, f.address, f.syndrome);
    screen_resume(&f);
}

static void result(const char *what, u32 least) {
    say("%s: %u vsyncs, %u underruns, %u faults\n", what, vsyncs, underruns, faults);
    check(what, vsyncs >= least && !underruns && !faults);
    watchdog_pet();
}

static void show_picture(u32 address, u32 config, u32 stride) { /* taken at the next vsync */
    __asm__ volatile("dsb");
    REG(DMA_P + 0xC) = stride;
    REG(DMA_P) = config;
    REG(DMA_P + 8) = address;
    __asm__ volatile("dsb");
}

static void show_slot(u32 n) { show_picture(SLOT(n), text_config | XRGB8888, FB_WIDTH * 4); }

static void fill(u32 slot, u32 picture) {
    for (u32 i = 0; i < PAGES; i++) entries[slot][i] = scattered(picture, i) | SCREEN_PAGE;
    screen_forget();
}

static void paint(u32 picture) {
    static const u32 colour[PICTURES] = {0x000100, 0x000001, 0x010100};
    for (u32 page = 0; page < PAGES; page++) {
        u32 at = scattered(picture, page);
        for (u32 i = 0; i < 1024; i++) {
            u32 y = (page * 1024 + i) / FB_WIDTH;
            REG(at + i * 4) = colour[picture] * (60 + y * 195 / FB_HEIGHT);
        }
    }
    watchdog_pet();
}

static void ask(const char *what, u32 address, u32 pages, int slot_picture) {
    u32 wrong = 0;
    for (u32 u = 0; u < SCREEN_UNITS; u++)
        for (u32 c = 0; c < SCREEN_CONTEXTS; c++)
            for (u32 i = 0; i < pages; i++) {
                u32 want = slot_picture < 0 ? address + i * 4096 : scattered((u32)slot_picture, i), par = screen_where(u, c, address + i * 4096);
                if (((par & 1) || (par & 0xFFFFF000) != want) && wrong++ < 4)
                    say("  unit %u context %u: %x gives PAR %x, not page %x\n", u, c, address + i * 4096, par, want);
            }
    say("%s: %u of %u answers wrong\n", what, wrong, pages * SCREEN_UNITS * SCREEN_CONTEXTS);
    check(what, !wrong);
}

static void back_to_text(void) {
    show_picture(text_at, text_config, text_stride);
    next_vsync();
}

static void give_up(const char *why) { /* with the text on the screen, untranslated */
    back_to_text();
    screen_units_off();
    stop(why);
}

static void wrong_address(void) {
    u32 seen = 0, good = 0, reports = 0;
    begin();
    show_slot(0);
    next_vsync();
    show_picture(HOLE, text_config | XRGB8888, FB_WIDTH * 4);
    for (u32 round = 0, last = vsyncs; vsyncs < last + 6 && round < 100000; round++) {
        struct screen_fault f;
        look();
        if (vsyncs == last + 3) show_picture(text_at, text_config, text_stride); /* so the last ones end the wrong picture */
        if (screen_faulted(&f)) {
            u32 bit = 1u << (f.unit * 2 + f.context);
            if (!(seen & bit)) say("  unit %u context %u: FSR %x FAR %x FSYNR %x\n", f.unit, f.context, f.status, f.address, f.syndrome);
            seen |= bit;
            reports++;
            good += (f.status >> 1 & 1) && f.address >= HOLE && f.address < HOLE + FB_BYTES + 4096; /* TF, a missing page */
            screen_resume(&f);
        } else wait_us(5);
    }
    say("wrong address: %u reports, %u as they should be, contexts %x (bits: unit 0 context 0, 0 1, 1 0, 1 1), %u underruns\n", reports, good, seen, underruns);
    check("the wrong address is reported", reports && good == reports);

    back_to_text();
    begin();
    for (u32 i = 0; i < 1000; i++) { look(); any_fault(); wait_us(1000); }
    result("back to the text", 50);
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("MDP TABLE TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
    if (!fb) stop("the screen isn't as the bootloader leaves it");
    flush_all(); /* nothing the bootloader left in a cache may land on the table or the pictures */

    text_config = REG(DMA_P);
    text_at = REG(DMA_P + 8);
    text_stride = REG(DMA_P + 0xC);
    text_pages = (text_at % 4096 + FB_HEIGHT * text_stride + 4095) / 4096;
    begin();
    for (u32 i = 0; i < 500; i++) { look(); wait_us(1000); }
    result("before", 25);
    if (failures) stop("the screen has underruns or no vsync before anything was changed");

    screen_clocks = SCREEN_CLOCKS_PA;
    screen_table = SCREEN_TABLE;
    for (u32 u = 0; u < SCREEN_UNITS; u++) screen_unit[u] = SCREEN_UNIT_PA(u);
    say("clocks: AHB_EN %x MAXI_EN %x\n", REG(AHB_EN), REG(MAXI_EN));
    const char *why = screen_clocks_on();
    if (why) stop(why);
    for (u32 u = 0; u < SCREEN_UNITS; u++)
        for (u32 c = 0; c < SCREEN_CONTEXTS; c++) {
            say("unit %u context %u\n", u, c);
            show("  SCTLR", SCREEN_UNIT_PA(u) + (c << 12));
            if (faulted) stop("a unit doesn't answer");
            show("  FSR", SCREEN_UNIT_PA(u) + (c << 12) + 0x20);
            if (faulted) stop("a unit doesn't answer");
        }

    for (u32 at = 0; at < 2 * SCREEN_SLOT_BYTES; at += 4) REG(SCREEN_SLOTS + at) = 0xFF0000; /* red */
    watchdog_pet();
    for (u32 p = 0; p < PICTURES; p++) paint(p);
    u32 red = 0;
    for (u32 at = 0; at < 2 * SCREEN_SLOT_BYTES; at += 4) red += REG(SCREEN_SLOTS + at) != 0xFF0000;
    check("the red pictures are in place", !red);
    watchdog_pet();
    say("the text stays, then: green 3 s, colours in turns 3 s, short disturbance, text. RED: table ignored. Stripes: wrong page\n");

    screen_table_clear();
    u32 first = text_at & ~0xFFFFFu, megabytes = (text_at + FB_HEIGHT * text_stride - 1 - first) / 0x100000 + 1;
    volatile u32 *text = screen_entries(first, megabytes);
    for (u32 n = 0; n < 2; n++) entries[n] = screen_entries(SLOT(n), SCREEN_SLOT_BYTES >> 20);
    if (!text || !entries[0] || !entries[1]) stop("no room in the table");
    for (u32 i = 0; i < megabytes * 256; i++) text[i] = (first + i * 4096) | SCREEN_PAGE;
    for (u32 i = 0; i < PAGES; i++) for (u32 n = 0; n < 2; n++) entries[n][i] = scattered(n, i) | SCREEN_PAGE;

    /* 1 */
    next_vsync();
    why = screen_units_on();
    if (why) stop(why);
    begin();
    ask("the text's pages", text_at & ~0xFFFu, text_pages, -1);
    ask("green's pages", SLOT(0), PAGES, 0);
    ask("blue's pages", SLOT(1), PAGES, 1);
    if (failures) give_up("the table isn't followed, so nothing more is tried");
    for (u32 i = 0; i < 2000; i++) { look(); any_fault(); wait_us(1000); }
    result("the text through the table", 110);
    if (failures) give_up("the screen doesn't run well through the table");

    /* 2 */
    show_slot(0);
    begin();
    u32 dice = 12345, flushes = 0;
    for (u32 start = count(DGT_COUNT); count(DGT_COUNT) - start < 3000 * 6750;) {
        look();
        any_fault();
        dice = dice * 1103515245 + 12345;
        wait_us(dice >> 20); /* up to 4 ms */
        screen_forget();
        flushes++;
    }
    say("the units had to forget %u times\n", flushes);
    result("a picture from scattered pages", 170);

    /* 3 */
    u32 on = 0, picture = 1, changes = 0, longest = 0;
    begin();
    while (vsyncs < 180) {
        u32 start = count(DGT_COUNT);
        fill(on ^ 1, picture);
        u32 took = count(DGT_COUNT) - start;
        if (took > longest) longest = took;
        if (changes % 30 == 0) {
            u32 wrong = 0;
            for (u32 u = 0; u < SCREEN_UNITS; u++)
                for (u32 c = 0; c < SCREEN_CONTEXTS; c++)
                    for (u32 i = 0; i < PAGES; i += 7) wrong += (screen_where(u, c, SLOT(on ^ 1) + i * 4096) & 0xFFFFF001) != scattered(picture, i);
            if (wrong) { say("  change %u: %u pages are old or wrong\n", changes, wrong); failures++; }
        }
        show_slot(on ^= 1);
        next_vsync();
        any_fault();
        changes++;
        if (changes % 20 == 0) picture = (picture + 1) % PICTURES; /* a colour stays for a third of a second, on both sides */
    }
    say("%u changes; filling the table and forgetting took up to %u us\n", changes, longest * 4 / 27);
    result("moving pictures", 180);

    /* 4 */
    wrong_address();
    say("MDP TABLE TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    wait_us(1000000); /* to be read */
    reset();
}
