#pragma once
/* In place of the probe's board.h, for the GPU code inside the kernel: the same names, but addresses go through the
 * kernel's mappings, and text goes to the shim's log. */
#include <stdint.h>
typedef uint32_t u32;
uintptr_t gpu_at(u32 physical); /* gpu_client.c */
#define REG(a) (*(volatile u32 *)gpu_at(a))
uint32_t dgt(void);
#define DGT_COUNT 0
#define count(what) dgt() /* 6.75 MHz */
void say(const char *f, ...); /* %x (8 digits), %u, %s */
#define show(name, address) say("%s [%x] %x\n", name, (u32)(address), REG(address))
#define faulted 0
#define watchdog_pet() ((void)0) /* the shim's timer does it */
