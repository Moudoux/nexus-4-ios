/* The Nexus 4's touch screen: a Synaptics chip (RMI4) on Qualcomm's I2C controller (QUP), read by a kernel thread.
 * Programs get the fingers from the sysctl kern.n4touch, as in m0xnu and 5420Xnu (GPL-3.0); kern.n4log takes a line
 * of text for the log.
 *
 * Sources, all in reference/mako-kernel: drivers/i2c/busses/i2c-qup.c, drivers/input/touchscreen/touch_synaptics.c,
 * drivers/regulator/pm8xxx-regulator.c, arch/arm/mach-msm/clock-8960.c and lge/mako/board-mako-{input,gpiomux}.c. */
#include "storage.h"
#include "touch.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define sleep_ms ((void (*)(u32))0x80328fd1)
#define delay_us ((void (*)(u32))0x80329111)
#define thread_start ((int (*)(void (*)(void *, int), void *, void **))0x80042c15)

/* ---- power: PM8921 L15 (3.3 V) and L22 (1.8 V) ---- */
#define SSBI_PA 0x00500000u
#define SSBI_READ (1u << 24)
#define SSBI_DONE (1u << 27)
static uintptr_t ssbi;

static int pmic(u32 command) {
    REG(ssbi) = command;
    for (u32 i = 0; i < 1000; i++) {
        u32 status = REG(ssbi + 4);
        if (status & SSBI_DONE) return status & 0xff;
        delay_us(1);
    }
    return -1;
}
static int pmic_read(u32 reg) { return pmic(SSBI_READ | reg << 8); }
static int pmic_write(u32 reg, u32 value) { return pmic(reg << 8 | value); }

/* The test register has banks: write the number to read one, with bit 7 to write it. The voltage is
 * base + (2 * program + fine) * step; a new one counts from the write to the control register. */
static int supply(u32 control, u32 program, u32 fine, u32 high_range) {
    u32 test = control + 1;
    int old = pmic_read(control);
    if (pmic_write(test, 2 << 4) < 0) return -1;
    int bank2 = pmic_read(test);
    if (pmic_write(test, 4 << 4) < 0) return -1;
    int bank4 = pmic_read(test);
    if (old < 0 || bank2 < 0 || bank4 < 0) return -1;
    pmic_write(test, 0x80 | 2 << 4 | ((u32)bank2 & 0x01) | 0x08 | fine << 1);
    pmic_write(test, 0x80 | 4 << 4 | ((u32)bank4 & 0x0e) | high_range);
    pmic_write(control, 0x80 | ((u32)old & 0x40) | program); /* on, normal power mode */
    int now = pmic_read(control);
    put("[shim] touch: supply "); put_hex(control);
    put(" was "); put_hex((u32)old); put(" "); put_hex((u32)bank2); put(" "); put_hex((u32)bank4);
    put(", is "); put_hex((u32)now); put("\n");
    return now >= 0 && (now & 0x9f) == (int)(0x80 | program) ? 0 : -1;
}

/* ---- I2C ---- */
#define CLOCKS_PA 0x00900000u
#define TLMM_PA 0x00800000u
#define GSBI3_PA 0x16200000u
#define QUP_PA 0x16280000u
#define PIN(n) (0x1000 + 0x10 * (n))
#define PIN_ATTENTION 6
#define PIN_SDA 8
#define PIN_SCL 9
#define PIN_RESET 33
enum { CONFIG = 0, STATE = 4, IO_MODE = 8, SW_RESET = 0xc, OPERATIONAL = 0x18, ERROR_FLAGS = 0x1c, ERROR_ENABLE = 0x20,
       OUT_FIFO = 0x110, READ_COUNT = 0x208, IN_FIFO = 0x218, CLOCK = 0x400, STATUS = 0x404 };
enum { TAG_START = 1 << 8, TAG_DATA = 2 << 8, TAG_STOP = 3 << 8, TAG_RECEIVE = 4 << 8 };
#define ADDRESS 0x20u
#define MOST_BYTES 16u /* in one go, well within the FIFO */
static uintptr_t qup, tlmm;
static u32 last_status;

static int state_is(u32 mask, u32 value) {
    for (u32 i = 0; i < 1000; i++) {
        u32 state = REG(qup + STATE);
        if (state & 4 && (state & mask) == value) return 1;
        delay_us(1);
    }
    return 0;
}
static int go_to(u32 state) {
    if (!state_is(0, 0)) return 0;
    REG(qup + STATE) = state;
    return state_is(3, state);
}

/* Up to two words of tagged bytes; `receive` is how many come back. 0 when it worked. */
static int transfer(u32 first, u32 second, uint8_t *to, u32 receive) {
    REG(qup + SW_RESET) = 1;
    if (!state_is(3, 0)) return 1;
    REG(qup + CONFIG) = 0;
    REG(qup + OPERATIONAL) = 0xff0;
    REG(qup + ERROR_ENABLE) = 0x7c;
    REG(qup + CONFIG) = 2 << 8 | 0xf; /* I2C, 16 bits per entry */
    REG(qup + CLOCK) = 0;
    REG(qup + STATUS) = 0xfffffc;
    if (!state_is(0x10, 0x10)) return 2;
    REG(qup + IO_MODE) = 1 << 14 | 1 << 15; /* two entries per word */
    REG(qup + READ_COUNT) = receive;
    if (!go_to(1)) return 3;
    REG(qup + CLOCK) = 3 << 8 | 28; /* 24 MHz to 384 kHz */
    if (!go_to(3)) return 4;
    REG(qup + OUT_FIFO) = first;
    REG(qup + OUT_FIFO) = second;
    if (!go_to(1)) return 5;
    u32 got = 0;
    for (u32 i = 0; i < 400; i++) {
        delay_us(10);
        u32 status = last_status = REG(qup + STATUS), operational = REG(qup + OPERATIONAL);
        if (status & 0x38000fc || REG(qup + ERROR_FLAGS) & 0x7c) return 6;
        while (got < receive && REG(qup + OPERATIONAL) & 1 << 5) {
            u32 word = REG(qup + IN_FIFO);
            to[got++] = word;
            if (got < receive) to[got++] = word >> 16;
        }
        /* everything sent, and the bus free again */
        if (got == receive && !(operational & 1 << 4) && !(status & 1 << 8)) return 0;
    }
    return 7;
}

static int read_registers(u32 reg, uint8_t *to, u32 bytes) {
    for (u32 n; bytes; reg += n, to += n, bytes -= n) {
        n = bytes < MOST_BYTES ? bytes : MOST_BYTES;
        int failed = transfer(TAG_START | ADDRESS << 1 | (TAG_DATA | reg) << 16, TAG_START | ADDRESS << 1 | 1 | (TAG_RECEIVE | n) << 16, to, n);
        if (failed) return failed;
    }
    return 0;
}
static int write_register(u32 reg, u32 value) {
    return transfer(TAG_START | ADDRESS << 1 | (TAG_DATA | reg) << 16, TAG_STOP | value, 0, 0);
}

static void bus_on(void) {
    uintptr_t clocks = ml_io_map(CLOCKS_PA, 0x4000), gsbi = ml_io_map(GSBI3_PA, 0x1000);
    REG(clocks + 0x2a00) |= 1 << 4; /* GSBI3's bus clock, before anything touches the controller */
    __asm__ volatile("dsb");
    delay_us(10);
    /* 24 MHz: PLL8 / 4 * 1/4, programmed with the counter in reset (bit 7) */
    u32 ns = REG(clocks + 0x2a0c) & ~(0xff0000u | 0x7f | 1 << 8 | 1 << 9 | 1 << 11);
    REG(clocks + 0x2a0c) = ns | 1 << 7;
    REG(clocks + 0x2a08) = 1 << 16 | 0xfb;
    ns = (ns & ~(1u << 7)) | 0xfc0000 | 2 << 5 | 3 << 3 | 3;
    REG(clocks + 0x2a0c) = ns | 1 << 7;
    REG(clocks + 0x2a0c) = ns | 1 << 8;
    REG(clocks + 0x2a0c) = ns | 1 << 8 | 1 << 11;
    REG(clocks + 0x2a0c) = ns | 1 << 8 | 1 << 11 | 1 << 9;
    __asm__ volatile("dsb");
    delay_us(10);
    REG(tlmm + PIN(PIN_SDA)) = REG(tlmm + PIN(PIN_SCL)) = 1 << 2 | 3 << 6; /* function 1, 8 mA, no pull */
    REG(gsbi) = 2 << 4;                                                     /* I2C */
    __asm__ volatile("dsb");
}

/* ---- the chip ---- */
static uint8_t device_control, device_data, finger_data;
static struct touch_state state;
static u32 reads, failures, resets, last_failure;

static void chip_reset(void) {
    REG(tlmm + PIN(PIN_RESET) + 4) = 0;
    REG(tlmm + PIN(PIN_RESET)) = 1 << 9; /* output, 2 mA */
    __asm__ volatile("dsb");
    sleep_ms(20);
    REG(tlmm + PIN(PIN_RESET) + 4) = 2;
    __asm__ volatile("dsb");
    sleep_ms(200);
}

static int chip_start(void) {
    uint8_t entry[6], enabled, size[4];
    device_data = finger_data = 0;
    int failed = write_register(0xff, 0); /* page 0 */
    if (failed) return failed;
    u32 finger_control = 0, found = 0;
    for (u32 at = 0xe9; at > 10; at -= 6) { /* what the chip can do: bases of query, command, control, data; version; number */
        if ((failed = read_registers(at, entry, 6))) return failed;
        if (!entry[5]) break;
        if (!resets) { put("[shim] touch: function "); put_hex(entry[5]); put(" control "); put_hex(entry[2]); put(" data "); put_hex(entry[3]); put("\n"); }
        if (entry[5] == 0x01) { device_control = entry[2]; device_data = entry[3]; found |= 1; }
        if (entry[5] == 0x11) { finger_control = entry[2]; finger_data = entry[3]; found |= 2; }
    }
    if (found != 3) return 8;
    if ((failed = write_register(device_control, 0x84))) return failed; /* don't sleep, configured */
    if ((failed = read_registers(device_control + 1u, &enabled, 1))) return failed;
    if ((failed = write_register(device_control + 1u, enabled | 4))) return failed; /* tell about fingers */
    if ((failed = read_registers(finger_control + 6, size, 4))) return failed;
    if (!resets) { put("[shim] touch: ready, "); put_number(size[0] | size[1] << 8); put(" x "); put_number(size[2] | size[3] << 8); put("\n"); }
    return read_registers(device_data + 1u, &enabled, 1); /* clears what is pending */
}

/* 0, or why the chip has to start again. */
static int fingers(void) {
    uint8_t device[2], raw[3 + 5 * FINGERS];
    int failed = read_registers(device_data, device, 2);
    if (failed) return failed;
    if (device[0] & 0x80 || (device[0] & 3) == 3) return 9; /* restarted by itself, or broken */
    if (!(device[1] & 4)) return 0;
    if ((failed = read_registers(finger_data, raw, sizeof raw))) return failed;
    reads++;
    struct touch_state next = state;
    next.count = 0;
    for (u32 i = 0; i < FINGERS; i++) {
        const uint8_t *f = raw + 3 + 5 * i;
        u32 present = raw[i / 4] >> i % 4 * 2 & 3;
        if (present == 1) {
            next.finger[i].x = f[0] << 4 | (f[2] & 15);
            next.finger[i].y = f[1] << 4 | f[2] >> 4;
            next.finger[i].down = 1;
        } else if (!present) next.finger[i].down = 0;
        next.count += next.finger[i].down;
    }
    static u32 told;
    if (!next.count != !state.count && told < 60) { /* where the first finger went down, or was when the last one left */
        told++;
        put(next.count ? "[shim] touch: down " : "[shim] touch: up "); put_number(next.finger[0].x);
        put(", "); put_number(next.finger[0].y); put("\n");
    }
    next.sequence++;
    state = next;
    return 0;
}

static void lift(void) {
    for (u32 i = 0; i < FINGERS; i++) state.finger[i].down = 0;
    state.count = 0;
    state.sequence++;
}

static void run(void *unused, int result) {
    (void)unused; (void)result;
    ssbi = ml_io_map(SSBI_PA, 0x1000);
    tlmm = ml_io_map(TLMM_PA, 0x4000);
    if (supply(0x0ca, 15, 1, 1) || supply(0x0d8, 6, 0, 0)) put("[shim] touch: a supply didn't take the setting\n");
    bus_on();
    qup = ml_io_map(QUP_PA, 0x1000);
    for (;;) {
        chip_reset();
        int failed = chip_start();
        if (!failed) resets++;
        while (!failed) {
            sleep_ms(8);
            if (!(REG(tlmm + PIN(PIN_ATTENTION) + 4) & 1)) failed = fingers();
        }
        last_failure = (u32)failed;
        if (state.count) lift();
        if (++failures <= 5) { put("[shim] touch: problem "); put_number((u32)failed); put(", status "); put_hex(last_status); put("\n"); }
        sleep_ms(failures < 20 ? 100 : 5000);
    }
}

/* ---- for programs ---- */
struct sysctl_oid {
    void *parent, *link;
    int number;
    u32 kind;
    void *arg1;
    int arg2;
    const char *name;
    int (*handler)(struct sysctl_oid *, void *, int, void *);
    const char *format, *description;
    int version, references;
};
#define sysctl_register ((void (*)(struct sysctl_oid *))0x802b3fa5)
#define sysctl_opaque ((int (*)(struct sysctl_oid *, void *, int, void *))0x802b460d)
#define KERN_CHILDREN ((void *)0x80412174)
#define READABLE 0x90800005u /* opaque, by anyone, without the old big lock */
#define WRITABLE 0x40000000u

static u32 asked;
static int give_touch(struct sysctl_oid *oid, void *a, int b, void *request) {
    (void)a; (void)b;
    struct touch_state now = state;
    asked++;
    return sysctl_opaque(oid, &now, sizeof now, request);
}
static int take_line(struct sysctl_oid *oid, void *a, int b, void *request) {
    (void)a; (void)b;
    char line[LOG_LINE];
    for (u32 i = 0; i < sizeof line; i++) line[i] = 0;
    int error = sysctl_opaque(oid, line, sizeof line, request);
    line[sizeof line - 1] = 0;
    if (!error && line[0]) { put("[user] "); put(line); put("\n"); }
    return error;
}
static struct sysctl_oid touch_oid = {.parent = KERN_CHILDREN, .number = -1, .kind = READABLE, .name = "n4touch", .handler = give_touch,
                                      .format = "S", .description = "", .version = 1};
static struct sysctl_oid log_oid = {.parent = KERN_CHILDREN, .number = -1, .kind = READABLE | WRITABLE, .name = "n4log", .handler = take_line,
                                    .format = "S", .description = "", .version = 1};

static void *thread;
void touch_start(void) {
    if (thread) return;
    sysctl_register(&touch_oid);
    sysctl_register(&log_oid);
    if (thread_start(run, 0, &thread)) put("[shim] touch: no thread\n");
}

void touch_report(void) {
    if (!thread) return;
    put("[shim] touch: "); put_number(reads);
    put(" reads, asked "); put_number(asked);
    put(" times, started "); put_number(resets);
    put(" times, "); put_number(failures);
    put(" problems, last "); put_number(last_failure);
    put("\n");
}
