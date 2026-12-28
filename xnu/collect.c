/* Runs after a kernel test: copies the log the shim left in RAM into the format the
 * rescue image can hand out, then resets. */
#include "board.h"
#include "layout.h"
#include "ramlog.h"

#define AT(offset) REG(SHIM_DATA - VIRT + PHYS + (offset))

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    u32 pos = AT(LOG_POS);
    say("KERNEL LOG magic %x (%s), stage %x, %u characters\n", AT(0), AT(0) == LOG_MAGIC ? "OK" : "WRONG", AT(LOG_STAGE), pos);
    if (AT(0) != LOG_MAGIC) reset();
    say("last interrupt: pc %x spsr %x thread %x, count %u\n", AT(LOG_IRQ), AT(LOG_IRQ + 4), AT(LOG_IRQ + 8), AT(LOG_IRQ + 12));
    static const char *const names[] = {"undefined", "prefetch abort", "data abort", "system call"};
    for (u32 kind = 0; kind < 4; kind++) {
        u32 at = LOG_EXC + kind * 0x100, n = AT(at + 4);
        say("%s: %u, and %u inside the exception code (last lr %x)\n", names[kind], n, AT(at + 8), AT(at));
        for (u32 i = n > 8 ? n - 8 : 0; i < n; i++) {
            u32 e = at + 0x40 + (i & 7) * 16;
            say(kind < 3 ? "  lr %x spsr %x address %x status %x\n" : "  pc %x number %x r0 %x thread %x\n", AT(e), AT(e + 4), AT(e + 8), AT(e + 12));
        }
    }
    say("-----\n");
    const char *text = (const char *)(SHIM_DATA - VIRT + PHYS + LOG_TEXT);
    for (u32 i = pos > LOG_TEXT_SIZE ? pos - LOG_TEXT_SIZE : 0; i < pos; i++) {
        char c = text[i % LOG_TEXT_SIZE];
        if ((c < 32 && c != '\n' && c != '\t') || c > 126) c = '?';
        ramlog_write(&c, 1);
    }
    say("\n-----\nKERNEL LOG END\n");
    reset();
}
