/* Turns the touches from the kernel's touch driver (xnu/touch.c) into a touch screen that iOS knows: a virtual HID
 * device. launchd starts it as its "keybag" boot task, in place of keybagd --init (tools/patch_rootfs.py), so before
 * most of iOS and without a way to reach other services. A HID device needs none.
 * The idea and what the device has to say about itself come from 5420Xnu's exytouchd.c (GPL-3.0). */
#include <stddef.h>
#include <stdint.h>
#include "touch.h"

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
    for (int reported = 0;; usleep(8000)) {
        size_t size = sizeof now;
        if (sysctlbyname("kern.n4touch", &now, &size, 0, 0) || now.sequence == before.sequence) continue;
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
