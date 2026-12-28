/* Qualcomm's I2C controller (QUP), without its interrupt: for the touch screen (touch.c) and the light (light.c).
 *
 * Sources, all in reference/mako-kernel: drivers/i2c/busses/i2c-qup.c, arch/arm/mach-msm/clock-8960.c (:66 to :68, the clocks of each GSBI)
 * and lge/mako/board-mako-gpiomux.c. */
#include "i2c.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define delay_us ((void (*)(u32))0x80329111)

#define CLOCKS_PA 0x00900000u
#define TLMM_PA 0x00800000u
#define PIN(n) (0x1000 + 0x10 * (n))
enum { CONFIG = 0, STATE = 4, IO_MODE = 8, SW_RESET = 0xc, OPERATIONAL = 0x18, ERROR_FLAGS = 0x1c, ERROR_ENABLE = 0x20,
       OUT_FIFO = 0x110, READ_COUNT = 0x208, IN_FIFO = 0x218, CLOCK = 0x400, STATUS = 0x404 };
enum { TAG_START = 1 << 8, TAG_DATA = 2 << 8, TAG_STOP = 3 << 8, TAG_RECEIVE = 4 << 8 };
#define MOST_BYTES 16u /* in one go, well within the FIFO */

static int state_is(uintptr_t qup, u32 mask, u32 value) {
    for (u32 i = 0; i < 1000; i++) {
        u32 state = REG(qup + STATE);
        if (state & 4 && (state & mask) == value) return 1;
        delay_us(1);
    }
    return 0;
}
static int go_to(uintptr_t qup, u32 state) {
    if (!state_is(qup, 0, 0)) return 0;
    REG(qup + STATE) = state;
    return state_is(qup, 3, state);
}

/* Up to two words of tagged bytes; `receive` is how many come back. 0 when it worked. */
static int transfer(struct i2c *bus, u32 first, u32 second, uint8_t *to, u32 receive) {
    uintptr_t qup = bus->qup;
    REG(qup + SW_RESET) = 1;
    if (!state_is(qup, 3, 0)) return 1;
    REG(qup + CONFIG) = 0;
    REG(qup + OPERATIONAL) = 0xff0;
    REG(qup + ERROR_ENABLE) = 0x7c;
    REG(qup + CONFIG) = 2 << 8 | 0xf; /* I2C, 16 bits per entry */
    REG(qup + CLOCK) = 0;
    REG(qup + STATUS) = 0xfffffc;
    if (!state_is(qup, 0x10, 0x10)) return 2;
    REG(qup + IO_MODE) = 1 << 14 | 1 << 15; /* two entries per word */
    REG(qup + READ_COUNT) = receive;
    if (!go_to(qup, 1)) return 3;
    REG(qup + CLOCK) = 3 << 8 | 28; /* 24 MHz to 384 kHz */
    if (!go_to(qup, 3)) return 4;
    REG(qup + OUT_FIFO) = first;
    REG(qup + OUT_FIFO) = second;
    if (!go_to(qup, 1)) return 5;
    u32 got = 0;
    for (u32 i = 0; i < 400; i++) {
        delay_us(10);
        u32 status = bus->status = REG(qup + STATUS), operational = REG(qup + OPERATIONAL);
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

int i2c_read(struct i2c *bus, u32 reg, uint8_t *to, u32 bytes) {
    for (u32 n; bytes; reg += n, to += n, bytes -= n) {
        n = bytes < MOST_BYTES ? bytes : MOST_BYTES;
        int failed = transfer(bus, TAG_START | bus->address << 1 | (TAG_DATA | reg) << 16, TAG_START | bus->address << 1 | 1 | (TAG_RECEIVE | n) << 16, to, n);
        if (failed) return failed;
    }
    return 0;
}
int i2c_write(struct i2c *bus, u32 reg, u32 value) {
    return transfer(bus, TAG_START | bus->address << 1 | (TAG_DATA | reg) << 16, TAG_STOP | value, 0, 0);
}

/* The bus clock, then the controller's own: 24 MHz, PLL8 / 4 * 1/4, programmed with the counter in reset (bit 7). */
void i2c_start(struct i2c *bus) {
    uintptr_t clocks = ml_io_map(CLOCKS_PA, 0x4000) + 0x29C0 + 0x20 * (bus->number - 1), gsbi = ml_io_map(bus->gsbi, 0x1000), tlmm = ml_io_map(TLMM_PA, 0x4000);
    REG(clocks) |= 1 << 4; /* before anything touches the controller */
    __asm__ volatile("dsb");
    delay_us(10);
    u32 ns = REG(clocks + 0xc) & ~(0xff0000u | 0x7f | 1 << 8 | 1 << 9 | 1 << 11);
    REG(clocks + 0xc) = ns | 1 << 7;
    REG(clocks + 8) = 1 << 16 | 0xfb;
    ns = (ns & ~(1u << 7)) | 0xfc0000 | 2 << 5 | 3 << 3 | 3;
    REG(clocks + 0xc) = ns | 1 << 7;
    REG(clocks + 0xc) = ns | 1 << 8;
    REG(clocks + 0xc) = ns | 1 << 8 | 1 << 11;
    REG(clocks + 0xc) = ns | 1 << 8 | 1 << 11 | 1 << 9;
    __asm__ volatile("dsb");
    delay_us(10);
    REG(tlmm + PIN(bus->sda)) = REG(tlmm + PIN(bus->scl)) = 1 << 2 | 3 << 6; /* function 1, 8 mA, no pull */
    REG(gsbi) = 2 << 4;                                                       /* I2C */
    __asm__ volatile("dsb");
    bus->qup = ml_io_map(bus->controller, 0x1000);
}
