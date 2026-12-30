/* The Nexus 4's three buttons, on the power chip PM8921: the power key has a line of its own, the volume buttons are on the
 * chip's keypad controller. A kernel thread asks for their state, writes every press to the log and
 * keeps the last changes for user/touchd.c, so that a short press isn't lost while iOS is busy.
 *
 * Sources, all in reference/mako-kernel: drivers/input/keyboard/pmic8xxx-keypad.c (order and values), drivers/mfd/pm8xxx-irq.c (present
 * state of a line), drivers/gpio/pm8xxx-gpio.c (pins), drivers/input/misc/pmic8xxx-pwrkey.c, lge/mako/board-mako-pmic.c.
 * docs/NOTES.md, "Buttons: reading", has the line numbers. */
#include "storage.h"
#include "buttons.h"
#include "battery.h"

typedef uint32_t u32;
#define sleep_ms ((void (*)(u32))0x80328fd1)
#define delay_us ((void (*)(u32))0x80329111)
#define thread_start ((int (*)(void (*)(void *, int), void *, void **))0x80042c15)

enum { POWER_KEY = 0x01C, RESET_ACTION = 0x01E, HARD_RESET = 0x01F, SLEEP_CONTROL = 0x10A, /* the last three are only read */
       KEYPAD = 0x148, SCAN = 0x149, NEWEST = 0x14B, OLDER = 0x14C, PIN_1 = 0x150, LINE_BLOCK = 0x1C0, LINE_STATE = 0x1C3 };
#define KEYPAD_ON 0x80u
#define SCAN_SETTING 0xACu /* 15 ms debounce, 32 ms pause, row held for 2 cycles of 32 kHz */
#define READING 1u
#define ROWS_READ 5 /* never fewer, although there is one */
#define COLUMNS 5
#define ROW_PIN 9
#define LINES_MOST 200

static uint8_t history[BUTTON_CHANGES];
static u32 longest_round;
static u32 changes, pressed, presses[3], releases[3], reads, no_answer, lines, ready;

static void change(u32 now) {
    if (now == pressed) return;
    history[changes % BUTTON_CHANGES] = (uint8_t)now;
    __asm__ volatile("" : : : "memory"); /* one core: first the entry, then its number */
    changes++;
    static const char *const names[] = {"power", "volume up", "volume down"};
    for (u32 i = 0; i < 3; i++) {
        if (!((now ^ pressed) >> i & 1)) continue;
        int down = now >> i & 1;
        if (down) presses[i]++; else releases[i]++;
        if (lines++ >= LINES_MOST) continue;
        put("[shim] button: "); put(names[i]); put(down ? " down " : " up "); put_number(down ? presses[i] : releases[i]);
        put(" at "); put_number(dgt() / 6750); put(" ms\n");
    }
    pressed = now;
}

static int write_pin(u32 pin, const uint8_t *banks) {
    for (u32 i = 0; i < 6; i++) if (pmic_write(PIN_1 + pin - 1, banks[i]) < 0) return 0;
    return 1;
}

/* In Linux's order; with another one the controller "might get into FSM stuck state". */
static int keypad_start(void) {
    static const uint8_t column[6] = {0x85, 0x90, 0xA4, 0xB0, 0xC0, 0xD0}, /* input, 31.5 uA pull-up */
                         row[6] = {0x85, 0x9A, 0xAA, 0xBC, 0xC4, 0xD0};    /* open drain, driven by the keypad */
    if (pmic_write(KEYPAD, 0) < 0 || pmic_write(SCAN, SCAN_SETTING) < 0) return 0;
    for (u32 pin = 1; pin <= COLUMNS; pin++) if (!write_pin(pin, column)) return 0;
    return write_pin(ROW_PIN, row) && pmic_write(KEYPAD, KEYPAD_ON) >= 0;
}

/* The first row; the register gives one row after the other. -1 if one is missing: then the rest can't be trusted either. */
static int read_rows(u32 reg) {
    int first = -1;
    for (u32 i = 0; i < ROWS_READ; i++) {
        int row = pmic_read(reg);
        if (row < 0) return -1;
        if (!i) first = row;
    }
    return first;
}

static void volume(int row) { /* 0 means pressed */
    change((pressed & BUTTON_POWER) | (row & 1 ? 0 : BUTTON_DOWN) | (row & 2 ? 0 : BUTTON_UP));
}

/* 1 if every transfer got its answer. Without one nothing is taken over; the newest state can be read again later. */
static int read_keypad(int two) {
    int older = 0, newest = -1;
    if (pmic_write(SCAN, SCAN_SETTING | READING) >= 0) {
        delay_us(63); /* two cycles of 32 kHz */
        if (two) older = read_rows(OLDER);
        if (older >= 0) newest = read_rows(NEWEST);
        delay_us(125); /* four */
    }
    int left = pmic_write(SCAN, SCAN_SETTING) >= 0; /* the controller doesn't look at the buttons before that */
    if (newest < 0) return 0;
    if (two) volume(older);
    volume(newest);
    return left;
}

static void ask_keypad(void) {
    static int again;
    int control = pmic_read(KEYPAD);
    if (control < 0) { no_answer++; return; }
    u32 events = (u32)control & 3; /* gray code: 1 is one, 3 two, 2 more than two */
    if (!events && !again) return;
    reads++;
    again = !read_keypad(events > 1);
    if (again) no_answer++;
}

/* Its contact bounces: in run m5-j-1 a second "press" of 9 ms came 18 ms after a real one. The chip's own delay, 1/64 s, doesn't stop that.
 * So a change counts at once, and then none for this long. */
#define POWER_RESTS (40 * TOUCH_TICKS_PER_MS)
static void ask_power(void) {
    static u32 since;
    int lines_now = pmic_write(LINE_BLOCK, 6) < 0 ? -1 : pmic_read(LINE_STATE);
    if (lines_now < 0) { no_answer++; return; }
    u32 now = lines_now >> 3 & 1 ? BUTTON_POWER : 0;
    if (now == (pressed & BUTTON_POWER) || dgt() - since < POWER_RESTS) return;
    since = dgt();
    change((pressed & ~(u32)BUTTON_POWER) | now);
}

static void show(const char *name, u32 reg) { put(name); put_hex((u32)pmic_read(reg)); }

static void run(void *unused, int result) {
    (void)unused; (void)result;
    show("[shim] buttons: power key ", POWER_KEY);
    show(", reset by itself ", HARD_RESET);
    show(", then ", RESET_ACTION);
    show(", sleep control ", SLEEP_CONTROL);
    show(", keypad ", KEYPAD);
    show(" ", SCAN);
    put("\n");
    /* The loader set bits 3 to 7: a reset must stay a reset. The delay below them goes to 1/64 s, as in Linux. */
    int key = pmic_read(POWER_KEY);
    if (key < 0 || (key & 0xF8) != 0xF8) put("[shim] buttons: the power key's register isn't as the loader set it, left alone\n");
    else if (key & 7) pmic_write(POWER_KEY, (u32)key & ~7u);
    int keypad = keypad_start();
    show(keypad ? "[shim] buttons: ready, keypad " : "[shim] buttons: NO KEYPAD, ", KEYPAD);
    show(" ", SCAN);
    show(", power key ", POWER_KEY);
    put("\n");
    battery_start();
    ready = 1;
    for (u32 at = dgt();;) {
        sleep_ms(8);
        ask_power();
        if (keypad) ask_keypad();
        battery_step(); /* last, so that it never delays a press of this round */
        u32 took = dgt() - at;
        at += took;
        if (took > longest_round) longest_round = took;
    }
}

void buttons_start(void) {
    static void *thread;
    if (!thread && thread_start(run, 0, &thread)) put("[shim] buttons: no thread\n");
}

void buttons_give(struct touch_state *to) {
    to->changes = changes;
    __asm__ volatile("" : : : "memory");
    for (u32 i = 0; i < BUTTON_CHANGES; i++) to->buttons[i] = history[i];
}

void buttons_report(void) {
    if (!ready) return;
    put("[shim] buttons, down and up: power "); put_number(presses[0]); put(" "); put_number(releases[0]);
    put(", volume up "); put_number(presses[1]); put(" "); put_number(releases[1]);
    put(", volume down "); put_number(presses[2]); put(" "); put_number(releases[2]);
    put("; keypad read "); put_number(reads); put(" times, "); put_number(no_answer); put(" without an answer; longest round "); put_number(longest_round * 4 / 27); put(" us\n");
    longest_round = 0;
    battery_report();
}
