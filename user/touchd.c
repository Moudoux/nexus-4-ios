/* Turns the touches from the kernel's touch driver (xnu/touch.c) into a touch screen that iOS knows: a virtual HID
 * device. launchd starts it as its "keybag" boot task, in place of keybagd --init (tools/patch_rootfs.py), so before
 * most of iOS and without a way to reach other services. A HID device needs none.
 * It also has the volume buttons and Home, which is a swipe from the bottom edge (edge.h). The power button makes iOS sleep and wake.
 * The idea and what the device has to say about itself come from 5420Xnu's exytouchd.c (GPL-3.0). */
#include <stddef.h>
#include <stdint.h>
#include "touch.h"
#include "edge.h"

typedef const void *CFTypeRef;
extern const CFTypeRef kCFBooleanTrue;
extern const char kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
CFTypeRef CFDictionaryCreateMutable(CFTypeRef, long, const void *, const void *);
void CFDictionarySetValue(CFTypeRef, CFTypeRef, CFTypeRef);
CFTypeRef CFDataCreate(CFTypeRef, const uint8_t *, long);
CFTypeRef CFStringCreateWithCString(CFTypeRef, const char *, uint32_t);
CFTypeRef CFNumberCreate(CFTypeRef, long, const void *);
CFTypeRef IOHIDUserDeviceCreate(CFTypeRef, CFTypeRef);
int IOHIDUserDeviceHandleReport(CFTypeRef, const uint8_t *, long);
int sysctlbyname(const char *, void *, size_t *, const void *, size_t);
int usleep(uint32_t);
int fork(void);
int setsid(void);
int setpriority(int, uint32_t, int);
void _exit(int) __attribute__((noreturn));
void say(const char *);
void gputest(void); /* gputest.c, only with user/build.py --gpu */
void gltest(const char *test); /* gltest.c, only with --gl */
#define ASCII 0x600
#define SINT32 3

void say(const char *text) {
    char line[LOG_LINE] = {0};
    for (int i = 0; i < LOG_LINE - 1 && text[i]; i++) line[i] = text[i];
    sysctlbyname("kern.n4log", 0, 0, line, sizeof line);
}

/* One finger, 6 bytes: touching and in range; its number; x; y. */
#define FINGER 0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02,                                                  \
    0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,             \
    0x75, 0x06, 0x95, 0x01, 0x81, 0x03,                                                             \
    0x09, 0x51, 0x25, 0x7f, 0x75, 0x08, 0x81, 0x02,                                                 \
    0x05, 0x01, 0x75, 0x10,                                                                         \
    0x09, 0x30, 0x26, (TOUCH_WIDTH - 1) & 255, (TOUCH_WIDTH - 1) >> 8, 0x81, 0x02,                  \
    0x09, 0x31, 0x26, (TOUCH_HEIGHT - 1) & 255, (TOUCH_HEIGHT - 1) >> 8, 0x81, 0x02, 0xc0
static const uint8_t descriptor[] = {
    0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x01, /* a touch screen, report 1 */
    FINGER, FINGER, FINGER, FINGER, FINGER,
    0x05, 0x0d, 0x09, 0x54, 0x25, FINGERS, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0, /* how many */
    /* The buttons, report 2: Home, power, volume up, volume down, as m0xnu and 5420Xnu have them. */
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04,
    0x09, 0x40, 0x09, 0x30, 0x09, 0xe9, 0x09, 0xea, 0x81, 0x02, 0x75, 0x04, 0x95, 0x01, 0x81, 0x03, 0xc0,
    /* backboardd takes as the phone's touch screen only a device with a "multi-point digitizer" (0x0d, 0x0c) that is
     * built in and part of the display (its code at 0x261a2). Report 3 is never sent. */
    0x05, 0x0d, 0x09, 0x0c, 0xa1, 0x01, 0x85, 0x03,
    0x06, 0x00, 0xff, 0x09, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0xc0,
};
_Static_assert(FINGERS == 5, "one FINGER each");

static CFTypeRef text(const char *s) { return CFStringCreateWithCString(0, s, ASCII); }
static CFTypeRef number(int32_t n) { return CFNumberCreate(0, SINT32, &n); }

static CFTypeRef screen(void) {
    CFTypeRef about = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(about, text("ReportDescriptor"), CFDataCreate(0, descriptor, sizeof descriptor));
    CFDictionarySetValue(about, text("Product"), text("Nexus 4 touch screen"));
    CFDictionarySetValue(about, text("Transport"), text("I2C"));
    CFDictionarySetValue(about, text("VendorID"), number(0x05ac));
    CFDictionarySetValue(about, text("ProductID"), number(0x0201));
    CFDictionarySetValue(about, text("PrimaryUsagePage"), number(0x0d));
    CFDictionarySetValue(about, text("PrimaryUsage"), number(0x04));
    CFDictionarySetValue(about, text("ReportInterval"), number(8000)); /* us */
    CFDictionarySetValue(about, text("Built-In"), kCFBooleanTrue);
    CFDictionarySetValue(about, text("DisplayIntegrated"), kCFBooleanTrue);
    return IOHIDUserDeviceCreate(0, about);
}

#define HOME 1
#define POWER 2
/* Of the kernel's button bits: the same order, one further up behind Home. */
static uint8_t button_bits(uint8_t kernel) { return (uint8_t)(kernel << 1); }

static void send_buttons(CFTypeRef device, uint8_t bits) {
    static uint8_t sent;
    if (bits == sent) return;
    uint8_t report[2] = {2, sent = bits};
    static int told;
    int failed = IOHIDUserDeviceHandleReport(device, report, sizeof report);
    if (told++ < 100) say(failed ? "touchd: buttons refused" : bits & HOME ? "touchd: Home" : bits & POWER ? "touchd: power" : bits ? "touchd: volume" : "touchd: buttons up");
}

/* Whether iOS has to hear of it. */
static int differs(const struct touch_state *a, const struct touch_state *b) {
    for (int i = 0; i < FINGERS; i++)
        if (a->finger[i].down != b->finger[i].down || (a->finger[i].down && (a->finger[i].x != b->finger[i].x || a->finger[i].y != b->finger[i].y))) return 1;
    return 0;
}

int main(int count, char **arguments) {
    /* launchd also has a service for the program whose place we took ("ptpd -t usb"). It gets a process that sleeps. */
    const char *first = count > 1 ? arguments[1] : "";
#ifdef GLTEST
    for (int i = 0; count > 2 && first[i] == "--gltest"[i]; i++)
        if (!first[i]) gltest(arguments[2]); /* doesn't come back */
#endif
    for (int i = 0; i < 6; i++)
        if (first[i] != "--init"[i]) for (;;) usleep(900000);
    int child = fork();                                /* launchd waits for the task to end */
    if (child) return child < 0;
    setsid();
#ifdef GPUTEST
    if (!fork()) {
        gputest();
        _exit(0);
    }
#endif
    setpriority(0, 0, -20); /* fingers first: under load we got to ask only 12 times a second */
    say("touchd: started");
    CFTypeRef device;
    for (int tries = 0; !(device = screen()); usleep(900000))
        if (tries++ < 3) say("touchd: no HID device");
    say("touchd: HID device made");

    struct touch_state now, before = {0};
    struct edge edge = {0};
    uint32_t changes = 0, home_since = 0;
    uint8_t home = 0, volume = 0;
    for (int reported = 0;; usleep(8000)) {
        size_t size = sizeof now;
        if (sysctlbyname("kern.n4touch", &now, &size, 0, 0)) continue;
        if (edge_filter(&edge, &now)) { home = HOME; home_since = now.ticks; }
        else if (home && now.ticks - home_since >= 60 * TOUCH_TICKS_PER_MS) home = 0;
        if (now.changes - changes > BUTTON_CHANGES) changes = now.changes - BUTTON_CHANGES;
        if (changes != now.changes) volume = button_bits(now.buttons[changes++ % BUTTON_CHANGES]); /* one each time, so that iOS sees all */
        send_buttons(device, home | volume);
        if (!differs(&now, &before)) continue;
        uint8_t report[2 + 6 * FINGERS] = {1};
        for (int i = 0; i < FINGERS; i++) {
            uint8_t *at = report + 1 + 6 * i;
            at[0] = now.finger[i].down ? 3 : 0;
            at[1] = i + 1;
            at[2] = now.finger[i].x;
            at[3] = now.finger[i].x >> 8;
            at[4] = now.finger[i].y;
            at[5] = now.finger[i].y >> 8;
        }
        report[sizeof report - 1] = now.count;
        int failed = IOHIDUserDeviceHandleReport(device, report, sizeof report);
        if (!reported++) say(failed ? "touchd: first report refused" : "touchd: first report taken");
        before = now;
    }
}
