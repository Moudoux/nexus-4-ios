/* What our programs need from the Nexus 4: screen, RAM log, watchdog, power chip,
 * timer. Register sources are in docs/NOTES.md. Everything runs with the MMU off,
 * so all data accesses must be aligned. */
#include <stdarg.h>
#include "board.h"
#include "font8x8_basic.h"
#include "ramlog.h"

struct entry_state entry_state = {1, 1, 1, 1, 1, 1}; /* in .data */

volatile u32 probing, faulted;
void (*irq_handler)(void);

/* ---- screen ---- */
#define COLS 48
#define ROWS 80
volatile uint8_t *fb;
static u32 col, row;

static void screen_clear(void) {
    for (u32 i = 0; i < 768 * 1280 * 3 / 4; i++) ((volatile u32 *)fb)[i] = 0;
    col = row = 0;
}

static void screen_char(char c) {
    if (!fb) return;
    if (c == '\n' || col == COLS) { col = 0; row++; }
    if (row == ROWS) screen_clear();
    if (c == '\n') return;
    const char *glyph = font8x8_basic[c & 0x7f];
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 16; x++) {
            volatile uint8_t *p = fb + ((row * 16 + y) * 768 + col * 16 + x) * 3;
            uint8_t v = (glyph[y / 2] >> (x / 2)) & 1 ? 255 : 0;
            p[0] = p[1] = p[2] = v;
        }
    col++;
}

/* ---- log ---- */

/* %x (8 digits), %u, %s, %c. The RAM log is complete before the screen is touched. */
void say(const char *f, ...) {
    static char line[1200];
    u32 n = 0;
    va_list ap;
    va_start(ap, f);
#define PUT(ch) do { if (n < sizeof line) line[n++] = (ch); } while (0)
    for (; *f; f++) {
        if (*f != '%') { PUT(*f); continue; }
        switch (*++f) {
        case 'x': { u32 v = va_arg(ap, u32); for (int i = 28; i >= 0; i -= 4) PUT("0123456789abcdef"[(v >> i) & 15]); break; }
        case 'u': { u32 v = va_arg(ap, u32); char d[10]; u32 k = 0; do d[k++] = '0' + v % 10; while (v /= 10); while (k) PUT(d[--k]); break; }
        case 's': { const char *s = va_arg(ap, const char *); while (*s) PUT(*s++); break; }
        case 'c': PUT((char)va_arg(ap, int)); break;
        }
    }
#undef PUT
    va_end(ap);
    ramlog_write(line, n);
    ramlog_sync();
    for (u32 i = 0; i < n; i++) screen_char(line[i]);
}

/* ---- reset ---- */
void watchdog_pet(void) { REG(WDT) = 1; }

void watchdog_start(u32 seconds) {
    REG(WDT + 0x08) = 0;
    REG(WDT) = 1;
    REG(WDT + 0x14) = seconds * GPT_HZ;       /* bark: an interrupt we ignore */
    REG(WDT + 0x24) = (seconds + 3) * GPT_HZ; /* bite: reset */
    REG(WDT_EXPIRED_ENABLE) = 1;
    REG(WDT + 0x08) = 1;
    REG(WDT) = 1;
}

/* One register access on the PM8921 power chip. Returns -1 on a timeout. */
static int pmic(u32 command) {
    REG(0x00500000) = command;
    for (u32 i = 0; i < 100000; i++) {
        u32 status = REG(0x00500004);
        if (status & (1u << 27)) return status & 0xff;
    }
    return -1;
}

static int pmic_update(u32 reg, u32 mask, u32 value) {
    int old = pmic(1u << 24 | reg << 8);
    if (old < 0) return -1;
    return pmic(reg << 8 | (((u32)old & ~mask) | value)) < 0 ? -1 : old;
}

/* The bootloader leaves the power chip set to switch off when PS_HOLD drops.
 * Same two registers as pm8921_config_reset_pwr_off(1). */
int sleep_ctrl, pon_ctrl;
void reset_not_off(void) {
    sleep_ctrl = pmic_update(0x10A, 0x04, 0x04);
    pon_ctrl = pmic_update(0x01C, 0xF8, 0xF8);
}

void __attribute__((noreturn)) reset(void) {
    __asm__ volatile("dsb");
    REG(PS_HOLD) = 0;
    for (;;) {} /* the watchdog is the fallback */
}

void exception(u32 kind, u32 pc) {
    if (probing && (kind == 1 || kind == 3)) { faulted = 1; return; }
    if (kind == 4 && irq_handler) { irq_handler(); return; }
    static const char *const names[] = {"?", "undefined", "prefetch abort", "data abort", "IRQ", "FIQ"};
    u32 dfsr, dfar;
    __asm__ volatile("mrc p15, 0, %0, c5, c0, 0\n mrc p15, 0, %1, c6, c0, 0" : "=r"(dfsr), "=r"(dfar));
    say("\nEXCEPTION %s, resume pc %x dfsr %x dfar %x\n", names[kind], pc, dfsr, dfar);
    reset();
}

/* ---- reports ---- */
void show(const char *name, u32 address) {
    /* Name first and synced: if the read hangs, the log says which one. */
    say("%s [%x] ", name, address);
    faulted = 0; probing = 1;
    u32 v = raw_read(address);
    probing = 0;
    if (faulted) say("fault\n"); else say("%x\n", v);
}

const u32 *find_tags(void) {
    u32 a = entry_state.r2;
    if (a >= 0x80200000u && a < 0x88000000u && !(a & 3) && ((u32 *)a)[1] == ATAG_CORE) return (u32 *)a;
    a = 0x80200100u;
    return ((u32 *)a)[1] == ATAG_CORE ? (u32 *)a : 0;
}

/* The stock kernel keeps its log in the last megabyte of the first bank. */
u32 log_address(const u32 *tags) {
    FOR_TAGS(t, tags)
        if (t[1] == ATAG_MEM) {
            u32 a = t[3] + t[2] - RAMLOG_RESERVED;
            return t[3] == 0x80200000u && a >= 0x88000000u && a < 0x89000000u && !(a & 0xfffff) ? a : DEFAULT_LOG;
        }
    return DEFAULT_LOG;
}

void show_tags(const u32 *tags) {
    if (!tags) { say("no ATAGs\n"); return; }
    say("ATAGs at %x\n", (u32)tags);
    FOR_TAGS(t, tags) {
        if (t[1] == ATAG_MEM) { say("  RAM %x + %x\n", t[3], t[2]); continue; }
        if (t[1] != ATAG_CMDLINE) { say("  tag %x, %u words\n", t[1], t[0]); continue; }
        /* The command line has the phone's serial number: leave it out. */
        static char copy[1024];
        const char *s = (const char *)&t[2], *key = "serialno=";
        u32 n = 0, k = 0, max = (t[0] - 2) * 4;
        for (u32 i = 0; i < max && s[i] && n < sizeof copy - 12; i++) {
            copy[n++] = s[i];
            k = s[i] == key[k] ? k + 1 : s[i] == key[0];
            if (!key[k]) {
                for (const char *m = "(masked)"; *m;) copy[n++] = *m++;
                while (i + 1 < max && s[i + 1] && s[i + 1] != ' ') i++;
                k = 0;
            }
        }
        copy[n] = 0;
        say("  command line: %s\n", copy);
    }
}

void screen_init(void) {
    show("MDP version", 0x05100000);
    show("DMA_P config", 0x05190000);
    show("DMA_P size", 0x05190004);
    show("DMA_P address", 0x05190008);
    show("DMA_P stride", 0x0519000C);
    show("DSI video on", 0x051E0000);
    u32 a = REG(0x05190008);
    if (REG(0x05190004) != 0x05000300 || REG(0x0519000C) != 768 * 3 || !(REG(0x051E0000) & 1) ||
        a < 0x80200000u || a > 0xFE000000u || (a & 3)) {
        say("screen: not in the expected state, left alone\n");
        return;
    }
    fb = (volatile uint8_t *)a;
    screen_clear();
    say("Nexus 4 probe: hello from our own code\nscreen at %x\n", a);
}

/* The counters can be read mid-change: accept two equal reads. */
u32 count(u32 reg) {
    u32 a = REG(reg);
    for (u32 i = 0; i < 20; i++) { u32 b = REG(reg); if (a == b) break; a = b; }
    return a;
}

int timer_init(void) {
    REG(TMR + 0x34) = 3; /* DGT: 27 MHz / 4 */
    REG(TMR0 + 0x04) = 0xffffffff; REG(TMR0 + 0x0C) = 1; /* GPT: match, enable */
    REG(TMR0 + 0x24) = 0xffffffff; REG(TMR0 + 0x2C) = 1; /* DGT */
    u32 start = count(GPT_COUNT);
    for (u32 i = 0; i < 2000000; i++) if (count(GPT_COUNT) - start > 100) return 1;
    return 0;
}

u32 dgt_per_second(void) {
    u32 g = count(GPT_COUNT), t;
    while ((t = count(GPT_COUNT)) == g) {}
    u32 d = REG(DGT_COUNT);
    while (count(GPT_COUNT) - t < GPT_HZ) {}
    return REG(DGT_COUNT) - d;
}

/* gcc may call these even in freestanding code. */
void *memset(void *d, int c, uint32_t n) { volatile uint8_t *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, uint32_t n) { volatile uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
