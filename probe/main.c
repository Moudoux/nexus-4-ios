/* First program of our own on the Nexus 4: report what the bootloader left
 * behind, on the screen and in the RAM log, then reset to the bootloader. */
#include "board.h"
#include "ramlog.h"

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER; /* any reset from here on */
    watchdog_start(20);
    reset_not_off();
    const u32 *tags = find_tags();
    u32 log = log_address(tags);
    ramlog_init((void *)log);
    say("PROBE START, log at %x\n", log);
    say("entry r0 %x r1 %x r2 %x\n", entry_state.r0, entry_state.r1, entry_state.r2);
    say("loaded at %x cpsr %x sctlr %x\n", entry_state.pc, entry_state.cpsr, entry_state.sctlr);
    say("power chip was: sleep control %x, power-on control %x (ffffffff: no answer)\n", (u32)sleep_ctrl, (u32)pon_ctrl);
    screen_init();

    show_tags(tags);
    CP15("MIDR", "0, %0, c0, c0, 0");
    CP15("MPIDR", "0, %0, c0, c0, 5");
    CP15("CTR", "0, %0, c0, c0, 1");
    CP15("CLIDR", "1, %0, c0, c0, 1");
    CP15("ID_PFR1", "0, %0, c0, c1, 1");
    CP15("ID_MMFR0", "0, %0, c0, c1, 4");
    CP15("ACTLR", "0, %0, c1, c0, 1");
    CP15("NSACR", "0, %0, c1, c1, 2");
    faulted = 0; probing = 1;
    u32 scr = read_scr();
    probing = 0;
    if (faulted) say("state: NON-SECURE (reading SCR faults)\n");
    else say("state: SECURE, SCR %x\n", scr);

    show("GICD_CTLR", 0x02000000);
    show("GICD_TYPER", 0x02000004);
    show("GICD_IGROUPR0", 0x02000080);
    show("GICC_CTLR", 0x02002000);
    show("GICC_PMR", 0x02002004);
    show("GICC_HPPIR", 0x02002018);

    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
    watchdog_pet();
    say("timer: DGT counts %u per second (6750000 expected)\n", dgt_per_second());

#ifdef TEST_HANG
    say("hanging on purpose: the watchdog should reset in about 23 s\n");
    watchdog_pet();
    for (;;) {}
#endif
    for (u32 s = 10; s; s--) {
        watchdog_pet();
        say("reset in %u s\n", s);
        u32 t = count(GPT_COUNT);
        while (count(GPT_COUNT) - t < GPT_HZ) {}
    }
    say("PROBE END\n");
    reset();
}
