/* The Nexus 4's battery, only read: voltage and current, measured by the power chip PM8921, and whether it is charging. iOS gets them through
 * its own class IOPMPowerSource, as in m0xnu and 5420Xnu (GPL-3.0). Nothing here writes to the charger, to a supply or to the chip's trim.
 *
 * The thread of the buttons is the only one that may use the power chip, so it measures: battery_step does a few transfers each round
 * and never waits for a result. Telling iOS can take a while (it goes through every program that listens), so that has a thread of its own.
 *
 * AtCriticalLevel is never set: SpringBoard switches the phone off or restarts it at once then. The remaining time is always given as 0, unknown:
 * from 1 to 19 minutes powerd warns.
 *
 * Sources, all in reference/mako-kernel: drivers/hwmon/pm8xxx-adc.c and pm8xxx-adc-scale.c (voltage), drivers/power/pm8xxx-ccadc.c (current),
 * drivers/power/pm8921-charger.c (lines), lge/mako/board-mako-pmic.c (table and resistances). docs/NOTES.md, "Battery level: reading". */
#include "storage.h"
#include "buttons.h"
#include "battery.h"

typedef uint32_t u32;
#define sleep_ms ((void (*)(u32))0x80328fd1)
#define thread_start ((int (*)(void (*)(void *, int), void *, void **))0x80042c15)
/* The kernel's own, by name: tools/analysis/syms.py */
#define source_new ((void *(*)(void))0x8034aa8d)
#define source_update ((void (*)(void *))0x8034ad6d)
#define source_connected ((void (*)(void *, int))0x8034ae61)
#define source_can_charge ((void (*)(void *, int))0x8034aebd)
#define source_installed ((void (*)(void *, int))0x8034af19)
#define source_charging ((void (*)(void *, int))0x8034af75)
#define source_capacity ((void (*)(void *, u32))0x8034b089)
#define source_capacity_most ((void (*)(void *, u32))0x8034b0dd)
#define source_time ((void (*)(void *, int))0x8034b131)
#define source_current ((void (*)(void *, int))0x8034b189)
#define source_voltage ((void (*)(void *, u32))0x8034b1e1)
#define attach ((int (*)(void *, void *))0x803326dd)
#define register_service ((void (*)(void *, u32))0x80333001)

enum { LINE_BLOCK = 0x1C0, LINE_STATE = 0x1C3, MONITOR = 0x224, /* the last is only read */
       CURRENT = 0x190, CURRENT_ANALOG = 0x192, CURRENT_DIGITAL = 0x193, CURRENT_INPUT = 0x194, CURRENT_HIGH = 0x195, CURRENT_LOW = 0x196,
       VOLTAGE = 0x197, VOLTAGE_CHANNEL = 0x198, VOLTAGE_ANALOG = 0x199, VOLTAGE_DIGITAL = 0x19A, VOLTAGE_INPUT = 0x19B, VOLTAGE_HIGH = 0x19C, VOLTAGE_LOW = 0x19D };
#define START 0x80u
#define READY 0x40u

#define ROUND_TICKS (1000 * TOUCH_TICKS_PER_MS) /* a measurement each second */
#define PATIENCE 25     /* steps of 8 ms for one result; Linux waits up to 200 ms */
#define TRIES 5u        /* transfers without an answer in one measurement; the step is done again */
#define AVERAGED 32u    /* measurements the level is averaged over */
#define AT_LEAST 4u     /* before iOS hears anything */
#define RESISTANCE 219  /* mOhm: battery 182, connection 37 */

/* LG's table at 25 degrees: mV at rest for 0, 1, ... 10 %, then every 5 %. */
static const uint16_t rest[29] = {3000, 3223, 3347, 3430, 3501, 3563, 3612, 3648, 3664, 3670, 3674, 3689, 3725, 3750, 3764, 3775, 3791, 3809, 3831,
                                  3860, 3895, 3937, 3992, 4043, 4093, 4147, 4202, 4261, 4327};
static int percent_at(u32 n) { return n <= 10 ? (int)n : 10 + 5 * ((int)n - 10); }

/* The compiler's own signed division would go into the small space in the kernel's text (shim.ld). `by` is positive. */
static int ratio(int value, int by) { return value < 0 ? -(int)((u32)-value / (u32)by) : (int)((u32)value / (u32)by); }

static int tenths_of(int mv) { /* of a percent */
    if (mv <= rest[0]) return 0;
    for (u32 n = 1; n < 29; n++)
        if (mv < rest[n]) return 10 * percent_at(n - 1) + ratio(10 * (percent_at(n) - percent_at(n - 1)) * (mv - rest[n - 1]), rest[n] - rest[n - 1]);
    return 1000;
}

/* ---- measuring, in the thread of the buttons ---- */
enum { REFERENCE_LOW, REFERENCE_HIGH, BATTERY, ZERO, REFERENCE_CURRENT, SENSE, RESULTS };
static struct { int mv, ma, rest_mv, tenths, percent, external, charging; } now; /* ma: into the battery is positive */
static volatile u32 changing, valid; /* changing is odd while `now` is being written */
static int codes[RESULTS], lines[3], rests[AVERAGED], currents[AVERAGED], level = -1;
static u32 ready, stage, waited, unanswered, rounds_begun, dropped[4], last_drop, longest, control_before;
enum { NO_ANSWER, NO_RESULT, NOT_BELIEVED, DROPS };

static int set(u32 reg, u32 value) { return pmic_write(reg, value) >= 0; }

/* The order and the values are Linux's (pm8xxx_adc_configure, pm8xxx_adc_arb_cntrl). First off, as a start that failed halfway may have
 * begun to measure; the current's control does the same with its first write. */
static int start_voltage(u32 channel) {
    int input;
    return set(VOLTAGE, 0) && set(VOLTAGE, 0) && set(VOLTAGE_CHANNEL, channel << 4) && (input = pmic_read(VOLTAGE_INPUT)) >= 0 && set(VOLTAGE_INPUT, ((u32)input & 0x0F) | 0x90)
        && set(VOLTAGE_DIGITAL, 0xA0) && set(VOLTAGE_ANALOG, 0xA0) && set(VOLTAGE, 1) && set(VOLTAGE, 1) && set(VOLTAGE, 1 | START);
}
/* ccadc_get_rsense_voltage and pm8xxx_calib_ccadc, without programming the trim. */
static int start_current(u32 digital, u32 input, u32 analog) {
    return set(CURRENT, 3) && set(CURRENT, 3) && set(CURRENT_DIGITAL, digital) && set(CURRENT_INPUT, input) && set(CURRENT_ANALOG, analog)
        && set(CURRENT, 3 | START);
}
static int start(u32 what) {
    switch (what) {
    case REFERENCE_LOW: return start_voltage(12);  /* 0.625 V */
    case REFERENCE_HIGH: return start_voltage(13); /* 1.25 V */
    case BATTERY: return start_voltage(1);
    case ZERO: return start_current(0xE3, 0x40, 0x1B);
    case REFERENCE_CURRENT: return start_current(0xE3, 0x80, 0x1B); /* 25 mV */
    default: return start_current(0xA3, 0x10, 0x1A);
    }
}
/* 1 and the result, 0 if it isn't there yet, -1 without an answer. */
static int finish(u32 what, int *code) {
    int is_voltage = what <= BATTERY, state = pmic_read(is_voltage ? VOLTAGE : CURRENT);
    if (state < 0) return -1;
    if (is_voltage ? state != (int)(READY | 1) : ((u32)state & (START | READY)) != READY) return 0;
    int low = pmic_read(is_voltage ? VOLTAGE_LOW : CURRENT_LOW), high = pmic_read(is_voltage ? VOLTAGE_HIGH : CURRENT_HIGH);
    if (low < 0 || high < 0) return -1;
    *code = high << 8 | low;
    if (is_voltage) { set(VOLTAGE, 0); set(VOLTAGE, 0); } /* if that gets lost, the next start does it */
    return 1;
}

static int take_over(void) {
    int step = codes[REFERENCE_HIGH] - codes[REFERENCE_LOW], gain = codes[REFERENCE_CURRENT] - codes[ZERO];
    /* About 6400 and 4608 in theory. Linux believes 20 to 30 mV for the second. */
    if (step < 5000 || step > 8000 || gain < 3687 || gain > 5529) return 0;
    int mv = ratio((codes[BATTERY] - codes[REFERENCE_LOW]) * 1875, step) + 1875; /* the converter sees a third of it */
    int ma = ratio((codes[SENSE] - codes[ZERO]) * 2500, gain);                   /* 25 mV over 10 mOhm */
    if (mv < 2800 || mv > 4600 || ma < -5000 || ma > 5000) return 0;
    rests[valid % AVERAGED] = mv - ma * RESISTANCE / 1000;
    currents[valid % AVERAGED] = ma;
    u32 count = valid + 1 < AVERAGED ? valid + 1 : AVERAGED;
    int sum = 0, recent = 0;
    for (u32 i = 0; i < count; i++) sum += rests[i];
    for (u32 i = 0; i < AT_LEAST && i <= valid; i++) recent += currents[(valid - i) % AVERAGED];
    int tenths = tenths_of(ratio(sum, (int)count));
    /* The number moves only when the level is clearly in the next percent. */
    if (level < 0 || valid < AT_LEAST || tenths - 10 * level > 8 || 10 * level - tenths > 8) level = (tenths + 5) / 10;
    int external = lines[0] >> 7 & 1, wireless = lines[2] >> 2 & 1, chip = lines[1] & 3;
    changing++;
    __asm__ volatile("" : : : "memory");
    now.mv = mv;
    now.ma = ma;
    now.rest_mv = ratio(sum, (int)count);
    now.tenths = tenths;
    now.percent = level;
    now.external = external | wireless;
    now.charging = now.external && (chip || recent > (now.charging ? 20 : 50) * (int)AT_LEAST);
    __asm__ volatile("" : : : "memory");
    changing++;
    valid++;
    return 1;
}

static void end_round(int why) {
    if (why >= 0) { dropped[why]++; last_drop = stage; }
    stage = 0;
}
static void again(void) { if (++unanswered >= TRIES) end_round(NO_ANSWER); } /* else the same stage once more */

/* stage 0 waits for the next second; then for each result one to start it and one to fetch it; the lines at the end. */
static void step(void) {
    static u32 round_at;
    if (!stage) {
        if (rounds_begun && dgt() - round_at < ROUND_TICKS) return;
        round_at = dgt();
        rounds_begun++;
        stage = 1;
        unanswered = 0;
        return;
    }
    u32 what = (stage - 1) / 2;
    if (what < RESULTS && stage & 1) {
        waited = 0;
        if (start(what)) stage++; else again();
        return;
    }
    if (what < RESULTS) {
        int got = finish(what, &codes[what]);
        if (got < 0) again();
        else if (got) stage++;
        else if (++waited >= PATIENCE) end_round(NO_RESULT);
        return;
    }
    static const uint8_t blocks[3] = {1, 2, 5};
    int found[3];
    set(CURRENT, control_before); /* as Linux leaves it after its calibration */
    for (u32 i = 0; i < 3; i++)
        if (!set(LINE_BLOCK, blocks[i]) || (found[i] = pmic_read(LINE_STATE)) < 0) { again(); return; }
    for (u32 i = 0; i < 3; i++) lines[i] = found[i];
    end_round(take_over() ? -1 : NOT_BELIEVED);
}

void battery_step(void) {
    if (!ready) return;
    u32 began = dgt();
    step();
    u32 took = dgt() - began;
    if (took > longest) longest = took;
}

/* ---- telling iOS, in a thread of its own ---- */
static void *volatile parent;
static u32 told;
void battery_parent_is(void *service) { if (!parent) parent = service; }

static void tell(void *unused, int result) {
    (void)unused; (void)result;
    void *source = 0;
    int percent = -1, external = -1, charging = -1;
    for (u32 since = 0;; since++) {
        sleep_ms(1000);
        if (valid < AT_LEAST || !parent) continue;
        u32 before = changing;
        __asm__ volatile("" : : : "memory");
        __typeof__(now) is = now;
        __asm__ volatile("" : : : "memory");
        if (before & 1 || before != changing) continue; /* one core: the other thread came in between */
        int same = percent == is.percent && external == is.external && charging == is.charging;
        if (same && since < 60) continue; /* voltage and current alone once a minute */
        int first = !source;
        if (first && !(source = source_new())) { put("[shim] battery: iOS has NO SERVICE for it\n"); return; }
        source_installed(source, 1);
        source_capacity_most(source, 100);
        source_capacity(source, (u32)is.percent);
        source_voltage(source, (u32)is.mv);
        source_current(source, is.ma);
        source_connected(source, is.external);
        source_can_charge(source, is.external);
        source_charging(source, is.charging);
        source_time(source, 0);
        if (first) {
            if (!attach(source, parent)) { put("[shim] battery: iOS's service can't be ATTACHED\n"); return; }
            register_service(source, 0);
        }
        source_update(source);
        since = 0;
        if (!same && told++ < 200) {
            put("[shim] battery: iOS told "); put_number((u32)is.percent);
            put(is.external ? " %, plugged in" : " %, not plugged in"); put(is.charging ? ", charging" : ", not charging");
            put(" at "); put_number(dgt() / 6750); put(" ms\n");
        }
        percent = is.percent;
        external = is.external;
        charging = is.charging;
    }
}

static void show(const char *name, u32 reg) { put(name); put_hex((u32)pmic_read(reg)); }

void battery_start(void) {
    static void *thread;
    int control = -1;
    for (u32 tries = 0; tries < 5 && control < 0; tries++) control = pmic_read(CURRENT);
    show("[shim] battery: monitor ", MONITOR);
    show(", voltage ", VOLTAGE);
    show(" ", VOLTAGE_INPUT);
    put(", current "); put_hex((u32)control);
    show(" ", CURRENT_ANALOG);
    show(" ", CURRENT_DIGITAL);
    show(" ", CURRENT_INPUT);
    put("\n");
    if (control < 0) { put("[shim] battery: the chip doesn't answer, LEFT ALONE\n"); return; }
    control_before = (u32)control & ~(START | READY);
    if (thread_start(tell, 0, &thread)) { put("[shim] battery: no thread\n"); return; }
    ready = 1;
}

static void put_signed(int v) { if (v < 0) put("-"); put_number((u32)(v < 0 ? -v : v)); }

/* From the timer interrupt, so only numbers and the log. */
void battery_report(void) {
    if (!ready) return;
    put("[shim] battery: "); put_signed(now.mv);
    put(" mV, "); put_signed(now.ma);
    put(" mA into it, at rest "); put_signed(now.rest_mv);
    put(" mV, level "); put_signed(now.tenths);
    put(" / 1000, shown "); put_signed(now.percent);
    put(now.external ? " %, plugged in" : " %, not plugged in"); put(now.charging ? ", charging" : ", not charging");
    put("; lines "); for (u32 i = 0; i < 3; i++) { put_hex((u32)lines[i]); put(" "); }
    put("\n[shim] battery: codes"); for (u32 i = 0; i < RESULTS; i++) { put(" "); put_number((u32)codes[i]); }
    put("; "); put_number(valid); put(" good of "); put_number(rounds_begun);
    put(", no answer "); put_number(dropped[NO_ANSWER]); put(", no result "); put_number(dropped[NO_RESULT]);
    put(", not believed "); put_number(dropped[NOT_BELIEVED]); put(", last at "); put_number(last_drop);
    put("; iOS told "); put_number(told); put(" times; longest step "); put_number(longest * 4 / 27); put(" us\n");
}
