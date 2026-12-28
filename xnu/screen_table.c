/* The display unit's memory protection. Sources in reference/mako-kernel: drivers/iommu/msm_iommu.c (__program_context, __reset_context,
 * msm_iommu_fault_handler), msm_iommu_dev.c (msm_iommu_reset, msm_iommu_ctx_probe), arch/arm/mach-msm/devices-iommu.c (addresses, streams)
 * and clock-8960.c (clocks). The register values are those of gpu_run.c, which worked on the phone for the GPU's units.
 *
 * Linux's own check of a unit (msm_iommu_probe) is left out on purpose: it switches a context on without a table, and here the screen is
 * running. It isn't known which unit DMA_P uses, so all contexts get the same table. */
#include "layout.h"
#include "screen_table.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))
#define CONTEXT(unit, context, reg) REG(screen_unit[unit] + ((context) << 12) + (reg))
#define FOR_CONTEXTS(u, c) for (u32 u = 0; u < SCREEN_UNITS; u++) for (u32 c = 0; c < SCREEN_CONTEXTS; c++)

#define SCTLR 0x000
#define ACTLR 0x004
#define TTBR0 0x010
#define TTBCR 0x018
#define PAR 0x01C
#define FSR 0x020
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

#define AHB_EN 0x008
#define MAXI_EN 0x018
#define HALT_E 0x1D8
#define HALT_F 0x1DC

#define FIRST_BYTES 0x4000u
#define SECONDS ((SCREEN_TABLE_BYTES - FIRST_BYTES) / 1024)

uintptr_t screen_unit[SCREEN_UNITS], screen_clocks, screen_table;
static u32 used;

static void barrier(void) { __asm__ volatile("dsb" : : : "memory"); }

void screen_table_clear(void) {
    for (u32 i = 0; i < SCREEN_TABLE_BYTES; i += 4) REG(screen_table + i) = 0;
    used = 0;
    barrier();
}

volatile u32 *screen_entries(u32 address, u32 megabytes) {
    if (used + megabytes > SECONDS) return 0;
    u32 at = FIRST_BYTES + used * 1024;
    for (u32 i = 0; i < megabytes; i++) REG(screen_table + ((address >> 20) + i) * 4) = (SCREEN_TABLE + at + i * 1024) | 1;
    used += megabytes;
    barrier();
    return (volatile u32 *)(screen_table + at);
}

const char *screen_clocks_on(void) {
    REG(screen_clocks + AHB_EN) |= 1u << 15; /* smmu_p: the units' registers */
    barrier();
    REG(screen_clocks + MAXI_EN) |= 1u << 23; /* mdp_axi */
    barrier();
    screen_wait(10);
    if (!(REG(screen_clocks + AHB_EN) >> 26 & 1) && REG(screen_clocks + HALT_F) >> 22 & 1) return "the units' register clock doesn't run";
    if (REG(screen_clocks + HALT_E) >> 8 & 1) return "MDP's bus clock doesn't run";
    return 0;
}

const char *screen_units_on(void) {
    static const u32 zero[] = {ACTLR, 0x024 /* FSRRESTORE */, TTBR0, 0x014 /* TTBR1 */, TTBCR, BFBCR, PAR, FAR, 0x044 /* TLBFLPTER */,
                               0x048 /* TLBSLPTER */, 0x03C /* TLBLCKR */, CTX_TLBIALL, 0x808 /* TLBIVA */, PRRR, NMRR, 0x008 /* CONTEXTIDR */};
    static const u32 global[] = {0xFFF8C /* ESRRESTORE */, 0xFFE8C /* TESTBUSCR */, 0xFFE00 /* TLBRSW */, 0xFFF00 /* GLOBAL_TLBIALL */,
                                 0xFFFFC /* RPU_ACR */};
    FOR_CONTEXTS(u, c) if (CONTEXT(u, c, SCTLR) & 1) return "a context is on already";

    /* All contexts are off, so nothing is translated, whichever one a stream has. The streams first, in case CR's reset value kept them out. */
    for (u32 u = 0; u < SCREEN_UNITS; u++) {
        for (u32 c = 0; c < SCREEN_CONTEXTS; c++) REG(screen_unit[u] + CBACR + c * 4) = 1u << 24;
        for (u32 stream = 0; stream <= 10; stream++) REG(screen_unit[u] + M2VCBR + stream * 4) = 3u << 22 | (stream != 0 && stream != 2) << 8;
    }
    FOR_CONTEXTS(u, c) for (u32 i = 0; i < sizeof zero / 4; i++) CONTEXT(u, c, zero[i]) = 0;
    for (u32 u = 0; u < SCREEN_UNITS; u++) {
        for (u32 i = 0; i < sizeof global / 4; i++) REG(screen_unit[u] + global[i]) = 0;
        REG(screen_unit[u] + CR) = 1u << 6; /* TLBLKCRWE */
    }
    FOR_CONTEXTS(u, c) {
        CONTEXT(u, c, FSR) = CONTEXT(u, c, FSR);
        CONTEXT(u, c, ACTLR) = 3u << 16 | 1u << 14 | 3u << 12 | 7u << 4 | 1u << 1; /* see protection_on in gpu_run.c */
        CONTEXT(u, c, TTBR0) = SCREEN_TABLE;
        CONTEXT(u, c, PRRR) = 0xFF0A81A8;
        CONTEXT(u, c, NMRR) = 0x40E040E0;
        CONTEXT(u, c, BFBCR) = 1;
    }
    barrier();
    FOR_CONTEXTS(u, c) CONTEXT(u, c, SCTLR) = 1u << 1 | 1; /* TRE, M */
    barrier();
    return 0;
}

void screen_units_off(void) {
    FOR_CONTEXTS(u, c) CONTEXT(u, c, SCTLR) = 0;
    barrier();
}

void screen_forget(void) {
    barrier(); /* the table's new entries are in memory */
    FOR_CONTEXTS(u, c) CONTEXT(u, c, CTX_TLBIALL) = 0;
    barrier();
}

u32 screen_where(u32 unit, u32 context, u32 address) {
    CONTEXT(unit, context, V2PPR) = address & 0xFFFFF000;
    barrier();
    return CONTEXT(unit, context, PAR);
}

int screen_faulted(struct screen_fault *f) {
    FOR_CONTEXTS(u, c) {
        u32 status = CONTEXT(u, c, FSR);
        if (!status) continue;
        *f = (struct screen_fault){u, c, status, CONTEXT(u, c, FAR), CONTEXT(u, c, FSYNR0)};
        return 1;
    }
    return 0;
}

void screen_resume(const struct screen_fault *f) {
    CONTEXT(f->unit, f->context, FSR) = f->status;
    barrier();
    CONTEXT(f->unit, f->context, RESUME) = 1; /* terminate it */
    barrier();
}
