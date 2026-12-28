/* Reads and writes the eMMC through Qualcomm's SDCC1 controller, by polling, without DMA.
 * The bootloader leaves the card selected and clocked; nothing is set up here.
 *
 * It writes nothing outside /private/var (VAR_FIRST, VAR_BLOCKS in layout.h): emmc_command
 * refuses everything but the commands in ALLOWED and the two write commands, and those
 * only with a first block in that range; emmc_write checks the length too.
 *
 * Follows the Nexus 4 kernel's drivers/mmc/host/msm_sdcc.c (register order, waits,
 * RX_DATA_PEND, MCIABORT on the stop command; for writes the data path starts after the
 * command's answer). */
#include "emmc.h"
#include "layout.h"

typedef uint32_t u32;
#define R(offset) (*(volatile u32 *)(emmc_base + (offset)))
#define ARGUMENT R(0x008)
#define COMMAND R(0x00c)
#define RESPONSE0 R(0x014)
#define DATA_TIMER R(0x024)
#define DATA_LENGTH R(0x028)
#define DATA_CTL R(0x02c)
#define STATUS R(0x034)
#define CLEAR R(0x038)
#define STATUS2 R(0x06c)
#define FIFO(offset) R(0x080 + (offset))

#define CMD_CRC 0x1u
#define DATA_CRC 0x2u
#define CMD_TIMEOUT 0x4u
#define DATA_TIMEOUT 0x8u
#define TX_UNDERRUN 0x10u
#define RX_OVERRUN 0x20u
#define CMD_ANSWERED 0x40u
#define DATA_END 0x100u
#define CMD_ACTIVE 0x800u
#define TX_ACTIVE 0x1000u
#define RX_ACTIVE 0x2000u
#define TX_HALF_EMPTY 0x4000u
#define RX_HALF_FULL 0x8000u
#define RX_AVAILABLE 0x200000u
#define CLEAR_ALL 0x07c007ffu

#define CMD_RESPONSE (1u << 6)
#define CMD_ENABLE (1u << 10)
#define CMD_DATA (1u << 12)
#define CMD_ABORT (1u << 13)

#define SEND_EXT_CSD 8u
#define STOP 12u
#define SEND_STATUS 13u
#define READ_ONE 17u
#define READ_MANY 18u
#define WRITE_ONE 24u
#define WRITE_MANY 25u
#define ALLOWED (1u << SEND_EXT_CSD | 1u << STOP | 1u << SEND_STATUS | 1u << READ_ONE | 1u << READ_MANY)

/* Card status: the error bits, without bit 25 (card is locked), which isn't one. */
#define CARD_ERRORS 0xfdff0000u
#define CARD_ADDRESS 2u /* measured: what the bootloader gave it */
#define CARD_READY(status) (((status) >> 8 & 31) == (4 << 1 | 1)) /* "transfer" state, ready for data */
#define PATIENCE 10000000u /* status reads; the controller's own timeouts come first */
#define TIMEOUT 0x04000000u /* bus clocks: 0.7 s at 96 MHz */

uintptr_t emmc_base;
u32 emmc_status, emmc_response;

static void barrier(void) { __asm__ volatile("dsb" : : : "memory"); }

/* A write to a register in the bus clock's domain takes a few of its cycles. */
static void settle(void) {
    barrier();
    for (u32 i = 0; i < 100000 && STATUS2 & 1; i++) {}
}

static int writable(u32 first, u32 blocks) {
    return first >= VAR_FIRST && blocks <= VAR_BLOCKS && first - VAR_FIRST <= VAR_BLOCKS - blocks;
}

static int emmc_command(u32 index, u32 argument, u32 flags) {
    if (index == WRITE_ONE || index == WRITE_MANY) {
        if (!writable(argument, 1)) return EMMC_REFUSED;
    } else if (index > 31 || !(ALLOWED >> index & 1)) return EMMC_REFUSED;
    u32 s = 0;
    if (STATUS & CMD_ACTIVE) return EMMC_BUSY;
    CLEAR = CLEAR_ALL;
    settle();
    ARGUMENT = argument;
    COMMAND = index | CMD_ENABLE | CMD_RESPONSE | flags;
    settle();
    int rc = EMMC_CMD_HANG;
    for (u32 i = 0; i < PATIENCE; i++) {
        s = STATUS;
        if (s & CMD_TIMEOUT) { rc = EMMC_CMD_TIMEOUT; break; }
        if (s & CMD_CRC) { rc = EMMC_CMD_CRC; break; }
        if (s & CMD_ANSWERED) { rc = EMMC_OK; break; }
    }
    emmc_status = s;
    emmc_response = RESPONSE0;
    COMMAND = 0;
    settle();
    if (!rc && emmc_response & CARD_ERRORS) rc = EMMC_CARD_ERROR;
    return rc;
}

static int receive(u32 *to, u32 words) {
    u32 got = 0, idle = 0;
    while (got < words) {
        u32 s = STATUS;
        if (s & (DATA_CRC | DATA_TIMEOUT | RX_OVERRUN)) {
            emmc_status = s;
            return s & DATA_CRC ? EMMC_DATA_CRC : s & DATA_TIMEOUT ? EMMC_DATA_TIMEOUT : EMMC_OVERRUN;
        }
        u32 n = s & RX_HALF_FULL ? 8 : s & RX_AVAILABLE ? 1 : 0;
        if (!n && ++idle > PATIENCE) { emmc_status = s; return EMMC_DATA_HANG; }
        if (n) idle = 0;
        for (; n && got < words; n--, got++) to[got] = FIFO(got * 4 % 64);
    }
    /* The last block's checksum is only known at the end. */
    for (u32 i = 0; i < PATIENCE; i++) {
        u32 s = emmc_status = STATUS;
        if (s & DATA_CRC) return EMMC_DATA_CRC;
        if (s & DATA_TIMEOUT) return EMMC_DATA_TIMEOUT;
        if (s & DATA_END) return EMMC_OK;
    }
    return EMMC_DATA_HANG;
}

static int transfer(u32 index, u32 argument, u32 blocks, u32 *to) {
    DATA_TIMER = TIMEOUT;
    DATA_LENGTH = blocks * 512;
    DATA_CTL = 1 | 2 | 512u << 4 | 1u << 20; /* on, card to controller, block size, RX_DATA_PEND */
    settle();
    int rc = emmc_command(index, argument, CMD_DATA);
    if (!rc) rc = receive(to, blocks * 128);
    u32 i = 0;
    while (STATUS & RX_ACTIVE && i < 100000) i++;
    DATA_CTL = 0;
    settle();
    if (index == READ_MANY) {
        u32 failed_at = emmc_status;
        int stop = emmc_command(STOP, 0, CMD_ABORT);
        if (rc) emmc_status = failed_at; else rc = stop;
    }
    if (!rc && i == 100000) rc = EMMC_STUCK;
    CLEAR = CLEAR_ALL;
    settle();
    return rc;
}

int emmc_card_status(u32 rca) { return emmc_command(SEND_STATUS, rca << 16, 0); }

int emmc_ext_csd(u32 *to) { return transfer(SEND_EXT_CSD, 0, 1, to); }

int emmc_read(u32 lba, u32 blocks, u32 *to) {
    if (!blocks || blocks > EMMC_MAX_BLOCKS) return EMMC_REFUSED;
    return transfer(blocks > 1 ? READ_MANY : READ_ONE, lba, blocks, to);
}

static int send(const u32 *from, u32 words) {
    u32 sent = 0, idle = 0;
    for (;;) {
        u32 s = emmc_status = STATUS;
        if (s & DATA_CRC) return EMMC_DATA_CRC;
        if (s & DATA_TIMEOUT) return EMMC_DATA_TIMEOUT;
        if (s & TX_UNDERRUN) return EMMC_UNDERRUN;
        if (sent < words && s & TX_HALF_EMPTY) {
            for (u32 n = 0; n < 8; n++) FIFO(0) = from[sent++]; /* always whole blocks */
            idle = 0;
        } else if (sent == words && s & DATA_END) return EMMC_OK;
        else if (++idle > PATIENCE) return EMMC_DATA_HANG;
    }
}

/* Until the card has stored everything. Its answers also carry the errors of the write. */
static int finished(void) {
    int rc = EMMC_OK;
    for (u32 i = 0; i < 200000; i++) { /* one takes about 10 us */
        int asked = emmc_command(SEND_STATUS, CARD_ADDRESS << 16, 0);
        if (asked && !rc) rc = asked; /* the error bits clear when read: keep the first */
        if (asked && asked != EMMC_CARD_ERROR) return rc;
        if (CARD_READY(emmc_response)) return rc;
    }
    return rc ? rc : EMMC_NOT_READY;
}

int emmc_write(u32 lba, u32 blocks, const u32 *from) {
    if (!blocks || blocks > EMMC_MAX_BLOCKS || !writable(lba, blocks)) return EMMC_REFUSED;
    int rc = emmc_command(blocks > 1 ? WRITE_MANY : WRITE_ONE, lba, CMD_DATA);
    if (rc) return rc;
    DATA_TIMER = TIMEOUT;
    DATA_LENGTH = blocks * 512;
    DATA_CTL = 1 | 512u << 4; /* on, controller to card, block size */
    settle();
    rc = send(from, blocks * 128);
    u32 failed_at = emmc_status, i = 0;
    while (STATUS & TX_ACTIVE && i < PATIENCE) i++; /* the card holds this while it is busy */
    DATA_CTL = 0;
    settle();
    if (blocks > 1) {
        int stop = emmc_command(STOP, 0, CMD_ABORT);
        if (!rc) rc = stop;
    }
    int end = finished();
    if (rc) emmc_status = failed_at; else rc = end;
    if (!rc && i == PATIENCE) rc = EMMC_STUCK;
    CLEAR = CLEAR_ALL;
    settle();
    return rc;
}
