/* Page tables, interrupts and recovery for the Adreno 320. Sources: drivers/iommu/msm_iommu.c (table, fault handler) and
 * drivers/gpu/msm in reference/mako-kernel: kgsl_iommu_default_setstate (changing the table: GPU idle, TTBR0, read it back,
 * flush), a3xx_irq_handler, dispatcher_do_fault (halting a stuck GPU). */
#include "gpu_queue.h"

#define MB 0x100000u
#define SLICE_MBS (GPU_SLICE_BYTES / MB)
#define SECOND_LEVELS (1 + SLICE_MBS + GPU_WINDOW_BYTES / MB) /* 1 KB each, behind the first level's 16 KB */
_Static_assert(0x4000 + SECOND_LEVELS * 0x400 <= GPU_TABLE_BYTES, "a table is too small");
_Static_assert(GPU_TABLES + GPU_CLIENTS * GPU_TABLE_BYTES <= GPU_SLICES, "the tables run into the programs' memory");
_Static_assert(!(GPU_TABLE_BYTES & 0x3FFF) && !(GPU_TABLES & 0x3FFF), "TTBR0 wants 16 KB");

u32 table_of(u32 client) { return GPU_TABLES + client * GPU_TABLE_BYTES; }

static u32 second_level(u32 client, u32 address) { /* or 0 */
    u32 slice = GPU_SLICES + client * GPU_SLICE_BYTES, n;
    if (address - (GPU_RING & -MB) < MB) n = 0;
    else if (address - slice < GPU_SLICE_BYTES) n = 1 + (address - slice) / MB;
    else if (address - GPU_WINDOW < GPU_WINDOW_BYTES) n = 1 + SLICE_MBS + (address - GPU_WINDOW) / MB;
    else return 0;
    return table_of(client) + 0x4000 + n * 0x400;
}

int table_set(u32 client, u32 address, u32 page) {
    u32 second = second_level(client, address);
    if (!second) return 0;
    REG(second + (address >> 12 & 0xFF) * 4) = page ? page | SMALL_PAGE : 0;
    return 1;
}

u32 table_page(u32 client, u32 address) {
    u32 second = second_level(client, address), entry = second ? REG(second + (address >> 12 & 0xFF) * 4) : 0;
    return entry & 2 ? entry & ~4095u : 0;
}

void table_clear(u32 client) {
    u32 table = table_of(client);
    for (u32 i = 0; i < 0x4000 + SECOND_LEVELS * 0x400; i += 4) REG(table + i) = 0;
    for (u32 mb = 0; mb < 4096; mb++) {
        u32 second = second_level(client, mb * MB);
        if (second) REG(table + mb * 4) = second | 1;
    }
    for (u32 i = 0; i < RING_WORDS * 4; i += 4096) table_set(client, GPU_RING + i, GPU_RING + i);
    table_set(client, GPU_FENCE, GPU_FENCE);
}

void table_use(u32 client) {
    __asm__ volatile("dsb");
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            REG(CTX(unit, c, TTBR0)) = table_of(client);
            __asm__ volatile("dsb");
            (void)REG(CTX(unit, c, TTBR0));
        }
    forget();
}

/* The reads at the end of both make sure that the line is down before the interrupt controller hears that we are done. */
u32 gpu_interrupt(void) {
    u32 status = REG(GPU(INT_STATUS));
    REG(GPU(INT_CLEAR)) = status;
    __asm__ volatile("dsb");
    (void)REG(GPU(INT_STATUS));
    return status;
}

u32 protection_interrupt(u32 unit, struct fault *fault) {
    u32 found = 0;
    for (u32 c = 0; c < 2; c++) {
        u32 fsr = REG(CTX(unit, c, FSR));
        if (!fsr) continue;
        found |= 1u << c;
        fault->count++;
        fault->context = c;
        fault->fsr = fsr;
        fault->far = REG(CTX(unit, c, FAR));
        fault->fsynr0 = REG(CTX(unit, c, FSYNR0));
        fault->fsynr1 = REG(CTX(unit, c, FSYNR0 + 4));
        REG(CTX(unit, c, FSR)) = fsr;
        __asm__ volatile("dsb");
        if (fsr >> 30 & 1) REG(CTX(unit, c, RESUME)) = 1; /* SS: an access is held. End it, don't try it again */
        __asm__ volatile("dsb");
        (void)REG(CTX(unit, c, FSR));
    }
    return found;
}

void gpu_halt(void) {
    REG(GPU(ME_CNTL)) |= 3u << 27;
    __asm__ volatile("dsb");
}
