#pragma once
#ifdef GPU_IN_KERNEL
#include "gpu_in_kernel.h"
#else
#include "board.h"
#endif
/* The Adreno 320, also without the kernel: clocks, resets and register numbers. Sources: see gpu.c. */

/* ---- clock controller ---- */
#define MM 0x04000000u
#define AHB_EN (MM + 0x008)
#define MAXI_EN (MM + 0x018)
#define MAXI_EN5 (MM + 0x244)
#define CORE_CC (MM + 0x080)
#define CORE_MD0 (MM + 0x084)
#define CORE_MD1 (MM + 0x088)
#define CORE_NS (MM + 0x08C)
#define POWER_SWITCH (MM + 0x188)
#define RESET_AXI (MM + 0x208)
#define RESET_AHB (MM + 0x20C)
#define RESET_CORE (MM + 0x210)
#define HALT_A (MM + 0x1C8)
#define HALT_E (MM + 0x1D8)
#define HALT_F (MM + 0x1DC)
#define HALT_J (MM + 0x240)
#define PLL8_STATUS 0x00903158u

/* ---- the GPU: register numbers count words ---- */
#define GPU(n) (0x04300000u + (n) * 4)
#define HW_VERSION 0x000
#define SW_RESET 0x018
#define STATUS 0x030
#define COUNTERS_ON 0x080
#define CP_COUNTER 0x090
#define POWER_COUNTER 0x0EA
#define POWER_COUNTERS_ON 0x100
#define CP_COUNTER_CHOICE 0x445 /* 0: always counts */
#define SCRATCH 0x578           /* eight of them */

struct speed { u32 md, ns, cc, khz; };
extern const struct speed slow, fast; /* 27 and 128 MHz */
extern u32 failures;

void wait_us(u32 us);
void set(u32 address, u32 bits);
void clear(u32 address, u32 bits);
void __attribute__((noreturn)) stop(const char *why); /* ends the run; in gpu_client.c only what it was doing */
u32 supply_read(void);
u32 gpu_supply(void); /* what gpu_on goes by: supply_read, but the kernel part has asked earlier */
void check(const char *what, int good);
void core_clock(const struct speed *s);
void soft_reset(void);
void gpu_on(void); /* power checks, bus clocks, core at 27 MHz, core reset; stops if something is off */
