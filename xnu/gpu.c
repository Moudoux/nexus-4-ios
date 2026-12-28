/* Switches the Adreno 320 on, as far as the bootloader hasn't: clocks and resets, no voltage and no power switch.
 * Worked on the phone in run m6-a-1. Sources in reference/mako-kernel: arch/arm/mach-msm/clock-8960.c and clock-local.c
 * (clocks, resets), footswitch-8x60.c (power switch); drivers/gpu/msm/adreno_a3xx.c and a3xx_reg.h (the GPU). */
#include "gpu.h"

u32 failures;

void wait_us(u32 us) { for (u32 start = count(DGT_COUNT); count(DGT_COUNT) - start < us * 27 / 4 + 1;) {} }
void set(u32 address, u32 bits) { REG(address) |= bits; __asm__ volatile("dsb"); }
void clear(u32 address, u32 bits) { REG(address) &= ~bits; __asm__ volatile("dsb"); }

#ifndef GPU_CLIENT /* gpu_client.c has its own */
void __attribute__((noreturn)) stop(const char *why) {
    say("GPU TEST STOPPED: %s\n", why);
    reset();
}
u32 gpu_supply(void) { return supply_read(); }
#endif

void check(const char *what, int good) {
    say("%s: %s\n", what, good ? "OK" : "FAILED");
    failures += !good;
}

/* S3, "dig": 0x98 is the 1050 mV measured in run m7-a-1 (xnu/speed.c). */
u32 supply_read(void) {
    REG(0x00500000) = 1u << 24 | 0x1e0 << 8;
    for (u32 i = 0; i < 100000; i++) {
        u32 status = REG(0x00500004);
        if (status >> 27 & 1) return status & 0xff;
    }
    return 0xbad;
}

static void running(const char *name, u32 halt_register, u32 bit) { /* a set bit means halted */
    u32 i = 0;
    while (REG(halt_register) >> bit & 1 && ++i < 500) wait_us(1);
    say("%s clock ", name);
    check("runs", i < 500);
}

/* The core clock has two banks of settings; bit 11 says which one is used. As Linux does it with the clock off:
 * set up the bank in use, then switch the clock on (set_rate_mnd_banked, __rcg_clk_enable_reg). */
const struct speed slow = {0, 0, 0, 27000};                                              /* the 27 MHz crystal */
const struct speed fast = {0x1c, 0xd << 18 | 0xd << 14 | 2 << 3 | 2, 2 << 9 | 2 << 6, 128000}; /* PLL8, 384 / 3 */

void core_clock(const struct speed *s) {
    u32 second = REG(CORE_CC) >> 11 & 1;
    u32 counter_on = second ? 1u << 5 : 1u << 8, counter_reset = second ? 1u << 22 : 1u << 23, mode = second ? 3u << 6 : 3u << 9;
    u32 source = second ? 0xfu << 14 | 7 : 0xfu << 18 | 7 << 3;
    clear(CORE_CC, 1);
    for (u32 i = 0; !(REG(HALT_A) >> 4 & 1) && i < 500; i++) wait_us(1);
    clear(CORE_CC, 1u << 2);
    clear(CORE_CC, counter_on);
    clear(CORE_NS, source);

    set(CORE_NS, counter_reset);
    REG(second ? CORE_MD1 : CORE_MD0) = s->md;
    REG(CORE_CC) = (REG(CORE_CC) & ~mode) | (s->cc & mode);
    clear(CORE_NS, counter_reset);

    set(CORE_NS, s->ns & source);
    if (s->md) set(CORE_CC, counter_on);
    set(CORE_CC, 1u << 2);
    set(CORE_CC, 1);
    running("core", HALT_A, 4);
}

void soft_reset(void) { /* a3xx_soft_reset */
    REG(GPU(SW_RESET)) = 1;
    (void)REG(GPU(SW_RESET));
    REG(GPU(SW_RESET)) = 0;
    __asm__ volatile("dsb");
    wait_us(100);
}

void gpu_on(void) {
    u32 dig = gpu_supply();
    say("supply S3 %x\n", dig);
    if (dig != 0x98) stop("S3 isn't at the 1050 mV measured before");
    if (!(REG(PLL8_STATUS) >> 16 & 1)) stop("PLL8 is off");
    /* Linux asks the power processor to hold the bus clocks up while it uses this switch. This program can't yet. */
    if ((REG(POWER_SWITCH) & (1u << 8 | 1u << 5)) != 1u << 8) stop("the power switch is off or clamped");

    say("bus clocks on\n");
    set(AHB_EN, 1u << 3);
    set(MAXI_EN5, 1u << 25);
    set(MAXI_EN, 1u << 24);
    clear(RESET_AXI, 1u << 17);
    clear(RESET_AHB, 1u << 10);
    if (!(REG(MM + 0x038) >> 27 & 1)) running("AHB", HALT_F, 4); /* with the hardware's own gating the halt bit says nothing */
    if (!(REG(MAXI_EN5) >> 24 & 1)) running("AXI", HALT_J, 30);
    running("GMEM AXI", HALT_E, 6);

    say("core clock on, 27 MHz\n");
    REG(CORE_CC) = (REG(CORE_CC) & ~0xE0FF0010u) | 0xC0FF0000u; /* keeps its memories, safe delays (reg_init) */
    core_clock(&slow);
    set(RESET_CORE, 1u << 12); /* reset while clocked (msm8960_clock_post_init) */
    wait_us(10);
    clear(RESET_CORE, 1u << 12);
    wait_us(10);
    if (failures) stop("a clock doesn't run");
}
