/* Is the Adreno 320 powered, clocked and answering? Without the kernel, without the phone's storage, and without
 * changing any voltage: 27 and 128 MHz, which Linux allows from 945 mV on, and the supply is at 1050.
 * The chip has no working chip number register (kgsl, adreno.c:1099), so the proof is: scratch registers keep what is
 * written to them, and a counter inside the GPU runs at the speed we set, at two different speeds.
 * Sources in reference/mako-kernel: arch/arm/mach-msm/clock-8960.c and clock-local.c (clocks, resets), footswitch-8x60.c
 * (power switch); drivers/gpu/msm/adreno_a3xx.c and a3xx_reg.h (the GPU); include/mach/iommu_hw-8xxx.h (memory protection). */
#include "board.h"
#include "gpu.h"
#include "ramlog.h"

static void scratch(u32 seed) {
    u32 wrong = 0;
    for (u32 round = 0; round < 64; round++) {
        for (u32 i = 0; i < 8; i++) REG(GPU(SCRATCH + i)) = (seed + round * 8 + i) * 0x9e3779b1u;
        __asm__ volatile("dsb");
        for (u32 i = 0; i < 8; i++) wrong += REG(GPU(SCRATCH + i)) != (seed + round * 8 + i) * 0x9e3779b1u;
    }
    say("scratch registers, 512 values, %u wrong\n", wrong);
    check("scratch registers", !wrong);
}

static u32 khz(u32 counter) {
    u32 t0 = count(DGT_COUNT), a = REG(GPU(counter));
    wait_us(20000);
    u32 t1 = count(DGT_COUNT), b = REG(GPU(counter));
    return (u32)((uint64_t)(b - a) * 6750 / (t1 - t0));
}

static void speed(const struct speed *s) {
    REG(GPU(CP_COUNTER_CHOICE)) = 0;
    REG(GPU(COUNTERS_ON)) = 1;
    REG(GPU(POWER_COUNTERS_ON)) = 0x00030000;
    __asm__ volatile("dsb");
    u32 k = khz(CP_COUNTER);
    say("power counter %u kHz, for information\n", khz(POWER_COUNTER));
    say("GPU counts %u kHz, set to %u\n", k, s->khz);
    check("speed", k > s->khz / 100 * 98 && k < s->khz / 100 * 102);
}

static void protection(const char *name, u32 base) { /* only reads */
    say("%s\n", name);
    show("  REV", base + 0xFFFF4);
    show("  IDR", base + 0xFFFF8);
    show("  CR", base + 0xFFF80);
    for (u32 context = 0; context < 3; context++) {
        show("  SCTLR", base + (context << 12));
        show("  TTBR0", base + (context << 12) + 0x10);
    }
    show("  M2VCBR 0", base + 0xFF000);
    show("  M2VCBR 16", base + 0xFF040);
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }

    /* As the bootloader left it. The display runs from the same clock controller, so these answer. */
    static const struct { const char *name; u32 address; } before[] = {
        {"power switch", POWER_SWITCH}, {"core CC", CORE_CC}, {"core MD0", CORE_MD0}, {"core MD1", CORE_MD1}, {"core NS", CORE_NS},
        {"AHB_EN", AHB_EN}, {"AHB_EN2", MM + 0x038}, {"MAXI_EN", MAXI_EN}, {"MAXI_EN2", MM + 0x020}, {"MAXI_EN5", MAXI_EN5},
        {"reset AXI", RESET_AXI}, {"reset AHB", RESET_AHB}, {"reset core", RESET_CORE}, {"halt A", HALT_A}, {"halt E", HALT_E},
        {"halt F", HALT_F}, {"halt J", HALT_J}, {"PLL2 mode", MM + 0x31C}, {"PLL8 status", PLL8_STATUS}};
    for (u32 i = 0; i < sizeof before / sizeof *before; i++) show(before[i].name, before[i].address);

    gpu_on();

    show("GPU HW_VERSION before the reset", GPU(HW_VERSION));
    if (faulted) stop("the GPU doesn't answer");
    soft_reset();
    show("GPU HW_VERSION", GPU(HW_VERSION));
    show("GPU HW_RELEASE", GPU(HW_VERSION + 1));
    show("GPU HW_CONFIGURATION", GPU(HW_VERSION + 2));
    show("GPU STATUS", GPU(STATUS));
    scratch(1);
    speed(&slow);
    watchdog_pet();

    say("core clock to 128 MHz\n");
    core_clock(&fast);
    if (failures) stop("something above failed, so nothing more is tried");
    scratch(1000);
    speed(&fast);
    show("GPU STATUS", GPU(STATUS));
    say("GPU TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    watchdog_pet();

    /* Last, because it isn't known whether we may read these: a hang here doesn't cost the result above. */
    set(AHB_EN, 1u << 15);
    clear(RESET_AHB, 1u << 31);
    wait_us(10);
    protection("memory protection 0", 0x07C00000);
    protection("memory protection 1", 0x07D00000);
    say("GPU TEST END\n");
    reset();
}
