#pragma once
#include "gpu_run.h"
#include "layout.h"
/* What the kernel part needs on top of gpu_run.c: a page table per program, the interrupts, and a way out when the GPU is
 * stuck. Written so that it works without the kernel too (gpu_queue_test.c). */

/* Interrupt numbers: GFX3D_IRQ in irqs-8064.h, nonsecure_irq in devices-iommu.c. All of them stay on until cleared at the source. */
#define GPU_LINE 112u
#define FAULT_LINE(unit) ((unit) ? 243u : 102u)

/* A program's page table covers the ring's megabyte (the same for all), its own piece of memory, and the window. */
void table_clear(u32 client);
#define READ_ONLY 0x200u /* with the page: the GPU can't write there. SL_AP2, as msm_iommu.c:550 */
int table_set(u32 client, u32 address, u32 page); /* page 0: none; 0 if the table has no place for the address */
u32 table_page(u32 client, u32 address); /* the page there, or 0 */
u32 table_of(u32 client);
void table_use(u32 client); /* only while the GPU is idle; also needed after table_set */

struct fault { u32 count, context, fsr, far, fsynr0, fsynr1; }; /* the last one of a unit */
u32 gpu_interrupt(void); /* what the GPU reported, cleared */
u32 protection_interrupt(u32 unit, struct fault *fault); /* contexts with a fault, cleared; the GPU goes on */
void gpu_halt(void); /* before gpu_start, when the GPU is stuck */
