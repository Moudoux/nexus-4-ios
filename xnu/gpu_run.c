/* Runs commands on the Adreno 320: memory protection, microcode, command ring. Worked on the phone in run m6-b-2.
 * Sources: drivers/iommu/msm_iommu_dev.c and include/mach/iommu_hw-8xxx.h in reference/mako-kernel (protection);
 * a3xx_hw_init and a3xx_me_init in Linux 7.0.1's drivers/gpu/drm/msm/adreno/a3xx_gpu.c, compared with a3xx_start and
 * a3xx_rb_init in the Nexus 4 kernel's drivers/gpu/msm (the GPU); register and command numbers from Mesa's registers/adreno. */
#include "gpu_run.h"

const u32 units[UNITS] = {0x07C00000, 0x07D00000};
u32 ring_pages[8], fence_cpu, fence_gpu;
static u32 ring_next, fence;

__asm__(".section .rodata\n .balign 4\n"
        "pm4: .incbin \"a300_pm4.fw\"\n pm4_end:\n .balign 4\n"
        "pfp: .incbin \"a300_pfp.fw\"\n pfp_end:\n .balign 4\n .text\n");
extern const u32 pm4[], pm4_end[], pfp[], pfp_end[];

static void protection_reset(u32 unit) { /* msm_iommu_reset, with its values */
    u32 b = units[unit];
    static const u32 global[] = {CR, 0xFFF8C /* ESRRESTORE */, 0xFFE8C /* TESTBUSCR */, 0xFFE00 /* TLBRSW */,
                                 0xFFF00 /* GLOBAL_TLBIALL */, 0xFFFFC /* RPU_ACR */};
    static const u32 context[] = {ACTLR, SCTLR, 0x024 /* FSRRESTORE */, TTBR0, 0x014 /* TTBR1 */, 0x018 /* TTBCR */, 0x04C /* BFBCR */,
                                  PAR, FAR, 0x044 /* TLBFLPTER */, 0x048 /* TLBSLPTER */, 0x03C /* TLBLCKR */, 0x800 /* CTX_TLBIALL */,
                                  0x808 /* TLBIVA */, 0x034 /* PRRR */, 0x038 /* NMRR */, 0x008 /* CONTEXTIDR */};
    for (u32 i = 0; i < sizeof global / 4; i++) REG(b + global[i]) = 0;
    REG(b + CR) = 1u << 6; /* TLBLKCRWE */
    for (u32 c = 0; c < CONTEXTS; c++)
        for (u32 i = 0; i < sizeof context / 4; i++) REG(CTX(unit, c, context[i])) = 0;
    __asm__ volatile("dsb");
}

void protection_check(u32 unit) {
    say("memory protection %u\n", unit);
    show("  SCTLR before", CTX(unit, 0, SCTLR));
    if (faulted) stop("the memory protection faults");
    protection_reset(unit);

    /* Linux's own check (msm_iommu_probe): on, translate address 0 without tables, which has to report something. */
    REG(CTX(unit, 0, SCTLR)) = 1;
    REG(CTX(unit, 0, PAR)) = 0;
    REG(CTX(unit, 0, ACTLR)) = 1u << 16; /* V2PCFG */
    REG(CTX(unit, 0, V2PPR)) = 0;
    __asm__ volatile("dsb");
    u32 par = REG(CTX(unit, 0, PAR));
    REG(CTX(unit, 0, ACTLR)) = 0;
    REG(CTX(unit, 0, SCTLR)) = 0;
    __asm__ volatile("dsb");
    say("  PAR %x\n", par);
    check("  translates an address", par != 0);

    /* msm_iommu_ctx_probe: streams 0-15 to context 0, 16-31 to context 1, not secure, faults to the normal interrupt.
     * With both contexts off it doesn't matter which one a stream has, so the mapping is only shown. */
    for (u32 stream = 0; stream < 32; stream++) {
        REG(units[unit] + M2VCBR + stream * 4) = 3u << 22 | (stream / 16) << 8;
        REG(units[unit] + CBACR + stream / 16 * 4) = 1u << 24;
    }
    __asm__ volatile("dsb");
    say("  stream 0 %x, 16 %x; CBACR %x %x\n", REG(units[unit] + M2VCBR), REG(units[unit] + M2VCBR + 64), REG(units[unit] + CBACR),
        REG(units[unit] + CBACR + 4));

    /* What Linux depends on reading, in the two contexts it uses (__program_context, kgsl_iommu_get_current_ptbase).
     * SCTLR has to read 1 while on, or reading 0 afterwards wouldn't show that it is off. The GPU is idle. */
    for (u32 c = 0; c < 2; c++) {
        REG(CTX(unit, c, TTBR0)) = 0x12344000;
        REG(CTX(unit, c, ACTLR)) = 3u << 16;
        __asm__ volatile("dsb");
        u32 table = REG(CTX(unit, c, TTBR0)), actlr = REG(CTX(unit, c, ACTLR));
        REG(CTX(unit, c, TTBR0)) = 0;
        REG(CTX(unit, c, ACTLR)) = 0;
        REG(CTX(unit, c, SCTLR)) = 1;
        __asm__ volatile("dsb");
        u32 on = REG(CTX(unit, c, SCTLR));
        REG(CTX(unit, c, SCTLR)) = 0;
        __asm__ volatile("dsb");
        u32 off = REG(CTX(unit, c, SCTLR));
        say("  context %u: TTBR0 %x ACTLR %x, SCTLR on %x off %x\n", c, table, actlr, on, off);
        check("  registers keep values", (table & 0xFFFFC000) == 0x12344000 && (actlr >> 16 & 3) == 3);
        check("  goes on and off", (on & 1) && !(off & 1));
    }
}

void forget(void) { /* as Linux: only while the GPU is idle */
    __asm__ volatile("dsb");
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) REG(CTX(unit, c, CTX_TLBIALL)) = 0;
    __asm__ volatile("dsb");
}

void protection_on(u32 first_level) { /* __program_context without the cached tables ("redirect") */
    __asm__ volatile("dsb");
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            /* On a miss walk the table, also for V2PPR; report faults and hold the access until RESUME; bits 4-6: RCOSH, RCISH, RCNSH */
            REG(CTX(unit, c, ACTLR)) = 3u << 16 | 1u << 14 | 3u << 12 | 7u << 4 | 1u << 1;
            REG(CTX(unit, c, TTBCR)) = 0;
            REG(CTX(unit, c, TTBR0)) = first_level;
            REG(CTX(unit, c, PRRR)) = 0xFF0A81A8;
            REG(CTX(unit, c, NMRR)) = 0x40E040E0;
            REG(CTX(unit, c, BFBCR)) = 1;
            __asm__ volatile("dsb");
            REG(CTX(unit, c, SCTLR)) = 1u << 1 | 1; /* TRE, M */
        }
    __asm__ volatile("dsb");
}

u32 where(u32 unit, u32 c, u32 address) { /* msm_iommu_iova_to_phys */
    REG(CTX(unit, c, V2PPR)) = address & 0xFFFFF000;
    __asm__ volatile("dsb");
    return REG(CTX(unit, c, PAR));
}

static void write_list(const u32 (*list)[2], u32 n) {
    for (u32 i = 0; i < n; i++) REG(GPU(list[i][0])) = list[i][1];
    __asm__ volatile("dsb");
}

#define GUARD(first, bits) (0x60000000u | (bits) << 24 | (first) << 2) /* 1 << bits registers, neither read nor written */
static void configure(u32 ring_gpu) { /* a3xx_hw_init, the values for the Adreno 320; the Nexus 4 kernel has the same */
    static const u32 list[][2] = {
        {0x302C, 0x10101010}, {0x302D, 0x10101010}, {0x3034, 0x10101010}, {0x3035, 0x10101010}, {0x3036, 0x00000303},
        {0x3030, 0x10101010}, {0x3031, 0x10101010}, {0x302A, 0x000000FF}, {0x303C, 0x00000030}, {0x305E, 0x0000003C},
        {0x305F, 0x003C003C}, {0x301C, 0x000000FF}, {0x301D, 0x000000A4},              /* its bus interface, VBIF */
        {0x088, 0xFFFFFFFF}, {0x012, 0x10}, {0x033, 0x10}, {0x020, 1}, {0x021, 0xA6FFFFFF}, /* idle detection, error reports */
        {POWER_COUNTERS_ON, 0x00030000}, {0x050, 0x00010FFF}, {0xE82 /* cache line size */, 1}, {0x010, 0xBFFFFFFF},
        {COUNTERS_ON, 1}, {INT_CLEAR, 0xFFFFFFFF}, {INT_MASK, 0x0231EF22},
        {RB_CNTL, 1u << 27 | 2u << 8 | 12},                           /* 32 KB, read by 32 bytes, no copy of RPTR */
        /* What commands may not touch: a3xx_protect_init in the Nexus 4 kernel. Mainline's list forbids 0x10, which Mesa changes
         * at the start of every job, and allows 0x18, the reset. */
        {PROTECT_CTRL, 7}, {PROTECT + 0, GUARD(0x018, 0)}, {PROTECT + 1, GUARD(0x020, 2)}, {PROTECT + 2, GUARD(0x033, 0)},
        {PROTECT + 3, GUARD(0x042, 0)}, {PROTECT + 4, GUARD(0x050, 4)}, {PROTECT + 5, GUARD(0x063, 0)}, {PROTECT + 6, GUARD(0x100, 4)},
        {PROTECT + 7, GUARD(0x1C0, 5)}, {PROTECT + 8, GUARD(0x1EC, 1)}, {PROTECT + 9, GUARD(0x1F6, 1)}, {PROTECT + 10, GUARD(0x1F8, 2)},
        {PROTECT + 11, GUARD(0x45E, 2)}, {PROTECT + 12, GUARD(0x460, 4)}, {PROTECT + 13, GUARD(0xCC0, 0)}, {PROTECT + 14, GUARD(0x3000, 6)},
        {CP_DEBUG, 1u << 27 | 1u << 25}};
    write_list(list, sizeof list / sizeof *list);
    REG(GPU(RB_BASE)) = ring_gpu;
}

/* The first word of each file isn't loaded. Read back as the Nexus 4 kernel does for its crash reports. */
static void load(const char *name, const u32 *from, const u32 *end, u32 write_at, u32 read_at, u32 data) {
    u32 wrong = 0, words = (u32)(end - from) - 1;
    REG(GPU(write_at)) = 0;
    for (u32 i = 1; i <= words; i++) REG(GPU(data)) = from[i];
    __asm__ volatile("dsb");
    REG(GPU(read_at)) = 0;
    for (u32 i = 1; i <= words; i++) {
        u32 v = REG(GPU(data));
        if (v != from[i] && wrong++ < 3) say("  word %u is %x, not %x\n", i, v, from[i]);
    }
    say("microcode %s, %u words, %u wrong\n", name, words, wrong);
    check("microcode", !wrong);
}

void protection_clock(void) { /* smmu_p */
    set(AHB_EN, 1u << 15);
    wait_us(10);
    if (!(REG(AHB_EN) >> 26 & 1) && REG(HALT_F) >> 22 & 1) stop("the memory protection's clock doesn't run");
}

void put_word(u32 word) {
    REG(ring_pages[ring_next / 1024] + ring_next % 1024 * 4) = word;
    ring_next = (ring_next + 1) % RING_WORDS;
}

void put_write(u32 address, u32 value) {
    put_word(PKT3(CP_MEM_WRITE, 2));
    put_word(address);
    put_word(value);
}

void go(void) {
    __asm__ volatile("dsb");
    REG(GPU(RB_WPTR)) = ring_next;
    __asm__ volatile("dsb");
}

void show_state(void) {
    static const struct { const char *name; u32 reg; } list[] = {
        {"  STATUS", STATUS}, {"  CP_STAT", 0x47F}, {"  RPTR", RB_RPTR}, {"  WPTR", RB_WPTR}, {"  INT_STATUS", INT_STATUS}, {"  ME_CNTL", ME_CNTL},
        {"  ME_STATUS", 0x1F7}, {"  HW_FAULT", 0x45C}, {"  PROTECT_STATUS", 0x45F}, {"  AHB_ERROR", 0x027}, {"  scratch 2", SCRATCH + 2}};
    for (u32 i = 0; i < sizeof list / sizeof *list; i++) show(list[i].name, GPU(list[i].reg));
    for (u32 unit = 0; unit < UNITS; unit++)
        for (u32 c = 0; c < 2; c++) {
            say("  protection %u context %u: FSR %x FAR %x\n", unit, c, REG(CTX(unit, c, FSR)), REG(CTX(unit, c, FAR)));
        }
}

int finished(void) {
    for (u32 i = 0; i < 10000; i++) {
        if (REG(GPU(RB_RPTR)) == ring_next && !(REG(GPU(STATUS)) >> 31)) return 1;
        wait_us(10);
    }
    return 0;
}

void run(const char *what) {
    go();
    int done = finished();
    u32 errors = REG(GPU(INT_STATUS)) & INT_ERRORS;
    if (done && !errors) return;
    say("%s: %s, errors %x\n", what, done ? "finished" : "not finished after 100 ms", errors);
    show_state();
    stop(what);
}

void put_invalidate(void) { /* as Mesa at the start of a job (fd3_emit_cache_flush) and kgsl when the program changes */
    put_word(PKT3(CP_WAIT_FOR_IDLE, 1)); put_word(0);
    put_word(PKT0(UCHE_INVALIDATE, 2)); put_word(0); put_word(0x90000000); /* everything, whatever the address */
}

void put_flush(u32 number) { /* the end of a3xx_submit */
    put_word(PKT3(CP_EVENT_WRITE, 1)); put_word(HLSQ_FLUSH);
    put_word(PKT3(CP_WAIT_FOR_IDLE, 1)); put_word(0);
    put_word(PKT3(CP_EVENT_WRITE, 3)); put_word(1u << 31 | CACHE_FLUSH_TS); put_word(fence_gpu); put_word(number);
}

void flush_and_wait(void) {
    u32 want = ++fence, i = 0;
    REG(GPU(INT_CLEAR)) = INT_FLUSHED;
    put_flush(want);
    run("flush");
    while (REG(fence_cpu) != want && ++i < 10000) wait_us(10);
    if (i < 10000) return;
    say("fence %x, not %x\n", REG(fence_cpu), want);
    show_state();
    stop("the flush never wrote its number");
}

void gpu_start(u32 ring_gpu) {
    for (u32 i = 0; i < RING_WORDS; i++) REG(ring_pages[i / 1024] + i % 1024 * 4) = 0;
    ring_next = 0;
    soft_reset();
    show("ME_CNTL", GPU(ME_CNTL));
    configure(ring_gpu);
    load("PM4", pm4, pm4_end, ME_RAM_WADDR, ME_RAM_RADDR, ME_RAM_DATA);
    load("PFP", pfp, pfp_end, PFP_ADDR, PFP_ADDR, PFP_DATA);
    if (failures) stop("the microcode didn't load");
    REG(GPU(QUEUE_THRESHOLDS)) = 0x000E0602;
    REG(GPU(ME_CNTL)) = 0; /* go */
    watchdog_pet();

    say("first command, ME_INIT\n");
    static const u32 init[17] = {0x3f7, 0, 0, 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154, 1};
    put_word(PKT3(CP_ME_INIT, 17));
    for (u32 i = 0; i < 17; i++) put_word(init[i]);
    run("ME_INIT");
    check("ME_INIT", 1);
}
