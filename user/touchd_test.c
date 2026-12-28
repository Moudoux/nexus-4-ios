/* user/touchd.c as it is, run on this computer against a made-up touch screen, clock and HID system:
 *
 *     cc -std=gnu11 -Wall -Wextra -Ixnu -o /tmp/touchd_test user/touchd_test.c && /tmp/touchd_test
 *
 * Checks what iOS gets for swipes (the user's own from run m5-j-1), taps and buttons, and that the reports have the lengths the descriptor says. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define main touchd_main
int touchd_main(int, char **);
#include "../user/touchd.c"
#undef main

struct step { int ms, finger, down, x, y, buttons; }; /* finger -1: the buttons */
#define END {-1, 0, 0, 0, 0, 0}
static const struct step *script;
static struct touch_state phone;
static uint32_t now_us;
static int end_ms, busy_from, busy_to;
static jmp_buf over;

struct sent { int ms; uint8_t bytes[2 + 6 * FINGERS]; long length; };
static struct sent sent[4000];
static int sent_count;
static uint8_t layout[1000];
static long layout_length;

/* ---- what touchd.c calls ---- */
const CFTypeRef kCFBooleanTrue = "";
const char kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
CFTypeRef CFDictionaryCreateMutable(CFTypeRef a, long b, const void *c, const void *d) { (void)a; (void)b; (void)c; (void)d; return ""; }
void CFDictionarySetValue(CFTypeRef a, CFTypeRef b, CFTypeRef c) { (void)a; (void)b; (void)c; }
CFTypeRef CFDataCreate(CFTypeRef a, const uint8_t *bytes, long length) { (void)a; memcpy(layout, bytes, layout_length = length); return ""; }
CFTypeRef CFStringCreateWithCString(CFTypeRef a, const char *s, uint32_t b) { (void)a; (void)b; return s; }
CFTypeRef CFNumberCreate(CFTypeRef a, long b, const void *c) { (void)a; (void)b; (void)c; return ""; }
CFTypeRef IOHIDUserDeviceCreate(CFTypeRef a, CFTypeRef b) { (void)a; (void)b; return ""; }
int IOHIDUserDeviceHandleReport(CFTypeRef a, const uint8_t *bytes, long length) {
    (void)a;
    struct sent *s = &sent[sent_count++];
    s->ms = now_us / 1000;
    memcpy(s->bytes, bytes, s->length = length);
    return 0;
}
int fork(void) { return 0; }
int setsid(void) { return 0; }
int setpriority(int a, uint32_t b, int c) { (void)a; (void)b; (void)c; return 0; }
int sysctlbyname(const char *name, void *to, size_t *size, const void *from, size_t from_size) {
    (void)from; (void)from_size;
    if (strcmp(name, "kern.n4touch")) return 0;
    if (*size != sizeof phone) abort();
    phone.ticks = 4294000000u + now_us / 4 * 27; /* runs over soon */
    memcpy(to, &phone, sizeof phone);
    return 0;
}
int usleep(uint32_t us) {
    int busy = (int)(now_us / 1000) >= busy_from && (int)(now_us / 1000) < busy_to;
    now_us += busy ? (uint32_t)(busy_to - busy_from) * 1000 : us;
    for (; script->ms >= 0 && script->ms <= (int)(now_us / 1000); script++) {
        if (script->finger < 0) {
            phone.buttons[phone.changes++ % BUTTON_CHANGES] = script->buttons;
            continue;
        }
        phone.finger[script->finger].down = script->down;
        if (script->down) { phone.finger[script->finger].x = script->x; phone.finger[script->finger].y = script->y; }
        phone.count = 0;
        for (int i = 0; i < FINGERS; i++) phone.count += phone.finger[i].down;
        phone.sequence++;
    }
    if ((int)(now_us / 1000) > end_ms) longjmp(over, 1);
    return 0;
}

/* ---- the tests ---- */
static int failures;
static const char *test;
static void need(int good, const char *what) {
    if (good) return;
    failures++;
    printf("FAILED: %s: %s\n", test, what);
    for (int i = 0; i < sent_count && i < 24; i++) {
        printf("  %4d ms:", sent[i].ms);
        for (int k = 0; k < (sent[i].length > 2 ? 7 : 2); k++) printf(" %02x", sent[i].bytes[k]);
        puts("");
    }
}
static void play(const char *name, const struct step *steps) {
    static char *arguments[] = {"touchd", "--init", 0};
    test = name;
    memset(&phone, 0, sizeof phone);
    memset(sent, 0, sizeof sent);
    sent_count = 0;
    now_us = 0;
    script = steps;
    end_ms = 0;
    for (const struct step *s = steps; s->ms >= 0; s++) end_ms = s->ms + 600;
    if (!setjmp(over)) touchd_main(2, arguments);
}
static int touches(void) { int n = 0; for (int i = 0; i < sent_count; i++) n += sent[i].bytes[0] == 1; return n; }
static const struct sent *touch(int n) { for (int i = 0; i < sent_count; i++) if (sent[i].bytes[0] == 1 && !n--) return &sent[i]; return &sent[3999]; }
static int x_of(const struct sent *s) { return s->bytes[3] | s->bytes[4] << 8; }
static int y_of(const struct sent *s) { return s->bytes[5] | s->bytes[6] << 8; }
static int buttons_are(const uint8_t *wanted, int count) {
    int n = 0;
    for (int i = 0; i < sent_count; i++)
        if (sent[i].bytes[0] == 2 && (n >= count || sent[i].bytes[1] != wanted[n++])) return 0;
    return n == count;
}
#define BUTTONS(...) buttons_are((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))
#define NO_BUTTONS buttons_are(0, 0)

/* Bits of each input report by its number. Enough of the format for our own descriptor. */
static void check_layout(void) {
    long bits[4] = {0};
    int size = 0, count = 0, report = 0, depth = 0;
    for (long i = 0; i < layout_length;) {
        int tag = layout[i] & 0xfc, length = (layout[i] & 3) == 3 ? 4 : layout[i] & 3, value = 0;
        for (int k = 0; k < length; k++) value |= layout[i + 1 + k] << 8 * k;
        i += 1 + length;
        if (tag == 0x74) size = value;
        if (tag == 0x94) count = value;
        if (tag == 0x84) report = value;
        if (tag == 0xa0) depth++;
        if (tag == 0xc0) depth--;
        if (tag == 0x80) bits[report] += size * count;
    }
    test = "descriptor";
    need(!depth && bits[1] == 8 * (1 + 6 * FINGERS) && bits[2] == 8 && bits[3] == 8, "lengths of the reports");
}

static const int swipes[][11][3] = { /* x, y, ms: logs/m5-j-1.txt; the last is where the finger left */
    {{341, 2559, 0}, {343, 2537, 9}, {343, 2529, 19}, {343, 2494, 28}, {344, 2437, 46}, {345, 2371, 56}, {346, 2305, 65}, {347, 2235, 74}, {350, 2166, 83}, {356, 2093, 93}, {380, 1957, 120}},
    {{800, 2559, 0}, {797, 2520, 11}, {796, 2509, 21}, {793, 2466, 31}, {790, 2403, 41}, {788, 2335, 51}, {787, 2268, 60}, {789, 2200, 69}, {794, 2134, 79}, {804, 2069, 97}, {846, 1899, 120}},
    {{813, 2559, 0}, {810, 2559, 10}, {810, 2558, 21}, {809, 2550, 31}, {806, 2530, 41}, {802, 2503, 52}, {797, 2468, 62}, {793, 2429, 72}, {789, 2390, 82}, {786, 2346, 92}, {776, 1996, 160}},
    {{326, 2559, 0}, {326, 2556, 11}, {326, 2553, 21}, {325, 2539, 31}, {324, 2512, 41}, {322, 2476, 50}, {319, 2436, 60}, {316, 2395, 71}, {313, 2350, 81}, {310, 2305, 91}, {284, 1949, 160}},
    {{124, 2559, 0}, {124, 2553, 10}, {124, 2549, 19}, {124, 2532, 28}, {125, 2498, 39}, {128, 2455, 49}, {131, 2411, 59}, {135, 2371, 68}, {140, 2332, 79}, {145, 2296, 88}, {186, 2030, 160}},
    {{1338, 2559, 0}, {1338, 2558, 19}, {1338, 2546, 36}, {1338, 2520, 46}, {1338, 2480, 55}, {1338, 2435, 65}, {1339, 2390, 76}, {1340, 2340, 86}, {1343, 2291, 96}, {1347, 2241, 106}, {1374, 1977, 160}},
};

int main(void) {
    for (unsigned n = 0; n < sizeof swipes / sizeof *swipes; n++) {
        struct step steps[2 * 12 + 1];
        int at = 0;
        for (int again = 0; again < 2; again++) {
            for (int i = 0; i < 11; i++) steps[at++] = (struct step){100 + 500 * again + swipes[n][i][2], 0, 1, swipes[n][i][0], swipes[n][i][1], 0};
            steps[at] = (struct step){steps[at - 1].ms + 10, 0, 0, 0, 0, 0};
            at++;
        }
        steps[at] = (struct step)END;
        char name[40];
        snprintf(name, sizeof name, "swipe %u of the user", n);
        play(name, steps);
        if (n < 5) need(BUTTONS(1, 0, 1, 0) && !touches(), "Home twice and no touch");
        else need(NO_BUTTONS && touches() >= 20 && y_of(touch(0)) == 2559, "the right third goes to iOS from its first row on");
    }
    check_layout();

    play("tap at the edge", (const struct step[]){{100, 0, 1, 300, 2550, 0}, {160, 0, 0, 0, 0, 0}, {400, 0, 1, 300, 2540, 0}, {460, 0, 0, 0, 0, 0}, END});
    need(NO_BUTTONS && touches() == 4 && touch(0)->bytes[1] == 3 && y_of(touch(0)) == 2550 && !touch(1)->bytes[1] && touch(2)->bytes[1] == 3, "two taps");
    need(touch(1)->ms - touch(0)->ms >= 40 && touch(0)->ms < 180, "their times");

    play("flick that is over quickly", (const struct step[]){{101, 0, 1, 300, 2559, 0}, {109, 0, 1, 300, 2300, 0}, {110, 0, 0, 0, 0, 0}, END});
    need(BUTTONS(1, 0) && !touches(), "Home");

    play("finger that rests", (const struct step[]){{100, 0, 1, 300, 2550, 0}, {900, 0, 1, 300, 2000, 0}, {1000, 0, 0, 0, 0, 0}, END});
    need(NO_BUTTONS && touches() == 3 && touch(0)->ms >= 400 && touch(0)->ms < 430 && y_of(touch(0)) == 2550 && y_of(touch(1)) == 2000, "goes to iOS after 300 ms");

    play("sideways", (const struct step[]){{100, 0, 1, 300, 2550, 0}, {120, 0, 1, 340, 2545, 0}, {140, 0, 1, 400, 2540, 0}, {160, 0, 1, 500, 2300, 0}, {200, 0, 0, 0, 0, 0}, END});
    need(NO_BUTTONS && touches() == 4 && x_of(touch(0)) == 300 && x_of(touch(1)) == 400, "goes to iOS from its start");

    play("scrolling from the middle", (const struct step[]){{100, 0, 1, 300, 2500, 0}, {120, 0, 1, 300, 2200, 0}, {140, 0, 0, 0, 0, 0}, END});
    need(NO_BUTTONS && touches() == 3 && touch(0)->ms < 110, "at once and untouched");

    play("two fingers", (const struct step[]){{100, 0, 1, 300, 2550, 0}, {130, 1, 1, 700, 1500, 0}, {160, 0, 1, 300, 2000, 0}, {200, 0, 0, 0, 0, 0}, {220, 1, 0, 0, 0, 0}, END});
    need(NO_BUTTONS && touches() == 4 && touch(0)->bytes[31] == 2 && !touch(3)->bytes[31], "both go to iOS");

    play("second finger after the swipe", (const struct step[]){{100, 0, 1, 300, 2559, 0}, {130, 0, 1, 300, 2100, 0}, {160, 1, 1, 700, 1500, 0}, {200, 0, 0, 0, 0, 0}, {240, 1, 0, 0, 0, 0},
                                                                {400, 0, 1, 700, 1500, 0}, {450, 0, 0, 0, 0, 0}, END});
    need(BUTTONS(1, 0) && touches() == 2, "Home, and only the later touch");

    play("volume", (const struct step[]){{100, -1, 0, 0, 0, BUTTON_UP}, {200, -1, 0, 0, 0, 0}, {300, -1, 0, 0, 0, BUTTON_DOWN}, {400, -1, 0, 0, 0, 0}, END});
    need(BUTTONS(4, 0, 8, 0) && !touches(), "up, then down");

    play("both, and power", (const struct step[]){{100, -1, 0, 0, 0, BUTTON_DOWN}, {120, -1, 0, 0, 0, BUTTON_DOWN | BUTTON_UP}, {200, -1, 0, 0, 0, BUTTON_UP}, {220, -1, 0, 0, 0, 0},
                                                  {300, -1, 0, 0, 0, BUTTON_POWER}, {350, -1, 0, 0, 0, 0}, END});
    need(BUTTONS(8, 12, 4, 0, 2, 0), "all three");

    play("power five times", (const struct step[]){{100, -1, 0, 0, 0, 1}, {160, -1, 0, 0, 0, 0}, {900, -1, 0, 0, 0, 1}, {1000, -1, 0, 0, 0, 0}, {1700, -1, 0, 0, 0, 1}, {1760, -1, 0, 0, 0, 0},
                                                   {2500, -1, 0, 0, 0, 1}, {2900, -1, 0, 0, 0, 0}, {3500, -1, 0, 0, 0, 1}, {3560, -1, 0, 0, 0, 0}, END});
    need(BUTTONS(2, 0, 2, 0, 2, 0, 2, 0, 2, 0) && !touches(), "each once");

    busy_from = 95;
    busy_to = 495;
    play("presses while touchd doesn't run", (const struct step[]){{100, -1, 0, 0, 0, BUTTON_UP}, {160, -1, 0, 0, 0, 0}, {220, -1, 0, 0, 0, BUTTON_UP}, {280, -1, 0, 0, 0, 0}, END});
    need(BUTTONS(4, 0, 4, 0), "none is lost");
    busy_to = busy_from = 0;

    play("Home with volume held", (const struct step[]){{100, -1, 0, 0, 0, BUTTON_UP}, {200, 0, 1, 300, 2559, 0}, {230, 0, 1, 300, 2300, 0}, {250, 0, 0, 0, 0, 0}, {500, -1, 0, 0, 0, 0}, END});
    need(BUTTONS(4, 5, 4, 0), "one doesn't end the other");

    printf("RESULT: %s\n", failures ? "FAILED" : "PASSED");
    return !!failures;
}
