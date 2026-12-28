/* From which clock the processor and its L2 cache run, at which voltages, and how hot the chip is: speed_report, which only
 * reads. And a test that makes both faster (build.py --speed-test), with a limit on the temperature.
 * Sources in reference/mako-kernel: arch/arm/mach-msm/acpuclock-8064.c, acpuclock-krait.c, msm-krait-l2-accessors.c (clocks and
 * speed grade), saw-regulator.c and spm-v2.c (core voltage); drivers/mfd/pm8921-core.c and drivers/regulator/pm8xxx-regulator.c
 * (the power chip's registers); drivers/thermal/msm8960_tsens.c (temperature).
 * The processor's own cycle counter stood still when we tried it (run m5-h-1), so its speed is measured with a loop. */
#include "storage.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define CLOCKS_PA 0x00900000u /* temperature sensors at 0x3620; the processors' PLLs: 0 at 0x3200, the L2 cache's at 0x3300 */
#define FUSES_PA 0x00700000u
#define SAW0_PA 0x02089000u   /* core 0's link to its regulator, PM8921 S5 */
#define SSBI_PA 0x00500000u   /* the power chip */

static u32 irq_off(void) {
    u32 s;
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(s) : : "memory");
    return s;
}
static void irq_back(u32 s) { __asm__ volatile("msr cpsr_c, %0" : : "r"(s) : "memory"); }

static u32 l2_register(u32 number) {
    u32 value, s = irq_off();
    __asm__ volatile("mcr p15, 3, %1, c15, c0, 6\n isb\n mrc p15, 3, %0, c15, c0, 7" : "=r"(value) : "r"(number));
    irq_back(s);
    return value;
}
static void l2_register_set(u32 number, u32 value) {
    u32 s = irq_off();
    __asm__ volatile("dsb\n mcr p15, 3, %0, c15, c0, 6\n isb\n mcr p15, 3, %1, c15, c0, 7\n isb" : : "r"(number), "r"(value) : "memory");
    irq_back(s);
}

static void one(const char *name, u32 choice, uintptr_t pll) {
    put(name); put_hex(choice);
    choice &= 3;
    if (choice == 1 || choice == 2) { put(", "); put_number(REG(pll + 8) * 27 / choice); put(" MHz from its PLL"); }
    else put(", not on its PLL");
}

/* Additions that wait for each other, 64 per round: one cycle each [unverified], so this is MHz if that holds, and a
 * fair comparison between runs in any case. The shortest of several tries is the one without an interrupt. */
static u32 measured_mhz(void) {
    u32 best = ~0u;
    for (u32 i = 0; i < 8; i++) {
        u32 rounds = 20000, x = 0, start = dgt();
        __asm__ volatile("1:\n .rept 64\n add %1, %1, #1\n .endr\n subs %0, %0, #1\n bne 1b" : "+r"(rounds), "+r"(x) : : "cc");
        u32 took = dgt() - start;
        if (took < best) best = took;
    }
    return 20000u * 64 / best * 675 / 100; /* the DGT runs at 6.75 MHz */
}

static u32 fuse_field(u32 fuses, u32 first, u32 spare, u32 mask) {
    u32 v = fuses >> first & mask;
    return v == mask ? fuses >> spare & mask : v;
}

static u32 power_chip(uintptr_t ssbi, u32 command) {
    REG(ssbi) = command;
    for (u32 start = dgt(); dgt() - start < 6750;) {
        u32 status = REG(ssbi + 4);
        if (status >> 27 & 1) return status & 0xff;
    }
    return 0xbad;
}
static u32 chip_read(uintptr_t ssbi, u32 reg) { return power_chip(ssbi, 1u << 24 | reg << 8); }
/* A test register shows the bank whose number was written last; without bit 7 the write changes nothing else. */
static u32 bank_read(uintptr_t ssbi, u32 reg, u32 bank) { power_chip(ssbi, reg << 8 | bank << 4); return chip_read(ssbi, reg); }

void speed_report(void) {
    uintptr_t clocks = ml_io_map(CLOCKS_PA, 0x4000), fuses = ml_io_map(FUSES_PA, 0x1000), saw = ml_io_map(SAW0_PA, 0x1000),
              ssbi = ml_io_map(SSBI_PA, 0x1000);
    one("[shim] processor clock ", l2_register(0x4501), clocks + 0x3200);
    one("; L2 cache ", l2_register(0x0500), clocks + 0x3300);
    put("; loop: "); put_number(measured_mhz()); put(" million additions per second\n");

    u32 grade = REG(fuses + 0xC0); /* an all-ones field means: see the spare one; still all ones: 0 */
    put("[shim] speed grade "); put_number(fuse_field(grade, 0, 4, 15));
    put(", voltage grade "); put_number(fuse_field(grade, 10, 13, 7));
    u32 level = REG(saw + 0x10) & 0xff; /* what was last sent to the regulator; band 2 is 700 mV and up */
    put("; core "); put_hex(level);
    if (level >> 6 == 2) { put(" = "); put_number((700000 + (level & 63) * 12500) / 1000); put(" mV"); }
    put(", control "); put_hex(REG(saw + 0x14)); put(", id "); put_hex(REG(saw + 4)); put(", avs "); put_hex(REG(saw + 0x18));
    /* dig: S3, control 0x1E0, 750 mV + 12.5 a step in band 2 if bank 7 has bit 1. mem: L24, 750 mV + 12.5 a step unless bit 6. */
    u32 s3 = chip_read(ssbi, 0x1e0), l24 = chip_read(ssbi, 0x0dc);
    put("\n[shim] core supply S5 "); put_hex(chip_read(ssbi, 0x025));
    put(", dig S3 "); put_hex(s3); put(" banks 1 and 7 "); put_hex(bank_read(ssbi, 0x1e5, 1)); put(" "); put_hex(bank_read(ssbi, 0x1e5, 7));
    if (s3 >> 6 == 2) { put(" = "); put_number((750000 + (s3 & 63) * 12500) / 1000); put(" mV if advanced"); }
    put(", mem L24 "); put_hex(l24);
    if (!(l24 & 0x40)) { put(" = "); put_number((750000 + (l24 & 63) * 12500) / 1000); put(" mV"); }
    put(", PLL switch LVS7 "); put_hex(chip_read(ssbi, 0x06c));
    put("\n[shim] temperature sensors: control "); put_hex(REG(clocks + 0x3620));
    put(", limits "); put_hex(REG(clocks + 0x3624)); put(", sensor 7 "); put_hex(REG(clocks + 0x3664 + 8));
    put(", its calibration "); put_hex(REG(fuses + 0x404 + 4) >> 24); put(" "); put_hex(REG(fuses + 0x414 + 4) >> 24);
    put("\n");
}

/* ---- temperature: tsens_hw_init and tsens_calib_sensors8960 in msm8960_tsens.c, slopes from board-mako.c:1355 ---- */
#define SENSORS 11
#define TOO_HOT 60 /* degrees; Linux's own limit (board-mako.c, msm_thermal_pdata) */
static uintptr_t clocks, fuses, acc0, gcc;
static u32 sensors_on, limit = TOO_HOT, hottest, too_hot;

static void wait_us(u32 us) { for (u32 start = dgt(); dgt() - start < us * 27 / 4 + 1;) {} }

static u32 fuse_byte(u32 at) { return REG(fuses + (at & ~3u)) >> (at & 3) * 8 & 0xff; }

/* Whole degrees; 0 if the chip has no calibration for the sensor, or it is below 0. */
static u32 degrees(u32 n) {
    static const uint16_t slope[SENSORS] = {1176, 1176, 1154, 1176, 1111, 1132, 1132, 1199, 1132, 1199, 1132};
    u32 calibration = fuse_byte(0x414 + n), code = REG(clocks + 0x3628 + 4 * n + (n >= 5 ? 40 : 0)) & 0xff;
    if (!calibration) calibration = fuse_byte(0x404 + n);
    u32 plus = 30000 + code * slope[n] + 500, minus = calibration * slope[n];
    return calibration && plus > minus ? (plus - minus) / 1000 : 0;
}

static u32 look(void) {
    u32 most = 0;
    for (u32 n = 0; n < SENSORS; n++) { u32 d = degrees(n); if (d > most) most = d; }
    if (most > hottest) hottest = most;
    return most;
}

static int start_sensors(void) {
    u32 control = REG(clocks + 0x3620);
    REG(clocks + 0x3620) = control | 2; /* reset */
    control |= 1u << 26 | 1u << 18 | ((1u << SENSORS) - 1) << 3;
    REG(clocks + 0x3620) = control;
    REG(clocks + 0x3660) |= 15; /* no interrupts */
    REG(clocks + 0x3620) = control | 1;
    REG(clocks + 0x3640) = (REG(clocks + 0x3640) & ~15u) | 0x9b;
    REG(clocks + 0x3624) = 0xff00df50;
    for (u32 i = 0; i < 100; i++) {
        wait_us(1000);
        if (REG(clocks + 0x363c) & 0x80) return 1;
    }
    return 0;
}

/* ---- clocks: init_clock_sources and hfpll_init in acpuclock-krait.c, numbers from acpuclock-8064.c ---- */
struct clock { u32 choice; uintptr_t *second_at; u32 second_offset, pll; };
static const struct clock core0 = {0x4501, &acc0, 0x14, 0x3200}, l2 = {0x0500, &gcc, 0x28, 0x3300};

/* Runs on the PLL at 27 MHz x multiplier; meanwhile on the 384 MHz source. Changes no voltage: only for what the
 * supplies already allow (docs/NOTES.md, "Processor speed"). */
static void set_clock(const struct clock *c, u32 multiplier) {
    uintptr_t pll = clocks + c->pll;
    u32 s = irq_off(), v;
    REG(*c->second_at + c->second_offset) = 3;
    v = l2_register(c->choice) | 1u << 4; /* 8064 erratum: no gating of the second source while it is switched */
    l2_register_set(c->choice, v);
    v = (v & ~(3u << 2)) | 2u << 2;
    l2_register_set(c->choice, v);
    v &= ~(1u << 4);
    l2_register_set(c->choice, v);
    __asm__ volatile("dsb");
    wait_us(1);
    v &= ~3u;
    l2_register_set(c->choice, v);
    __asm__ volatile("dsb");
    wait_us(1);
    REG(pll) = 0;
    REG(pll + 0x04) = 0x7845C665;
    REG(pll + 0x0c) = 0;
    REG(pll + 0x10) = 1;
    REG(pll + 0x14) = 0x0108C000;
    REG(pll + 0x08) = multiplier;
    REG(pll) = 2;
    __asm__ volatile("dsb");
    wait_us(10);
    REG(pll) = 6;
    __asm__ volatile("dsb");
    wait_us(60);
    REG(pll) = 7;
    __asm__ volatile("dsb");
    v &= ~(3u << 6);
    l2_register_set(c->choice, v);
    l2_register_set(c->choice, v | 1);
    __asm__ volatile("dsb");
    wait_us(1);
    irq_back(s);
}
#define CORE_SLOW 0x22 /* 918 MHz, what the bootloader leaves */
#define CORE_FAST 0x26 /* 1026 */
#define L2_FAST 0x18   /* 648 */

/* From the timer interrupt, four times a second as in Linux. */
void speed_tick(void) {
    static u32 last;
    u32 now = dgt();
    if (!sensors_on || now - last < 6750000 / 4) return;
    last = now;
    u32 d = look();
    if (d < limit || too_hot) return;
    too_hot = d;
    set_clock(&core0, CORE_SLOW);
}

/* ---- the test ---- */
#define thread_start ((int (*)(void (*)(void *, int), void *, void **))0x80042c15)
#define sleep_ms ((void (*)(u32))0x80328fd1)
#define AREA_WORDS (4u << 18) /* 4 MiB, twice the L2 cache */
#define LINES 3072u           /* 384 KiB, as in tools/speedtest.c */
u32 *speed_test_area; /* build.py: behind the RAM disk */

/* Fills the area with numbers, then reads them back into a checksum. */
static u32 area_checksum(u32 seed) {
    u32 x = seed, h = 0x811c9dc5u;
    for (u32 i = 0; i < AREA_WORDS; i++) { x = x * 1664525u + 1013904223u; speed_test_area[i] = x; }
    for (u32 i = 0; i < AREA_WORDS; i++) h = (h ^ speed_test_area[i]) * 0x01000193u;
    return h;
}

static u32 l2_read_time(void) { /* hundredths of a nanosecond */
    u32 best = ~0u;
    for (u32 i = 0; i < LINES; i++) speed_test_area[i * 32] = (i + 1027) % LINES;
    for (u32 i = 0; i < 20; i++) {
        u32 at = 0, start = dgt();
        for (u32 n = 0; n < LINES * 4; n++) at = *(volatile u32 *)&speed_test_area[at * 32];
        __asm__ volatile("" : : "r"(at));
        u32 took = dgt() - start;
        if (took < best) best = took;
    }
    return best * 14815 / (LINES * 4);
}

#define SEEDS 4
static u32 expected[SEEDS], rounds, wrong;
static void checksums(int first) {
    for (u32 i = 0; i < SEEDS; i++) {
        u32 h = area_checksum(i + 1);
        if (first) expected[i] = h;
        else { rounds++; if (h != expected[i]) wrong++; }
        sleep_ms(1);
    }
}

static void state(const char *name) {
    put("[shim] speed test, "); put(name);
    put(": core "); put_hex(l2_register(0x4501)); put(" x "); put_number(REG(clocks + 0x3208));
    put(", L2 "); put_hex(l2_register(0x0500)); put(" x "); put_number(REG(clocks + 0x3308));
    put("; "); put_number(measured_mhz()); put(" million additions per second, L2 read ");
    put_number(l2_read_time()); put("/100 ns; checksums "); put_number(rounds);
    put(", wrong "); put_number(wrong);
    put("; "); put_number(look()); put(" degrees\n");
}

/* Turns the temperature limit on. 0 if the supplies, the clock or the temperature aren't as expected: then change nothing. */
static int prepare(void) {
    clocks = ml_io_map(CLOCKS_PA, 0x4000);
    fuses = ml_io_map(FUSES_PA, 0x1000);
    acc0 = ml_io_map(0x02088000, 0x1000);
    gcc = ml_io_map(0x02011000, 0x1000);
    uintptr_t ssbi = ml_io_map(SSBI_PA, 0x1000), saw = ml_io_map(SAW0_PA, 0x1000);
    /* Only from the state measured in run m7-a-1. */
    u32 core = REG(saw + 0x10) & 0xff, dig = chip_read(ssbi, 0x1e0), mem = chip_read(ssbi, 0x0dc), pll = chip_read(ssbi, 0x06c);
    if (core != 0xa4 || dig != 0x98 || mem != 0x98 || !(pll & 0x80) || REG(clocks + 0x3208) != CORE_SLOW) {
        put("[shim] speed: supplies or clock not as measured, nothing changed\n");
        return 0;
    }
    int ready = start_sensors();
    put("[shim] speed, sensors:");
    for (u32 n = 0; n < SENSORS; n++) { put(" "); put_number(degrees(n)); }
    put(ready ? " degrees\n" : ", not ready\n");
    u32 warmth = look();
    if (!ready || warmth < 15 || warmth >= 50 || !degrees(7)) { put("[shim] speed: no sensible temperature, nothing changed\n"); return 0; }
    sensors_on = 1;
    return 1;
}

/* For iOS itself (build.py --fast): the speeds that the test below proved. */
u32 speed_fast; /* build.py */
void speed_up(void) {
    if (!speed_fast || !prepare()) return;
    put("[shim] speed: L2 to 648 MHz, core to 1026\n");
    set_clock(&l2, L2_FAST);
    set_clock(&core0, CORE_FAST);
    put("[shim] speed: now "); put_number(measured_mhz()); put(" million additions per second\n");
}

/* Every 10 s, from the timer interrupt. */
void speed_state(void) {
    if (!sensors_on) return;
    put("[shim] speed: core "); put_number(REG(clocks + 0x3208) * 27);
    put(" MHz, L2 "); put_number(REG(clocks + 0x3308) * 27);
    put("; "); put_number(look()); put(" degrees, hottest "); put_number(hottest);
    if (too_hot) { put(", slowed down at "); put_number(too_hot); }
    put("\n");
}

static void test(void *a, int b) {
    (void)a; (void)b;
    if (!prepare()) goto end;
    checksums(1);
    checksums(0);
    state("before");
    put("[shim] speed test: L2 to 648 MHz\n");
    set_clock(&l2, L2_FAST);
    checksums(0);
    state("L2 faster");
    put("[shim] speed test: core to 1026 MHz\n");
    set_clock(&core0, CORE_FAST);
    checksums(0);
    state("both faster");
    for (u32 part = 0; part < 5; part++) {
        for (u32 start = dgt(); dgt() - start < 5 * 6750000u;) checksums(0);
        state("under load");
    }
    if (!too_hot) { /* does the limit work? */
        limit = 1;
        sleep_ms(600);
        put(too_hot ? "[shim] speed test: limit set to 1 degree, it slowed down\n" : "[shim] speed test: LIMIT DOESN'T WORK\n");
    } else { put("[shim] speed test: got too hot, "); put_number(too_hot); put(" degrees\n"); }
    checksums(0);
    state("after the limit");
    put("[shim] speed test end, hottest "); put_number(hottest); put(" degrees\n");
end:
    for (;;) sleep_ms(1000000);
}

void speed_test_start(void) {
    static u32 done;
    void *thread;
    if (speed_test_area && __sync_bool_compare_and_swap(&done, 0, 1)) thread_start(test, 0, &thread);
}
