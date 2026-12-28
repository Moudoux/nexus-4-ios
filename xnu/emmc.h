#pragma once
/* The phone's eMMC. Writes only to VAR_FIRST and on (layout.h). Used by the loader's test (MMU off) and by the shim
 * inside the kernel. */
#include <stdint.h>

#define SDCC1_PA 0x12400000u
#define EMMC_MAX_BLOCKS 128u /* per call to emmc_read or emmc_write */

/* 0, or what went wrong: the step in the low byte, then the controller's status
 * register is in emmc_status. */
enum { EMMC_OK, EMMC_REFUSED, EMMC_BUSY, EMMC_CMD_TIMEOUT, EMMC_CMD_CRC, EMMC_CMD_HANG, EMMC_CARD_ERROR,
       EMMC_DATA_CRC, EMMC_DATA_TIMEOUT, EMMC_OVERRUN, EMMC_DATA_HANG, EMMC_STUCK,
       EMMC_UNDERRUN, EMMC_NOT_READY };

extern uintptr_t emmc_base; /* where the controller's registers are mapped */
extern uint32_t emmc_status, emmc_response;

int emmc_card_status(uint32_t rca);           /* the answer is in emmc_response */
int emmc_read(uint32_t lba, uint32_t blocks, uint32_t *to);
int emmc_write(uint32_t lba, uint32_t blocks, const uint32_t *from);
int emmc_ext_csd(uint32_t *to);               /* 512 bytes: the card's description of itself */
