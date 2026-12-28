/* Can the Adreno 320 read and write memory, and run its microcode? Without the kernel, without the phone's storage and
 * without changing a voltage. Before the GPU touches memory, the two memory protection units have to answer, and Linux's
 * reset has to leave them off: then the GPU's addresses are physical ones. If they don't answer, the test stops there.
 * The GPU's part is in gpu_run.c, with its sources. */
#include "board.h"
#include "gpu.h"
#include "gpu_run.h"
#include "ramlog.h"

void flush_all(void);

/* ---- memory the GPU uses, free without the kernel ---- */
#define RING 0xB0000000u
#define AREA 0xB0100000u /* 16384 words; the GPU may write TARGET_WORDS from TARGET on, and the FENCE */
#define AREA_WORDS 16384u
#define TARGET 4096u
#define TARGET_WORDS 4096u
#define FENCE 12288u
#define EMPTY(i) (0xDEAD0000u ^ (i))
#define VALUE(i) (((i) + 1) * 0x9e3779b1u)
#define WORD(i) REG(AREA + (i) * 4)

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU MEMORY TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
    flush_all(); /* nothing the bootloader left in a cache may land on the ring */

    /* The power processor's status page, only read (rpm-8064.h). The bus speed and whether a bus port is closed. */
    static const struct { const char *name; u32 id; } status[] = {
        {"RPM version", 0}, {"RPM graphics bus clock", 13}, {"RPM memory clock", 18}, {"RPM graphics bus halt", 27}, {"RPM graphics bus share", 30}};
    for (u32 i = 0; i < sizeof status / sizeof *status; i++) show(status[i].name, 0x00108000 + status[i].id * 4);

    show("power switch", POWER_SWITCH);
    gpu_on();
    set(AHB_EN, 1u << 6); /* imem_p, which Linux calls mem_iface_clk */
    clear(RESET_AHB, 1u << 8);
    core_clock(&fast);
    if (failures) stop("a clock doesn't run");

    protection_clock();
    for (u32 unit = 0; unit < UNITS; unit++) protection_check(unit);
    if (failures) stop("the memory protection doesn't answer as Linux wants, so the GPU gets no memory");
    watchdog_pet();

    for (u32 i = 0; i < AREA_WORDS; i++) WORD(i) = EMPTY(i);
    for (u32 i = 0; i < 8; i++) ring_pages[i] = RING + i * 4096;
    fence_cpu = fence_gpu = AREA + FENCE * 4;
    gpu_start(RING);

    /* Reading memory: the command, and so the value, can only come from the ring. */
    REG(GPU(SCRATCH + 2)) = 0;
    put_word(PKT0(SCRATCH + 2, 1)); put_word(0x600DCAFE);
    run("register write");
    u32 got = 0;
    for (u32 i = 0; i < 1000 && (got = REG(GPU(SCRATCH + 2))) != 0x600DCAFE; i++) wait_us(10);
    say("scratch register %x\n", got);
    check("the GPU reads memory", got == 0x600DCAFE);
    if (failures) { show_state(); stop("the command didn't write the register"); }

    /* Writing one number. */
    put_write(AREA + TARGET * 4, VALUE(0));
    run("memory write");
    for (u32 i = 0; i < 1000 && (got = WORD(TARGET)) != VALUE(0); i++) wait_us(10);
    say("memory %x, wanted %x\n", got, VALUE(0));
    check("the GPU writes memory", got == VALUE(0));
    if (failures) { show_state(); stop("the number didn't arrive"); }
    flush_and_wait();
    check("flush, number and interrupt", REG(GPU(INT_STATUS)) >> 20 & 1);
    watchdog_pet();

    /* 4096 numbers, one command each: more than the ring holds, so it wraps. Everything around them must stay. */
    u32 start = count(DGT_COUNT);
    for (u32 i = 0; i < TARGET_WORDS; i++) {
        put_write(AREA + (TARGET + i) * 4, ~VALUE(i));
        if (i % 512 == 511) flush_and_wait();
    }
    u32 us = (count(DGT_COUNT) - start) / 27 * 4, wrong = 0, stray = 0;
    for (u32 i = 0; i < AREA_WORDS; i++) {
        if (i - TARGET < TARGET_WORDS) wrong += WORD(i) != ~VALUE(i - TARGET);
        else if (i != FENCE) stray += WORD(i) != EMPTY(i);
    }
    say("%u numbers in %u us, %u wrong, %u changed around them\n", TARGET_WORDS, us, wrong, stray);
    check("many numbers", !wrong && !stray);

    show_state();
    REG(GPU(ME_CNTL)) = 1u << 28; /* stop */
    say("GPU MEMORY TEST RESULT: %s\n", failures ? "FAILED" : "PASSED");
    reset();
}
