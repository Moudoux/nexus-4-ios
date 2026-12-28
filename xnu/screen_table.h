#pragma once
#include <stdint.h>
/* A page table for the display unit (MDP), so that the screen can show pictures from scattered pages. MDP reads memory through two
 * protection units of the same kind as the GPU's. Used by display.c and, without the kernel, by mdp_table_test.c. */
#define SCREEN_UNITS 2u
#define SCREEN_CONTEXTS 2u
#define SCREEN_UNIT_PA(unit) (0x07500000u + (unit) * 0x100000u) /* mako-kernel's devices-iommu.c:63 and :330 */
#define SCREEN_UNIT_BYTES 0x100000u
#define SCREEN_CLOCKS_PA 0x04000000u
#define SCREEN_PAGE 0xC36u /* as SMALL_PAGE in gpu_run.h */

/* Where they are for the processor: to be set before anything here is called. */
extern uintptr_t screen_unit[SCREEN_UNITS], screen_clocks, screen_table; /* the last: SCREEN_TABLE in layout.h */

void screen_wait(uint32_t us); /* from whoever uses this file */

void screen_table_clear(void);
/* The entries for some megabytes, one after the other for the pages. The same address may be asked for once only. 0: no room. */
volatile uint32_t *screen_entries(uint32_t address, uint32_t megabytes);
const char *screen_clocks_on(void); /* 0, or what is wrong. Changes registers that the GPU's code changes too, so not at the same time */
/* While the screen runs. What it shows has to be in the table at its own address already. 0, or why nothing was changed. */
const char *screen_units_on(void);
void screen_units_off(void);
void screen_forget(void); /* what the units remember of the table */
uint32_t screen_where(uint32_t unit, uint32_t context, uint32_t address); /* the page; bit 0: none */
struct screen_fault { uint32_t unit, context, status, address, syndrome; };
int screen_faulted(struct screen_fault *f); /* the first context that reports one */
void screen_resume(const struct screen_fault *f); /* ends the access that failed */
