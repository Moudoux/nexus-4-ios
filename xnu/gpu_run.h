#pragma once
#include "gpu.h"
/* The Adreno 320's microcode, command ring and memory protection, without the kernel. Sources: see gpu_run.c. */

/* ---- memory protection ---- */
#define UNITS 2
extern const u32 units[UNITS];
#define CONTEXTS 3
#define CTX(unit, context, reg) (units[unit] + ((context) << 12) + (reg))
#define SCTLR 0x000
#define ACTLR 0x004
#define TTBR0 0x010
#define PAR 0x01C
#define FSR 0x020
#define TTBCR 0x018
#define FSRRESTORE 0x024
#define FAR 0x028
#define FSYNR0 0x02C
#define PRRR 0x034
#define NMRR 0x038
#define BFBCR 0x04C
#define CTX_TLBIALL 0x800
#define V2PPR 0x810
#define RESUME 0x820
#define M2VCBR 0xFF000
#define CBACR 0xFF800
#define CR 0xFFF80

/* ---- the GPU ---- */
#define INT_CLEAR 0x061
#define INT_MASK 0x063
#define INT_STATUS 0x064
#define RB_BASE 0x1C0
#define RB_CNTL 0x1C1
#define RB_RPTR 0x1C4
#define RB_WPTR 0x1C5
#define PFP_ADDR 0x1C9
#define PFP_DATA 0x1CA
#define QUEUE_THRESHOLDS 0x1D5
#define ME_CNTL 0x1F6
#define ME_RAM_WADDR 0x1F8
#define ME_RAM_RADDR 0x1F9
#define ME_RAM_DATA 0x1FA
#define CP_DEBUG 0x1FC
#define PROTECT_CTRL 0x45E
#define UCHE_INVALIDATE 0xEA0 /* two registers: address, and what to do */
#define PROTECT 0x460
#define INT_FLUSHED (1u << 20)
#define INT_ERRORS (1u << 1 | 1u << 5 | 0xFu << 8 | 1u << 16 | 1u << 21 | 1u << 24 | 1u << 25)

#define PKT0(reg, n) (((n) - 1) << 16 | (reg))
#define PKT3(op, n) (3u << 30 | ((n) - 1) << 16 | (op) << 8)
#define CP_ME_INIT 0x48
#define CP_WAIT_FOR_IDLE 0x26
#define CP_MEM_WRITE 0x3D
#define CP_INDIRECT_BUFFER 0x37 /* PFD, as Android's driver uses for programs' commands */
#define CP_WAIT_REG_MEM 0x3C
#define CP_EVENT_WRITE 0x46
#define CACHE_FLUSH_TS 0x04
#define HLSQ_FLUSH 0x07

/* ---- the command ring: 32 KB in 8 pages, which needn't follow each other when a page table joins them ---- */
#define RING_WORDS 8192u
extern u32 ring_pages[8]; /* where the processor finds them */
extern u32 fence_cpu, fence_gpu; /* the word that flush_and_wait has written */

void protection_check(u32 unit); /* resets it, tests it, leaves it off */
void protection_clock(void);
void gpu_start(u32 ring_gpu); /* reset, registers, microcode, ME_INIT; stops if something is off */
void put_word(u32 word);
void put_write(u32 address, u32 value);
void go(void);
int finished(void); /* 1: done; 0: not within 100 ms */
void run(const char *what); /* go, and stop the test if the GPU doesn't finish or reports an error */
void flush_and_wait(void);
void show_state(void);
void put_invalidate(void); /* before a job: the GPU forgets the vertices, shaders and textures in its cache */
void put_flush(u32 number); /* the end of a job: flush, write the number to fence_gpu, raise the interrupt */
void protection_on(u32 first_level); /* both units, contexts 0 and 1, the same table */
void forget(void); /* what the units remember of the tables; only while the GPU is idle */
u32 where(u32 unit, u32 context, u32 address); /* PAR: the page, or bit 0 for none */
#define SMALL_PAGE 0xC36u /* in a table: not global, shared, read and write, type 1 (normal, not cached), 4 KB */
