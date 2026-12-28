/* Reads the phone's storage without the kernel and compares it with the backup.
 * build.py puts the backup's checksums into regions.h. The log says only whether
 * they match: some of these partitions are private. */
#include "board.h"
#include "emmc.h"
#include "ramlog.h"

#define BUFFER ((u32 *)0xB0000000u)
#define GCC 0x00900000u
#define LAST_BLOCK 30777343u /* the partition table's copy, from the table itself */

static const struct { const char *name; u32 first, blocks, hash; } regions[] = {
#include "regions.h"
};

static u32 ms_since(u32 start) { return (count(GPT_COUNT) - start) * 1000 / GPT_HZ; }

static u32 hash(u32 h, const u32 *p, u32 words) { /* FNV-1a over words, as in build.py */
    while (words--) h = (h ^ *p++) * 0x01000193u;
    return h;
}

static int ok(const char *what, int rc) {
    say("%s: %s, result %u, status %x, card %x\n", what, rc ? "FAILED" : "OK", (u32)rc, emmc_status, emmc_response);
    return !rc;
}

static int is_table(u32 block) { /* "EFI PART", and it says where it is itself */
    return BUFFER[0] == 0x20494645 && BUFFER[1] == 0x54524150 && BUFFER[6] == block && !BUFFER[7];
}

/* The checksum of a region, read in steps of so many blocks. */
static int read_region(u32 first, u32 blocks, u32 step, u32 *h) {
    *h = 0x811c9dc5u;
    for (u32 at = 0; at < blocks; at += step) {
        u32 n = blocks - at < step ? blocks - at : step;
        int rc = emmc_read(first + at, n, BUFFER);
        if (rc) { say("  block %u: ", first + at); ok("read", rc); return rc; }
        *h = hash(*h, BUFFER, n * 128);
        if (!(at / step & 255)) watchdog_pet();
    }
    return 0;
}

static void compare(const char *name, u32 first, u32 blocks, u32 step, u32 want) {
    u32 h, start = count(GPT_COUNT);
    watchdog_pet();
    if (read_region(first, blocks, step, &h)) return;
    say("%s, %u blocks by %u: %s, %u ms\n", name, blocks, step, h == want ? "OK" : "DIFFERENT", ms_since(start));
}

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("EMMC TEST START\n");
    screen_init();
    if (!timer_init()) { say("timer: GPT does not count\n"); reset(); }

    /* As the bootloader left it. Clocks first: without them the controller may not answer. */
    show("SDC1 bus clock", GCC + 0x2820);
    show("SDC1 clock MD", GCC + 0x2828);
    show("SDC1 clock NS", GCC + 0x282c);
    show("SDC1 reset", GCC + 0x2830);
    show("halt bits", GCC + 0x2fc8);
    show("PLL8 status", GCC + 0x3158);
    static const struct { const char *name; u32 offset; } registers[] = {
        {"POWER", 0}, {"CLOCK", 4}, {"COMMAND", 0xc}, {"DATA_CTL", 0x2c}, {"STATUS", 0x34}, {"MASK0", 0x3c}, {"MASK1", 0x40},
        {"VERSION", 0x50}, {"DLL_CONFIG", 0x60}, {"DLL_STATUS", 0x68}, {"STATUS2", 0x6c}, {"DML_CONFIG", 0x800}};
    for (u32 i = 0; i < sizeof registers / sizeof *registers; i++) show(registers[i].name, SDCC1_PA + registers[i].offset);

    emmc_base = SDCC1_PA;
    for (u32 rca = 1; rca < 4; rca++) {
        int rc = emmc_card_status(rca);
        say("card address %u: result %u, status %x, card %x, state %u\n", rca, (u32)rc, emmc_status, emmc_response, emmc_response >> 9 & 15);
    }

    if (!ok("block 1", emmc_read(1, 1, BUFFER))) reset();
    say("  partition table: %s\n", is_table(1) ? "OK" : "WRONG");
    if (ok("card description", emmc_ext_csd(BUFFER))) {
        const volatile uint8_t *e = (const volatile uint8_t *)BUFFER;
        say("  revision %u, %u blocks, timing %u, width %u, types %x, partition %x\n",
            e[192], BUFFER[212 / 4], e[185], e[183], e[196], e[179]);
    }
    if (ok("last block", emmc_read(LAST_BLOCK, 1, BUFFER))) say("  copy of the table: %s\n", is_table(LAST_BLOCK) ? "OK" : "WRONG");

    /* Block by block, then many at once; and a control that has to come out different. */
    compare("control, must differ", regions[0].first, regions[0].blocks, EMMC_MAX_BLOCKS, ~regions[0].hash);
    compare("single blocks", regions[0].first, regions[0].blocks, 1, regions[0].hash);
    compare("odd steps", regions[0].first, regions[0].blocks, 7, regions[0].hash);
    for (u32 i = 0; i < sizeof regions / sizeof *regions; i++)
        compare(regions[i].name, regions[i].first, regions[i].blocks, EMMC_MAX_BLOCKS, regions[i].hash);
    emmc_card_status(2);
    say("card at the end %x\nEMMC TEST END\n", emmc_response);
    reset();
}
