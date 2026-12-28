/* Nexus 4 support linked into the iPhone 4S kernel: console to RAM, clock and timer
 * from Qualcomm's DGT, the iPhone's interrupt controller on top of the GIC.
 * The structure follows ios-jflte and 5420Xnu (both GPL-3.0). */
#include <stdint.h>
#include "font8x8_basic.h"
#include "layout.h"
#include "storage.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))

/* ---- kernel ---- */
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define cpu_signal_handler ((void (*)(void))0x800bd86d)
#define kernel_panic ((void (*)(const char *, ...))0x80020ec1)
#define rtclock_intr ((void (*)(u32))0x800cb74d)
#define vm_fault ((u32 (*)(u32, u32, u32, u32, u32, u32, u32, u32))0x800792c5)
#define current_pid ((int (*)(void))0x802a72c9)
#define CPU_DECREMENTER 0x70
#define CPU_IRQ_HANDLER 0xbc
#define CPU_INTERRUPTED 0xb8 /* the interrupted registers, set by the decrementer handler (0x800c6bd0) */

static uint8_t *cpu_data(void) {
    uintptr_t thread;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 4" : "=r"(thread));
    return *(uint8_t **)(thread + 0x5ac);
}

/* In gpu_client.c, which is only there with build.py --gpu. */
int __attribute__((weak)) gpu_irq(u32 id);
void __attribute__((weak)) gpu_report(void);

/* ---- hardware, see docs/NOTES.md ---- */
#define GICD_PA 0x02000000
#define GICC_PA 0x02002000
#define TMR0_PA 0x0208A000
#define PS_HOLD_PA 0x00800000
#define DGT_IRQ 17u
#define GPT_IRQ 18u /* the second timer: match TMR0+0x04, count +0x08, 32768 Hz; started by the loader */
#define GPT_STEP 33u /* about 1 ms */
#define HZ 6750000u
#define MAX_WAIT (HZ / 10)

/* Set by build.py. Every run ends by itself: with a reset, or a panic as a test. */
u32 run_seconds = 30, end_in_panic;

uintptr_t tmr, gicc, gicd;
static uintptr_t ps_hold;
uint64_t clock_base __attribute__((aligned(8)));
volatile u32 deadline;

/* ---- log ---- */
struct {
    u32 magic, stage, pos, screen;
    u32 pad[(LOG_TEXT - 16) / 4];
    char text[LOG_TEXT_SIZE];
} shim_log __attribute__((section(".first"), aligned(4096)));

static void clean(volatile void *p) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1\n dsb" : : "r"(p) : "memory");
}

static u32 irq_save(void) {
    u32 s;
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(s) : : "memory");
    return s;
}
static void irq_restore(u32 s) { __asm__ volatile("msr cpsr_c, %0" : : "r"(s) : "memory"); }

/* 48 x 80 characters, 24-bit pixels. At the bottom it goes on at the top, and keeps
 * the line after the current one empty. */
#define COLS 48u
#define ROWS 80u
#define LINE_BYTES (768u * 3 * 16)
static volatile uint8_t *screen;

static void draw(u32 c) {
    static u32 col, row;
    u32 s = irq_save();
    if (c == '\n' || col == COLS) {
        col = 0;
        row = (row + 1) % ROWS;
        volatile u32 *next = (volatile u32 *)(screen + (row + 1) % ROWS * LINE_BYTES);
        for (u32 i = 0; i < LINE_BYTES / 4; i++) next[i] = 0;
    }
    if (c != '\n') {
        for (u32 y = 0; y < 16; y++)
            for (u32 x = 0; x < 16 * 3; x++)
                screen[row * LINE_BYTES + y * 768 * 3 + col * 16 * 3 + x] = -(font8x8_basic[c & 0x7f][y / 2] >> x / 6 & 1);
        col++;
    }
    irq_restore(s);
}

void shim_putc(int c) {
    if (!(c & 0xff) || c == '\r') return;
    u32 p = __sync_fetch_and_add(&shim_log.pos, 1u) % LOG_TEXT_SIZE;
    shim_log.text[p] = c;
    clean(&shim_log.text[p]);
    clean(&shim_log);
    if (screen) draw(c);
}

/* printf passes a character here and usually, not always, to the console as well. */
static int from_printf;
void log_from_printf(int c) { shim_putc(c); from_printf = c; }
void cons_putc(int line, int unit, int c) {
    (void)line; (void)unit;
    if (c == '\r') return;
    if (c != from_printf) shim_putc(c);
    from_printf = 0;
}

/* Not before the kernel's memory map exists: early on, ml_io_map takes from a small
 * window that the kernel still needs. */
static void screen_init(void) {
    if (!shim_log.screen || screen) return;
    volatile uint8_t *at = (volatile uint8_t *)ml_io_map(shim_log.screen, LINE_BYTES * ROWS);
    for (u32 i = 0; i < LINE_BYTES * ROWS / 4; i++) ((volatile u32 *)at)[i] = 0;
    screen = at;
    for (u32 i = 0; i < shim_log.pos && i < LOG_TEXT_SIZE; i++) draw(shim_log.text[i]);
}

void screen_release(void) { screen = 0; }

void put(const char *s) { while (*s) shim_putc(*s++); }

void put_number(u32 v) {
    char d[11];
    u32 i = 10;
    d[10] = 0;
    do d[--i] = '0' + v % 10; while (v /= 10);
    put(d + i);
}

void put_hex(u32 v) {
    for (int i = 28; i >= 0; i -= 4) shim_putc("0123456789abcdef"[v >> i & 15]);
}

void log_panic(const char *format, const u32 *regs) { /* r0-r3, r12, lr */
    put("\n[shim] panic(\""); put(format); put("\")");
    for (u32 i = 1; i < 4; i++) { put(" "); put_hex(regs[i]); }
    put(" from "); put_hex(regs[5]); put("\n");
}

/* A user program touched memory it may not: the kernel makes a crash signal of it. */
u32 user_vm_fault(u32 map, u32 at, u32 prot, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7, const u32 *regs) {
    u32 kr = vm_fault(map, at, prot, a3, a4, a5, a6, a7);
    static u32 shown;
    if (kr && kr != 14 && shown < 40) { /* 14: interrupted, the kernel tries again */
        shown++;
        put("[shim] user fault, pid "); put_number(current_pid());
        put(" result "); put_number(kr);
        put(" address "); put_hex(at);
        put(" pc "); put_hex(regs[15]);
        put(" lr "); put_hex(regs[14]);
        put("\n");
    }
    return kr;
}

static void stage(u32 v) {
    if (v > shim_log.stage) { shim_log.stage = v; clean(&shim_log); }
}

/* ---- timer ---- */
u32 dgt(void) {
    u32 a, b = REG(tmr + 0x28);
    for (u32 i = 0; i < 6; i++) {
        a = b;
        b = REG(tmr + 0x28);
        if (b - a <= 1) break;
    }
    return b;
}

/* The interrupt comes when the counter passes the match value, so a match that is
 * already in the past would never fire: check, and try again further ahead. */
static void arm_timer(u32 wait) {
    u32 s = irq_save();
    if (wait > MAX_WAIT) wait = MAX_WAIT;
    for (u32 least = 16;; least *= 2) {
        if (wait < least) wait = least;
        u32 at = dgt() + wait;
        deadline = at;
        REG(tmr + 0x24) = at;
        for (u32 i = 0; i < 4; i++) (void)REG(tmr + 0x28); /* let the write arrive */
        if ((int32_t)(at - dgt()) > 9) break;
    }
    irq_restore(s);
}

/* For measuring: how far ahead the kernel sets its timer, how soon after that it fires, and who asks for a time that
 * is over (setPop at 0x800cb876 then waits 10). By powers of two of the DGT's counts. */
u32 waits[32], fired[32];
static int drivers; /* see drivers_run */
static u32 set_at;
static u32 power(u32 v) { return v ? 31 - __builtin_clz(v) : 0; }

/* From set_decrementer in vectors.S, with the caller's frame and return address. */
void decrementer_set(u32 wait, const u32 *frame, u32 back, uint8_t *cpu) {
    waits[power(wait)]++;
    if (wait <= 16 && drivers) processes_caller(back, frame);
    set_at = dgt();
    *(volatile u32 *)(cpu + CPU_DECREMENTER) = wait;
    arm_timer(wait);
}

static u32 gpt(void) {
    u32 a, b = REG(tmr + 0x08);
    do { a = b; b = REG(tmr + 0x08); } while (b - a > 1);
    return b;
}

/* As arm_timer; Linux too wants 9 counts to spare (mako-kernel's timer.c, write_delay). */
static void arm_gpt(void) {
    for (u32 wait = GPT_STEP;; wait *= 2) {
        u32 at = gpt() + wait;
        REG(tmr + 0x04) = at;
        for (u32 i = 0; i < 4; i++) (void)REG(tmr + 0x08);
        if ((int32_t)(at - gpt()) > 9) break;
    }
}

/* Everything but this file is in the place of a driver (build.py, DRIVER_AREA), and early on the kernel doesn't let that
 * run: in m7-f-1 the first sample was a panic. The storage driver calls this, so from then on it is safe. */
void drivers_run(void) {
    if (drivers) return;
    drivers = 1;
    arm_gpt();
    REG(gicd + 0x100) = 1u << GPT_IRQ;
}

static void reports(int all) {
    if (!drivers) return;
    storage_report();
    display_report();
    touch_report();
    light_report();
    speed_state();
    cache_report();
    if (gpu_report) gpu_report();
    processes_report(all);
}

static void __attribute__((noreturn)) reset(void) {
    __asm__ volatile("cpsid if\n dsb");
    if (ps_hold) REG(ps_hold + 0x820) = 0;
    for (;;) {} /* the watchdog is the fallback */
}

/* Called by the kernel's decrementer handler instead of rtclock_intr. */
void tick(u32 user) {
    static u32 ticks, next_beat, seconds, second_at;
    u32 ack = REG(gicc + 0x0C), id = ack & 0x3ff;
    if (id < 1020) REG(gicc + 0x10) = ack;
    __asm__ volatile("dsb");
    if (id < 16) cpu_signal_handler(); /* came in between; the timer stays pending */
    if (id == GPT_IRQ) { /* only for measuring: unlike the kernel's timer it doesn't follow thread switches */
        arm_gpt();
        processes_sample(*(const u32 **)(cpu_data() + CPU_INTERRUPTED));
        return;
    }
    if (id != DGT_IRQ) return;

    u32 now = dgt(), past = now - (u32)clock_base;
    if ((int32_t)past > 0) clock_base += past;
    stage(STAGE_TICK);
    if (!ticks++) { /* from here on 10 s without a tick is a hang; the loader allowed 20 */
        REG(tmr + 0x4C) = 10 * 32768;
        REG(tmr + 0x5C) = 11 * 32768;
    }
    fired[power(now - set_at)]++;
    if (drivers) speed_tick();
    if (!second_at) second_at = now;
    while (now - second_at >= HZ) { second_at += HZ; seconds++; }
    if (seconds >= next_beat) {
        next_beat = seconds + 10;
        put("[shim] "); put_number(seconds); put(" s, "); put_number(ticks); put(" ticks, ");
        put_number(REG((uintptr_t)&shim_log + LOG_EXC + 0x304)); put(" system calls\n");
        reports(0);
    }
    if (drivers && seconds + 2 >= run_seconds) light_end(); /* its thread needs a moment */
    if (seconds >= run_seconds) {
        if (drivers) display_end();
        reports(1);
        put("[shim] end of run\n");
        if (!end_in_panic) reset();
        run_seconds = ~0u; /* once; the watchdog ends it if the kernel doesn't */
        kernel_panic("test panic from the shim");
    }
    if (run_seconds != ~0u) REG(tmr + 0x38) = 1; /* watchdog */

    *(volatile u32 *)(cpu_data() + CPU_DECREMENTER) = ~0u;
    arm_timer(MAX_WAIT); /* in case the kernel doesn't set a new one */
    rtclock_intr(user);
}

/* ---- Apple's interrupt controller on the GIC ---- */
static u32 iack(void) {
    for (;;) {
        u32 ack = REG(gicc + 0x0C), id = ack & 0x3ff;
        if (id >= 1020) return 0;
        int done = gpu_irq && gpu_irq(id); /* before the controller hears of it, because the line is still up */
        if (id == MDP_LINE) { display_irq(); done = 1; }
        REG(gicc + 0x10) = ack;
        __asm__ volatile("dsb");
        if (done) continue;
        if (id < 16) return 4u << 16 | 1;
        if (id == DGT_IRQ) { arm_timer(0); return 0; } /* came in after irq_entry looked */
        if (id == GPT_IRQ) { arm_gpt(); continue; }
        REG(gicd + 0x180 + id / 32 * 4) = 1u << (id % 32); /* nobody handles it yet */
    }
}

/* No device interrupts yet: Apple's numbers mean nothing here. */
u32 aic_read(void *self, u32 at) {
    (void)self;
    if (at == 0x0004) { /* its driver starts: IOKit is up */
        screen_init();
        return 192;
    }
    if (at == 0x2004) return iack();
    if (at >= 0x4100 && at < 0x4200) return ~0u; /* all masked */
    return 0;
}

static void signal_self(void) {
    __asm__ volatile("dsb");
    REG(gicd + 0xF00) = 1u << 16 | 1u << 15;
}

void aic_write(void *self, u32 at, u32 v) {
    (void)self; (void)v;
    if (at == 0x2008) signal_self();
}

/* cpu_data's interrupt handler until IOKit installs its own. */
static void early_irq(void *target, void *refcon, void *nub, int source) {
    (void)target; (void)refcon; (void)nub; (void)source;
    while (iack()) cpu_signal_handler();
}

void cpu_signal(void *source, void *target) { (void)source; (void)target; signal_self(); }
void cpu_quiesce(void *self) { (void)self; }
int cpu_start(void *self, u32 start, u32 arg) { (void)self; (void)start; (void)arg; return 0; }

/* ---- setup, called where the kernel would start its own timer ---- */
uintptr_t timer_init(uintptr_t aic) {
    (void)aic;
    put("[shim] timer setup\n");
    tmr = ml_io_map(TMR0_PA, 0x1000);
    gicd = ml_io_map(GICD_PA, 0x1000);
    ps_hold = ml_io_map(PS_HOLD_PA, 0x1000);
    uintptr_t cpu_interface = ml_io_map(GICC_PA, 0x1000);

    /* The loader set the DGT's speed and started it. */
    REG(tmr + 0x24) = dgt() - 1;
    clock_base = dgt();

    REG(gicd) = 0;
    u32 words = (REG(gicd + 4) & 0x1f) + 1;
    for (u32 i = 0; i < words; i++) {
        REG(gicd + 0x180 + 4 * i) = ~0u;
        REG(gicd + 0x280 + 4 * i) = ~0u;
    }
    for (u32 i = 0; i < 8 * words; i++) REG(gicd + 0x400 + 4 * i) = 0x80808080;
    *(volatile uint8_t *)(gicd + 0x400 + DGT_IRQ) = 0;
    REG(gicd + 0x100) = 1u << DGT_IRQ | 1;
    REG(gicd) = 1;
    REG(cpu_interface + 4) = 0xf0;
    REG(cpu_interface) = 1;
    __asm__ volatile("dsb");
    gicc = cpu_interface;

    uint8_t *cpu = cpu_data();
    if (!*(void **)(cpu + CPU_IRQ_HANDLER)) *(void **)(cpu + CPU_IRQ_HANDLER) = (void *)early_irq;
    REG(tmr + 0x38) = 1;
    stage(STAGE_TIMER);
    return tmr;
}

/* ---- time of day: no clock chip driver yet, so count from the build date ---- */
u32 build_time; /* build.py */
static u32 time_shift;
u32 get_gmt(void) { return build_time + time_shift + (u32)(clock_base >> 20) * 1000 / 6437; }
void set_gmt(u32 s) { time_shift += s - get_gmt(); }
int get_utc(void *self, u32 *s, u32 *us) {
    (void)self;
    if (s) *s = get_gmt();
    if (us) *us = 0;
    return 0;
}
void set_utc(void *self, u32 s, u32 us) { (void)self; (void)us; set_gmt(s); }

int halt_restart(u32 type) {
    if (type != 0 && type != 1 && type != 3) return 0;
    put("\n[shim] the kernel asked for a halt or restart, type "); put_number(type); put("\n");
    reset();
}
