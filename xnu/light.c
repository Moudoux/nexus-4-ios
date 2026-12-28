/* The light behind the Nexus 4's screen: an LM3530 on an I2C bus of its own (the sound amplifier, SlimPort and NFC are there too; nobody
 * here uses them). Dark is 0 in its setup register: converter and current sink off, all registers kept. Light is what the bootloader had
 * there. The panel goes on showing the picture, so there is nothing to set up again. The brightness is never written.
 *
 * Sources: TI's data sheet SNVS606L, 8.4.1 and 8.5; in reference/mako-kernel drivers/video/backlight/lm3530_bl.c,
 * arch/arm/mach-msm/devices-8064.c (:52, :68) and lge/mako/board-mako-gpiomux.c. docs/NOTES.md, "Power button, light and display sleep". */
#include "storage.h"
#include "i2c.h"
#include "light.h"

typedef uint32_t u32;
#define sleep_ms ((void (*)(u32))0x80328fd1)
#define thread_start ((int (*)(void (*)(void *, int), void *, void **))0x80042c15)

enum { SETUP = 0x10, BRIGHTNESS = 0xA0 };
#define ENABLED 1u /* of SETUP: the chip is on */
#define LINES_MOST 100

static struct i2c bus = {.gsbi = 0x12440000, .controller = 0x12460000, .number = 1, .sda = 20, .scl = 21, .address = 0x38};
static volatile u32 wanted = 1, ending, asked_at;
enum { UNKNOWN = 2 };
static u32 is = 1, ready, offs, ons, failures, last_failure, slowest;

/* Written and read back. 0, or why not: 20 is a wrong value. Dark needs only the one bit. */
static int set(u32 value) {
    uint8_t found = 0;
    int failed = i2c_write(&bus, SETUP, value);
    if (failed) return failed;
    if ((failed = i2c_read(&bus, SETUP, &found, 1))) return 10 + failed;
    return (value ? found == value : !(found & ENABLED)) ? 0 : 20;
}

static void run(void *unused, int result) {
    (void)unused; (void)result;
    uint8_t before = 0, brightness = 0;
    int failed = 0;
    i2c_start(&bus);
    for (int tries = 0; tries < 5; tries++) {
        if (!(failed = i2c_read(&bus, SETUP, &before, 1)) && !(failed = i2c_read(&bus, BRIGHTNESS, &brightness, 1))) break;
        sleep_ms(20);
    }
    put("[shim] light: setup "); put_hex(before); put(", brightness "); put_hex(brightness);
    if (failed || !(before & ENABLED) || !brightness) { /* then we couldn't be sure to get it back */
        put(", problem "); put_number((u32)failed); put(", status "); put_hex(bus.status); put(": left alone, the screen WON'T GO DARK\n");
        return;
    }
    put(", ready\n");
    ready = 1;
    for (u32 in_a_row = 0, lines = 0;;) {
        u32 on = wanted | ending;
        if (on == is) { sleep_ms(8); continue; }
        is = UNKNOWN; /* a failed attempt may have worked: the way back must not be left out */
        if ((failed = set(on ? before : 0))) {
            last_failure = (u32)failed;
            if (++failures <= 10) { put("[shim] light: problem "); put_number((u32)failed); put(", status "); put_hex(bus.status); put("\n"); }
            sleep_ms(++in_a_row < 20 ? 20 : 500); /* and again: it must not stay dark */
            continue;
        }
        in_a_row = 0;
        is = on;
        u32 took = dgt() - asked_at;
        if (took > slowest) slowest = took;
        if (on) ons++; else offs++;
        if (lines++ >= LINES_MOST) continue;
        put(on ? "[shim] light: on " : "[shim] light: off "); put_number(on ? ons : offs);
        put(" at "); put_number(dgt() / 6750); put(" ms, "); put_number(took / 6750); put(" ms after it was asked for\n");
    }
}

void light_start(void) {
    static void *thread;
    if (!thread && thread_start(run, 0, &thread)) put("[shim] light: no thread\n");
}

void light_want(int on) {
    if (wanted == (u32)!!on) return;
    asked_at = dgt();
    wanted = !!on;
}

void light_end(void) {
    if (ending) return;
    if (!wanted) asked_at = dgt();
    ending = 1;
}

/* As on an iPhone, whose touch screen is off then. Also when the light itself can't be switched: iOS sleeps all the same. */
void light_give(struct touch_state *to) {
    if (wanted) return;
    for (u32 i = 0; i < FINGERS; i++) to->finger[i].down = 0;
    to->count = 0;
}

void light_report(void) {
    put(ready ? "[shim] light: " : "[shim] light: NOT OURS, "); put(is == UNKNOWN ? "unknown" : is ? "on" : "off"); put(", off "); put_number(offs);
    put(" times, on "); put_number(ons);
    put(" times, slowest "); put_number(slowest / 6750);
    put(" ms, "); put_number(failures);
    put(" problems, last "); put_number(last_failure);
    put("\n");
}
