/* Writes a pattern to the end of the /private/var range without the kernel and reads it
 * back. Everything it touches lies inside userdata (layout.h). */
#include "board.h"
#include "emmc.h"
#include "layout.h"
#include "ramlog.h"

#define BUFFER ((u32 *)0xB0000000u)
#define TEST_BLOCKS 8192u /* 4 MiB */
#define TEST_FIRST (VAR_FIRST + VAR_BLOCKS - 2 * TEST_BLOCKS)

static u32 ms_since(u32 start) { return (count(GPT_COUNT) - start) * 1000 / GPT_HZ; }

static int ok(const char *what, int rc) {
    if (rc) say("%s: FAILED, result %u, status %x, card %x\n", what, (u32)rc, emmc_status, emmc_response);
    return !rc;
}

static u32 word(u32 seed, u32 block, u32 i) {
    u32 x = (block * 128 + i) ^ seed;
    return (x ^ x >> 15) * 0x2c1b3c6du ^ x >> 13;
}

/* Reads 128 at a time and counts the blocks that don't hold the pattern. */
static u32 wrong(u32 seed) {
    u32 bad = 0;
    for (u32 at = 0; at < TEST_BLOCKS; at += EMMC_MAX_BLOCKS) {
        if (!ok("read", emmc_read(TEST_FIRST + at, EMMC_MAX_BLOCKS, BUFFER))) return ~0u;
        for (u32 b = 0; b < EMMC_MAX_BLOCKS; b++)
            for (u32 i = 0; i < 128; i++)
                if (BUFFER[b * 128 + i] != word(seed, at + b, i)) { bad++; break; }
    }
    watchdog_pet();
    return bad;
}

/* The blocks before and behind the test area. */
static u32 neighbours(void) {
    u32 h = 0x811c9dc5u;
    for (u32 side = 0; side < 2; side++) {
        if (!ok("read", emmc_read(side ? TEST_FIRST + TEST_BLOCKS : TEST_FIRST - EMMC_MAX_BLOCKS, EMMC_MAX_BLOCKS, BUFFER))) return 0;
        for (u32 i = 0; i < EMMC_MAX_BLOCKS * 128; i++) h = (h ^ BUFFER[i]) * 0x01000193u;
    }
    return h;
}

static void round(u32 seed, u32 step) {
    u32 time = 0, slowest = 0, before = neighbours();
    for (u32 at = 0; at < TEST_BLOCKS; at += step) {
        u32 n = TEST_BLOCKS - at < step ? TEST_BLOCKS - at : step;
        for (u32 b = 0; b < n; b++)
            for (u32 i = 0; i < 128; i++) BUFFER[b * 128 + i] = word(seed, at + b, i);
        u32 start = count(GPT_COUNT);
        if (!ok("write", emmc_write(TEST_FIRST + at, n, BUFFER))) { say("  at block %u of the area\n", at); return; }
        u32 took = count(GPT_COUNT) - start;
        time += took;
        if (took > slowest) slowest = took;
        if (!(at / step & 63)) watchdog_pet();
    }
    u32 bad = wrong(seed);
    say("by %u: %u blocks wrong, %u ms, slowest %u ms, neighbours %s\n", step, bad, time / (GPT_HZ / 1000), slowest / (GPT_HZ / 1000),
        neighbours() == before ? "OK" : "CHANGED");
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("EMMC WRITE TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }
    emmc_base = SDCC1_PA;

    /* These have to be refused. All of them would still hit userdata, should the check fail. */
    BUFFER[0] = 0;
    say("refused: before %u, behind %u, across the end %u, too many %u\n",
        emmc_write(VAR_FIRST - 1, 1, BUFFER) == EMMC_REFUSED, emmc_write(VAR_FIRST + VAR_BLOCKS, 1, BUFFER) == EMMC_REFUSED,
        emmc_write(VAR_FIRST + VAR_BLOCKS - 1, 2, BUFFER) == EMMC_REFUSED, emmc_write(VAR_FIRST, EMMC_MAX_BLOCKS + 1, BUFFER) == EMMC_REFUSED);

    u32 start = count(GPT_COUNT);
    say("control, before writing: %u of %u blocks wrong\n", wrong(0x1111), TEST_BLOCKS);
    round(0x1111, EMMC_MAX_BLOCKS);
    round(0x2222, 7);
    round(0x3333, 1);
    say("control, wrong pattern: %u of %u blocks wrong\n", wrong(0x1111), TEST_BLOCKS);
    emmc_card_status(2);
    say("card at the end %x, %u ms\nEMMC WRITE TEST END\n", emmc_response, ms_since(start));
    reset();
}
