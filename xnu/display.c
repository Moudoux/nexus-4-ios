/* Apple's IOMobileFramebuffer on the Nexus 4's screen. build.py turns the iPhone's display driver (AppleMobileCLCD)
 * back into its hardware-free base class and points a few of its methods here. Which methods, the object's layout and
 * the kernel's addresses come from m0xnu's disp.c and mkxnu.py (GPL-3.0).
 *
 * The bootloader leaves the panel on, with MDP's DMA_P reading 24-bit pixels. With the first frame from iOS this
 * switches DMA_P to 32-bit pixels (as Linux's mdp_dma_dsi_video.c would) and two buffers of its own.
 *
 * A picture is completed once the screen has left the one before it, at its vertical sync. MDP's interrupt says when
 * (as Linux's mdp4_isr): it starts our thread, which takes the driver's command gate. A timer does it if that doesn't come.
 *
 * With display_direct a picture isn't copied: MDP reads iOS's own pages through a table (screen_table.c). There are two places ("slots") in
 * it, and only the one that isn't on the screen changes. iOS gets a surface back when the next swap completes, so after the screen has left
 * it. Whatever doesn't fit is copied as before. */
#include "layout.h"
#include "screen_table.h"
#include "storage.h"
#include "light.h"

typedef uint32_t u32;
#define REG(a) (*(volatile u32 *)(a))
#define FIELD(object, at) REG((uintptr_t)(object) + (at))
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define memory_at ((void *(*)(u32, u32, u32))0x8035a161) /* IOMemoryDescriptor::withPhysicalAddress */
#define memory_map ((void *(*)(void *, u32))0x8035fc55)
#define map_address ((uintptr_t (*)(void *))0x8035f955)
#define DIRECTION_BOTH 3u
#define WRITE_COMBINED 0x400u
#define call_allocate ((void *(*)(void (*)(void *, void *), void *))0x800456e9)
#define call_now ((int (*)(void *, void *))0x80045a55) /* thread_call_enter1: fine in an interrupt, and it takes the call out of the timer's queue */
#define call_enter ((int (*)(void *, u32, u32, u32, u32, u32, u32, u32, u32))0x800465e9)
#define EXACT 1u /* without it the kernel may be 1 ms late on purpose */
#define deadline_after ((void (*)(u32, u32, uint64_t *))0x8001edbd) /* interval, unit in ns, result */
#define fb_start ((int (*)(void *, void *))0x80d360b9)
#define fb_swap_complete ((void (*)(void *, int))0x80d39a55)
#define fb_vbl_notify ((void (*)(void *, u32))0x80d3a375)
#define fb_vbl_clients ((void (*)(void *, u32, u32, u32, u32, u32, u32))0x80d376ed)

/* Fields of the IOMobileFramebuffer object. */
#define PENDING 0x918 /* the swap being shown */
#define QUEUE 0x91c
#define QUEUE_LAST 0x920
#define VBL_CLIENTS 0x92c
#define GATE 0x970

/* Of an IOSurface: how it is mapped. 0 is cached, 0x100 not cached, 0x400 write-combined (stored at 0x80612d24). */
#define SURFACE_CACHE 0x88

#define MDP_PA 0x05100000u
#define INTR_ENABLE 0x50u
#define INTR_STATUS 0x54u
#define INTR_CLEAR 0x58u
#define PRIMARY_VSYNC 0x80u
#define UNDERRUN 0x100u
#define DMA_P 0x90000u /* config, size, address, stride */
#define XRGB8888 (1u << 26)
#define ROW (FB_WIDTH * 4u)
#define FRAME_US 16667u
#define LATE_US 25000u            /* no interrupt for so long: the timer does its work */
#define MS 6750u                  /* of dgt() */
#define SILENT (67u * MS)         /* four pictures without an interrupt: go back to the timer alone */
#define TURN (2000u * MS)         /* how long each rule lasts when they are compared */

static uintptr_t mdp;
static uint8_t *buffers[2];
static u32 shown = 1; /* the buffer on the screen; the first frame goes to 0 */
static u32 flipped;   /* waiting for MDP to take the new address */
static u32 flipped_at; /* syncs when it was written */
static void *vsync_call;
static uint64_t next_vsync;
static u32 gaps[16], last_swap; /* vsyncs between swaps; 15 and more in the last */
static u32 swaps, frames, vsyncs, no_gate, late, underruns, no_surface, bad_page, short_frames, copy_ticks, copy_longest;

/* The screen's own vertical sync. The interrupt counts it; without one, vsync_gated sees it in the status, as before. */
static volatile u32 syncs, sync_at, irqs, irq_at, left_at;
static u32 seen_irqs, ran_at, strange, strange_now, quick, fallbacks;
static volatile u32 line_on, following;
static const char *line_off = "never on";

/* build.py --compare-vsync: every TURN the other rule, with numbers for each, so that the same scrolling measures both.
 * 0 is our own timer, as before, 1 the screen's interrupt. */
u32 display_compare;
static u32 turn, turn_at;
static struct rule {
    u32 pictures, wait, left, left_longest, over_1ms, queued, queue_wait, gaps, gap, prepared, prepare, prepare_longest, underruns;
} rules[2];
/* build.py --direct and --compare-direct: 0 copies every picture, 1 shows them where they are, 2 takes turns, with the interrupt's rule for both. */
u32 display_direct;
#define PAGES (FB_BYTES / 4096u)
#define SLOT(n) (SCREEN_SLOTS + (n) * SCREEN_SLOT_BYTES)
static struct slot {
    volatile u32 *entries;
    void *memory; /* iOS's, held by us as well, so that its pages stay while the screen reads them */
    u32 uncached;
} slots[2];
static u32 slot = 1;  /* the last one that was shown */
static int direct_on; /* the screen's address is that slot, not a buffer */
static int units_on;
static const char *direct_off = "not asked for", *refusal = "none"; /* why every picture, or the last refused one, is copied */
static u32 directs, refused, left_slots, faults;
static struct screen_fault first_fault;

/* iOS woke up: how many more vsyncs until the light may go on. One until the screen has the picture, one until all its lines are the new ones. */
static u32 dark, waking;

static u32 taken_at, taken_turn, last_taken, last_taken_turn, written_at, queued_at;

static u32 irq_save(void) {
    u32 s;
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(s) : : "memory");
    return s;
}
static void irq_restore(u32 s) { __asm__ volatile("msr cpsr_c, %0" : : "r"(s) : "memory"); }

/* A device's line, for the first processor, on as long as the source is. */
extern uintptr_t gicd; /* shim.c */
static void interrupt_line(u32 id, int on) {
    u32 bit = 1u << id % 32, shift = id % 4 * 8, s = irq_save();
    REG(gicd + 0x180 + id / 32 * 4) = bit;
    if (on) {
        REG(gicd + 0x800 + id / 4 * 4) = (REG(gicd + 0x800 + id / 4 * 4) & ~(0xffu << shift)) | 1u << shift;
        REG(gicd + 0xC00 + id / 16 * 4) &= ~(2u << id % 16 * 2);
        REG(gicd + 0x280 + id / 32 * 4) = bit;
        REG(gicd + 0x100 + id / 32 * 4) = bit;
    }
    __asm__ volatile("dsb");
    irq_restore(s);
}

/* What MDP has reported since the last look. With interrupts off. */
static u32 look(void) {
    u32 status = REG(mdp + INTR_STATUS) & (PRIMARY_VSYNC | UNDERRUN);
    if (!status) return 0;
    REG(mdp + INTR_CLEAR) = status;
    (void)REG(mdp + INTR_STATUS); /* it has arrived, so the line is down */
    if (status & UNDERRUN) { underruns++; rules[turn & 1].underruns++; }
    if (status & PRIMARY_VSYNC) {
        sync_at = dgt();
        if (flipped && syncs == flipped_at) left_at = sync_at;
        syncs++;
    }
    return status;
}

static void give_up(const char *why) {
    REG(mdp + INTR_ENABLE) = 0;
    interrupt_line(MDP_LINE, 0);
    line_on = following = 0;
    line_off = why;
}

/* From iack() in shim.c, before the controller hears that we are done. */
void display_irq(void) {
    if (!line_on) return;
    if (!(look() & PRIMARY_VSYNC)) {
        strange++;
        if (++strange_now == 100) give_up("for nothing"); /* it would come forever */
        return;
    }
    strange_now = 0;
    u32 t = sync_at;
    if (irqs && t - irq_at < MS) {
        if (++quick == 100) { give_up("too often"); return; }
    } else quick = 0;
    irq_at = t;
    irqs++;
    if (following) call_now(vsync_call, 0);
}

static uint64_t now(void) {
    uint64_t t;
    deadline_after(0, 1000, &t);
    return t;
}

static uint8_t *map_buffer(u32 pa, u32 bytes) {
    void *memory = memory_at(pa, bytes, DIRECTION_BOTH);
    void *map = memory ? memory_map(memory, WRITE_COMBINED) : 0;
    return map ? (uint8_t *)map_address(map) : 0;
}

/* What the kernel's own mapping has in the cache may be older than what a program has
 * drawn past the cache: throw it away. Not needed for a cached surface, where all mappings see the same. Lines are 64 bytes (level 1), 128 (level 2). */
static void forget(uintptr_t at, u32 bytes) {
    for (uintptr_t line = at & ~63u; line < at + bytes; line += 64)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(line) : "memory");
    __asm__ volatile("dsb" : : : "memory");
}

static void copy(u32 *to, const u32 *from, u32 bytes) {
    for (; bytes >= 32; bytes -= 32)
        __asm__ volatile("pld [%1, #256]\n ldmia %1!, {r3, r4, r5, r6, r8, r10, r11, r12}\n"
            "stmia %0!, {r3, r4, r5, r6, r8, r10, r11, r12}"
            : "+r"(to), "+r"(from) : : "r3", "r4", "r5", "r6", "r8", "r10", "r11", "r12", "memory");
    for (; bytes >= 4; bytes -= 4) *to++ = *from++;
}

/* Copies an IOSurface, page by page through the kernel's own mapping of RAM. Returns the
 * rows copied. */
static u32 copy_surface(void *surface, uint8_t *to) {
    void **methods = *(void ***)surface;
    void *memory = ((void *(*)(void *, u32))methods[0x64 / 4])(surface, 0);
    if (!memory) return 0;
    u32 start = ((u32 (*)(void *, u32))methods[0x6c / 4])(surface, 0), stride = FIELD(surface, 0x68), uncached = FIELD(surface, SURFACE_CACHE);
    if (stride < ROW || stride > ROW * 4 || stride & 3) { bad_page = stride; return 0; }
    u32 (*segment)(void *, u32, u32 *) = (u32 (*)(void *, u32, u32 *))(*(void ***)memory)[0x84 / 4];
    for (u32 y = 0; y < FB_HEIGHT; y++)
        for (u32 x = 0; x < ROW;) {
            u32 length = 0, pa = segment(memory, start + y * stride + x, &length), n = ROW - x;
            if (length < n) n = length;
            if (!pa || !n || (pa | n) & 3 || pa < PHYS || pa - PHYS > MEMSIZE - n) { bad_page = pa; return y; }
            if (uncached) forget(pa - PHYS + VIRT, n);
            copy((u32 *)(to + y * ROW + x), (const u32 *)(pa - PHYS + VIRT), n);
            x += n;
        }
    return FB_HEIGHT;
}

static void show(u32 address) {
    __asm__ volatile("dsb" : : : "memory");
    if (!frames++) {
        screen_release();
        u32 config = REG(mdp + DMA_P);
        REG(mdp + DMA_P + 0xc) = ROW;
        REG(mdp + DMA_P) = config | XRGB8888;
        put("[shim] display: first frame, DMA_P config was "); put_hex(config); put("\n");
    }
    REG(mdp + DMA_P + 8) = address;
    __asm__ volatile("dsb" : : : "memory");
    u32 s = irq_save();
    look(); /* a vsync up to here may have been before the address: wait for the next one */
    flipped = 1;
    flipped_at = syncs;
    written_at = dgt();
    irq_restore(s);
}

static void show_buffer(u32 n) {
    shown = n;
    direct_on = 0;
    show(FB_FIRST + n * FB_BYTES);
}

/* ---- without copying ---- */
void screen_wait(u32 us) { for (u32 start = dgt(); dgt() - start < us * 27 / 4 + 1;) {} }

/* In display_start_hardware, before the GPU's code starts: both change the clocks' registers. */
static void direct_prepare(void) {
    screen_table = (uintptr_t)map_buffer(SCREEN_TABLE, SCREEN_TABLE_BYTES);
    screen_clocks = ml_io_map(SCREEN_CLOCKS_PA, 0x1000);
    for (u32 u = 0; u < SCREEN_UNITS; u++) screen_unit[u] = ml_io_map(SCREEN_UNIT_PA(u), SCREEN_UNIT_BYTES);
    if (!screen_table || !screen_clocks || !screen_unit[0] || !screen_unit[1]) { direct_off = "can't map the units or the table"; return; }
    screen_table_clear();
    volatile u32 *own = screen_entries(FB_FIRST, (2 * FB_BYTES + 0xFFFFF) >> 20); /* the buffers, at their own addresses */
    for (u32 i = 0; i < 2; i++) slots[i].entries = screen_entries(SLOT(i), SCREEN_SLOT_BYTES >> 20);
    if (!own || !slots[0].entries || !slots[1].entries) { direct_off = "no room in the table"; return; }
    for (u32 i = 0; i < 2 * PAGES; i++) own[i] = (FB_FIRST + i * 4096) | SCREEN_PAGE;
    direct_off = screen_clocks_on();
}

/* Once a buffer is on the screen: it is in the table at its own address, so nothing should change when the units go on. Right behind
 * a vsync, before the first line is read; the second one since the address was written, in case MDP takes that only at the first line. The
 * bootloader's picture isn't in the table. Without the interrupt we can't be sure of any vsync. */
static void direct_start(void) {
    if (units_on || direct_off || !line_on || !frames || flipped || syncs - flipped_at < 2) return;
    u32 s = irq_save();
    if (dgt() - sync_at > 200 * 27 / 4) { irq_restore(s); return; } /* 24 lines are about 300 us; so at another vsync */
    const char *why = screen_units_on();
    irq_restore(s);
    if (why) { direct_off = why; return; }
    for (u32 u = 0; u < SCREEN_UNITS; u++)
        for (u32 c = 0; c < SCREEN_CONTEXTS; c++)
            for (u32 at = FB_FIRST; at < FB_FIRST + 2 * FB_BYTES; at += 127 * 4096)
                if ((screen_where(u, c, at) & 0xFFFFF001) != at) direct_off = "the units don't follow the table";
    if (direct_off) { screen_units_off(); return; }
    units_on = 1;
    put("[shim] direct: the units are on\n");
}

static void let_go(struct slot *s) {
    if (!s->memory) return;
    void **methods = *(void ***)s->memory;
    ((int (*)(void *, u32))methods[0x90 / 4])(s->memory, 0); /* complete */
    ((void (*)(void *))methods[0x14 / 4])(s->memory);        /* release */
    s->memory = 0;
}

static int refuse(struct slot *s, const char *why) {
    let_go(s);
    refusal = why;
    refused++;
    return 0;
}

/* Puts the surface's pages into the slot that isn't on the screen, and shows that. 0: it has to be copied. */
static int show_directly(void *surface) {
    struct slot *s = &slots[slot ^ 1];
    let_go(s);
    void **methods = *(void ***)surface;
    void *memory = ((void *(*)(void *, u32))methods[0x64 / 4])(surface, 0);
    if (!memory) return refuse(s, "no memory");
    u32 start = ((u32 (*)(void *, u32))methods[0x6c / 4])(surface, 0);
    if (FIELD(surface, 0x68) != ROW) return refuse(s, "the rows' length");
    if (start & 4095) return refuse(s, "doesn't start with a page");
    methods = *(void ***)memory;
    if (((int (*)(void *, u32))methods[0x8c / 4])(memory, 0)) return refuse(s, "prepare"); /* counted, as iOS's own */
    ((void (*)(void *))methods[0x10 / 4])(memory); /* retain */
    s->memory = memory;
    s->uncached = FIELD(surface, SURFACE_CACHE);

    u32 (*segment)(void *, u32, u32 *) = (u32 (*)(void *, u32, u32 *))methods[0x84 / 4];
    for (u32 i = 0, pa = 0, length = 0; i < PAGES; i++, pa += 4096, length -= 4096) {
        if (length < 4096) {
            length = 0;
            pa = segment(memory, start + i * 4096, &length);
        }
        if (length < 4096 || pa & 4095 || pa < PHYS || pa - PHYS > MEMSIZE - 4096) { bad_page = pa; return refuse(s, "a page"); }
        s->entries[i] = pa | SCREEN_PAGE;
    }
    screen_forget();
    u32 i = swaps * 37 % PAGES, page = s->entries[i] & ~4095u; /* another one each time */
    for (u32 u = 0; u < SCREEN_UNITS; u++)
        for (u32 c = 0; c < SCREEN_CONTEXTS; c++)
            if ((screen_where(u, c, SLOT(slot ^ 1) + i * 4096) & 0xFFFFF001) != page) {
                direct_off = "a unit gave an old or wrong page";
                return refuse(s, direct_off);
            }
    if (!s->uncached) flush_whole_cache(); /* MDP reads memory, not the cache */
    slot ^= 1;
    direct_on = 1;
    show(SLOT(slot));
    if (!directs++) put("[shim] direct: first picture\n");
    return 1;
}

static void copy_slot(const struct slot *s, uint8_t *to) {
    for (u32 i = 0; i < PAGES; i++) {
        uintptr_t from = (s->entries[i] & ~4095u) - PHYS + VIRT;
        if (s->uncached) forget(from, 4096);
        copy((u32 *)(to + i * 4096), (const u32 *)from, 4096);
    }
}

/* The picture stays, but iOS may have its surface back once the screen has left it. */
static void leave_slot(void) {
    copy_slot(&slots[slot], buffers[shown ^ 1]);
    show_buffer(shown ^ 1);
    left_slots++;
}

/* At every vsync. None should ever come, since every address in use has a page; if one does, no more of this. */
static void direct_check(void) {
    struct screen_fault f;
    for (u32 i = 0; i < 1000 && screen_faulted(&f); i++) {
        if (!faults++) first_fault = f;
        screen_resume(&f);
        direct_off = "a fault";
    }
    if (direct_off && direct_on && !flipped) leave_slot();
}

/* The run ends, from the timer interrupt: tools/screenshot.py looks for the last picture in the buffers. */
void display_end(void) {
    if (!direct_on) return;
    copy_slot(&slots[slot], buffers[shown ^ 1]);
    shown ^= 1;
    __asm__ volatile("dsb" : : : "memory");
}

static void count_preparing(struct rule *rule, u32 took) {
    rule->prepared++;
    rule->prepare += took;
    if (took > rule->prepare_longest) rule->prepare_longest = took;
}

/* Runs under the driver's command gate, like everything that touches the queue. */
void display_swap_begin(uint8_t *self) {
    uint8_t *swap = (uint8_t *)FIELD(self, QUEUE);
    if (FIELD(self, PENDING) && swap && !queued_at) queued_at = dgt() | 1;
    if (FIELD(self, PENDING) || !swap) return;
    struct rule *rule = &rules[turn & 1];
    taken_at = dgt();
    taken_turn = turn;
    if (queued_at) { rule->queued++; rule->queue_wait += taken_at - queued_at; }
    queued_at = 0;
    if (last_taken_turn == turn && taken_at - last_taken < 250 * MS) { rule->gaps++; rule->gap += taken_at - last_taken; }
    last_taken = taken_at;
    last_taken_turn = turn;
    u32 next = FIELD(swap, 12), previous = FIELD(swap, 16);
    if (next) FIELD(next, 16) = previous;
    else FIELD(self, QUEUE_LAST) = previous;
    REG(previous) = next;
    FIELD(self, PENDING) = (uintptr_t)swap;

    void *surface = 0;
    for (u32 layer = 0; layer < 3 && !surface; layer++) surface = (void *)FIELD(swap, 20 + 4 * layer);
    swaps++;
    u32 gap = vsyncs - last_swap;
    gaps[gap < 15 ? gap : 15]++;
    last_swap = vsyncs;
    if (!surface) { /* iOS turns the screen off (docs/NOTES.md, "Power button, light and display sleep"); we keep the last picture, in the dark */
        waking = 0;
        dark = 1;
        light_want(0);
        if (no_surface++ < 20) { put("[shim] empty swap at vsync "); put_number(vsyncs); put("\n"); }
        if (direct_on) leave_slot(); /* completing this one gives iOS the surface back */
        return;
    }
    if (dark) {
        dark = 0;
        waking = 2;
    }
    if (!mdp || !buffers[0] || !buffers[1]) return;
    u32 start = dgt();
    if (units_on && !direct_off && line_on && (display_direct == 1 || turn & 1) && show_directly(surface)) {
        count_preparing(rule, written_at - start);
        return;
    }
    u32 rows = copy_surface(surface, buffers[shown ^ 1]), took = dgt() - start;
    count_preparing(rule, took);
    copy_ticks += took;
    if (took > copy_longest) copy_longest = took;
    if (swaps <= 4) {
        put("[shim] swap "); put_number(swaps);
        put(": rows "); put_number(rows);
        put(", stride "); put_number(FIELD(surface, 0x68));
        put(", cache mode "); put_hex(FIELD(surface, SURFACE_CACHE));
        put(", us "); put_number(took * 4 / 27);
        put("\n");
    }
    if (rows < FB_HEIGHT) short_frames++;
    if (rows) show_buffer(shown ^ 1);
    /* the next vsync completes it */
}

static int vsync_gated(void *self, void *a, void *b, void *c, void *d) {
    (void)a; (void)b; (void)c; (void)d;
    static u32 waited;
    int done = 1;
    if (mdp) {
        u32 s = irq_save();
        look();
        seen_irqs = irqs;
        irq_restore(s);
        /* Until then the old buffer is still being read, and the next frame would go there. */
        if (flipped && syncs == flipped_at && waited++ < 3) { late++; done = 0; }
    }
    if (done) {
        if (flipped && syncs != flipped_at && taken_turn == turn) {
            struct rule *rule = &rules[turn & 1];
            u32 left = dgt() - left_at;
            rule->pictures++;
            rule->wait += left_at - written_at;
            rule->left += left;
            if (left > rule->left_longest) rule->left_longest = left;
            if (left > MS) rule->over_1ms++;
        }
        if (flipped && syncs != flipped_at) /* the screen has left whatever it showed before */
            for (u32 i = 0; i < 2; i++) if (!direct_on || i != slot) let_go(&slots[i]);
        flipped = waited = 0;
        if (waking && !--waking) light_want(1);
        if (FIELD(self, PENDING)) fb_swap_complete(self, 1);
    }
    if (units_on) direct_check();
    else if (display_direct) direct_start();
    fb_vbl_notify(self, FRAME_US * 1000);
    if (FIELD(self, VBL_CLIENTS))
        fb_vbl_clients(self, FIELD(self, 0x58), FIELD(self, 0x5c), FIELD(self, 0x60), FIELD(self, 0x64), FIELD(self, 0x68), FIELD(self, 0x6c));
    display_swap_begin(self);
    return 0;
}

static void vsync(void *self, void *unused) {
    (void)unused;
    u32 heard = irq_at, at = dgt(); /* in this order: the interrupt may come in between */
    if (line_on && (int32_t)(at - heard) > (int32_t)SILENT) {
        u32 s = irq_save();
        give_up("silent");
        irq_restore(s);
    }
    int turns = display_compare || display_direct == 2;
    if (turns && at - turn_at >= TURN) { turn++; turn_at = at; }
    if (!turns) turn = 1;
    following = line_on && (!display_compare || turn & 1);

    /* The timer keeps its own beat meanwhile, or it would start each turn right behind the screen. */
    uint64_t t = now(), step, alarm;
    deadline_after(FRAME_US, 1000, &step);
    step -= t;
    if (following && t - next_vsync < 100 * step) while (next_vsync <= t) next_vsync += step;
    if (next_vsync <= t) next_vsync += step;
    if (next_vsync <= t || next_vsync > t + 2 * step) next_vsync = t + step;
    alarm = next_vsync;
    if (following) deadline_after(LATE_US, 1000, &alarm);
    call_enter(vsync_call, 0, 0, 0, (u32)alarm, (u32)(alarm >> 32), 0, 0, EXACT);
    /* An interrupt just before that put us in the queue, and this has taken us out again. So look at irqs only now:
     * what came until here is done in this round. If it is an extra round for one that was, there is nothing to do. */
    if (following && irqs == seen_irqs) {
        if (at - ran_at < 20 * MS) return;
        fallbacks++;
    }
    ran_at = at;
    void *gate = (void *)FIELD(self, GATE);
    if (!gate) { no_gate++; return; }
    vsyncs++;
    ((int (*)(void *, int (*)(void *, void *, void *, void *, void *), void *, void *, void *, void *))(*(void ***)gate)[0x70 / 4])(
        gate, vsync_gated, 0, 0, 0, 0);
}

void __attribute__((weak)) gpu_prepare(void); /* gpu_client.c, only with build.py --gpu */

int display_start(void *self, void *provider) {
    int started = fb_start(self, provider);
    put(started ? "[shim] display: driver started\n" : "[shim] display: driver failed\n");
    if (started && !vsync_call && (vsync_call = call_allocate(vsync, self))) {
        uint64_t t;
        deadline_after(100, 1000000, &t);
        call_enter(vsync_call, 0, 0, 0, (u32)t, (u32)(t >> 32), 0, 0, EXACT);
        if (mdp) {
            put("[shim] display: MDP's interrupts were "); put_hex(REG(mdp + INTR_ENABLE)); put(", waiting ");
            put_hex(REG(mdp + INTR_STATUS)); put("\n");
            irq_at = turn_at = dgt();
            line_on = 1;
            line_off = 0;
            REG(mdp + INTR_CLEAR) = PRIMARY_VSYNC; /* as Linux: clear, then enable (mdp4_overlay_dsi_video.c, vsync_irq_enable) */
            REG(mdp + INTR_ENABLE) = PRIMARY_VSYNC;
            interrupt_line(MDP_LINE, 1);
        }
    }
    if (started) { speed_report(); speed_up(); if (gpu_prepare) gpu_prepare(); light_start(); touch_start(); }
    return started;
}

int display_start_hardware(void *self, void *provider) {
    (void)provider;
    if (!mdp) {
        uintptr_t at = ml_io_map(MDP_PA, 0xF0000);
        if (REG(at + DMA_P + 4) == (FB_HEIGHT << 16 | FB_WIDTH) && REG(at + 0xE0000) & 1) mdp = at;
        else put("[shim] display: not in the state the bootloader leaves, left alone\n");
        for (u32 i = 0; i < 2; i++)
            if (!(buffers[i] = map_buffer(FB_FIRST + i * FB_BYTES, FB_BYTES))) put("[shim] display: can't map a buffer\n");
        if (display_direct && mdp && buffers[0] && buffers[1]) direct_prepare();
    }
    FIELD(self, 0x998) = FB_WIDTH;
    FIELD(self, 0x99c) = FB_HEIGHT;
    FIELD(self, 0x9bc) = FIELD(self, 0x9c0) = 1; /* power: on, and to stay on */
    FIELD(self, 0x9e4) = 0x42475241;             /* 'BGRA' */
    FIELD(self, 0x9e8) = 1;
    FIELD(self, 0x9ec) = 4;                      /* bytes per pixel */
    FIELD(self, 0x9f4) = FIELD(self, 0xa04) = ROW;
    *((uint8_t *)self + 0xa18) = 1;              /* the main display */
    *((uint8_t *)self + 0xa1a) = 1;
    return 1;
}

/* The start of the original (0x80d39480); the rest waits forever for the iPhone's video memory. */
void display_init_surfaces(void *self) {
    for (u32 i = 0; i < 0x220; i += 4) FIELD(self, 0x88 + i) = 0;
    for (u32 i = 0; i < 0x224; i += 4) FIELD(self, 0x6f0 + i) = 0;
    FIELD(self, 0xa6c) = FIELD(self, 0x138) = 0;
    FIELD(self, 0x128) = FIELD(self, 0x12c) = ~0u;
}

int display_verify_swap(void *self, void *swap) { (void)self; return swap != 0; }
int display_nothing(void *self) { (void)self; return 0; }

static void per(u32 ticks, u32 count) { put_number(count ? ticks / count * 4 / 27 : 0); }

/* From the timer interrupt, so only numbers and the log. */
void display_report(void) {
    if (!vsyncs && !no_gate) return;
    put("[shim] display: "); put_number(swaps);
    put(" swaps, "); put_number(frames);
    put(" shown, last in buffer "); put_number(shown);
    put("; "); put_number(vsyncs);
    put(" vsyncs, "); put_number(late);
    put(" late, "); put_number(underruns);
    put(" underruns, "); put_number(no_gate);
    put(" without gate; copying "); put_number(copy_ticks / 6750);
    put(" ms, longest "); put_number(copy_longest * 4 / 27);
    put(" us; "); put_number(no_surface);
    put(" empty, "); put_number(short_frames);
    put(" short, last bad "); put_hex(bad_page);
    put("\n[shim] vsyncs between swaps:");
    for (u32 i = 0; i < 16; i++) { put(" "); put_number(gaps[i]); gaps[i] = 0; }
    put("\n[shim] screen's vsync: "); put_number(syncs);
    put(" seen, "); put_number(irqs);
    put(" interrupts, "); put_number(strange);
    put(" for nothing, "); put_number(fallbacks);
    put(" times the timer instead; line ");
    if (line_off) { put("OFF, "); put(line_off); }
    else put("on");
    put("\n");
    for (u32 i = 0; i < 2; i++) {
        struct rule r = rules[i];
        if (!r.pictures) continue;
        put(display_direct == 2 ? i ? "[shim] rule direct: " : "[shim] rule copy: " : i ? "[shim] rule vsync: " : "[shim] rule timer: ");
        put_number(r.pictures);
        put(" pictures; us from the address to the screen's vsync "); per(r.wait, r.pictures);
        put(", from there to completed "); per(r.left, r.pictures);
        put(", longest "); put_number(r.left_longest * 4 / 27);
        put(", over 1 ms "); put_number(r.over_1ms);
        put("; "); put_number(r.queued);
        put(" waited in the queue, us each "); per(r.queue_wait, r.queued);
        put("; "); put_number(r.gaps);
        put(" gaps, us each "); per(r.gap, r.gaps);
        put("; "); put_number(r.prepared);
        put(" prepared, us each "); per(r.prepare, r.prepared);
        put(", longest "); put_number(r.prepare_longest * 4 / 27);
        put("; "); put_number(r.underruns);
        put(" underruns\n");
    }
    if (!display_direct) return;
    put("[shim] direct: ");
    if (direct_off) { put("OFF, "); put(direct_off); }
    else put(units_on ? "on" : "waiting for a vsync");
    put("; "); put_number(directs);
    put(" shown, "); put_number(refused);
    put(" refused, last for "); put(refusal);
    put("; "); put_number(left_slots);
    put(" left by copying, "); put_number(faults);
    put(" faults");
    if (faults) {
        put(", first in unit "); put_number(first_fault.unit);
        put(" context "); put_number(first_fault.context);
        put(": FSR "); put_hex(first_fault.status);
        put(" FAR "); put_hex(first_fault.address);
        put(" FSYNR "); put_hex(first_fault.syndrome);
    }
    put("\n");
}
