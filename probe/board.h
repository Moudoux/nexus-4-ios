#pragma once
#include <stdint.h>
typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))

#define TMR 0x0200A000u
#define TMR0 0x0208A000u
#define GPT_COUNT (TMR0 + 0x08)
#define DGT_MATCH (TMR0 + 0x24)
#define DGT_COUNT (TMR0 + 0x28)
#define WDT (TMR0 + 0x38)
#define WDT_EXPIRED_ENABLE 0x00903820u
#define RESTART_REASON 0x2A03F65Cu
#define REASON_BOOTLOADER 0x77665500u
#define PS_HOLD 0x00800820u
#define GPT_HZ 32768u
#define DEFAULT_LOG 0x88700000u

#define ATAG_CORE 0x54410001u
#define ATAG_MEM 0x54410002u
#define ATAG_CMDLINE 0x54410009u
#define FOR_TAGS(t, tags) for (const u32 *t = (tags); t && t[1] && t[0] >= 2 && t[0] < 1024; t += t[0])

#define CP15(name, op) do { u32 v_; __asm__ volatile("mrc p15, " op : "=r"(v_)); say(name " %x\n", v_); } while (0)

extern struct entry_state { u32 r0, r1, r2, pc, cpsr, sctlr; } entry_state;
/* While probing is set, an undefined instruction or data abort sets faulted and is skipped. */
extern volatile u32 probing, faulted;
extern void (*irq_handler)(void); /* without one, an interrupt ends the run */
extern int sleep_ctrl, pon_ctrl;
extern volatile uint8_t *fb; /* set by screen_init if the screen is as expected */

/* start.S */
u32 raw_read(u32 address);
u32 read_scr(void);

/* board.c */
void say(const char *f, ...); /* %x (8 digits), %u, %s, %c */
void watchdog_start(u32 seconds);
void watchdog_pet(void);
void reset_not_off(void);
void __attribute__((noreturn)) reset(void);
void show(const char *name, u32 address);
const u32 *find_tags(void);
u32 log_address(const u32 *tags);
void show_tags(const u32 *tags);
void screen_init(void);
u32 count(u32 reg);
int timer_init(void);
u32 dgt_per_second(void);
