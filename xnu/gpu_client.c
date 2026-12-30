/* The GPU for programs in iOS: the methods of Apple's PowerVR driver object and of its user client, replaced (build.py,
 * GPU_METHODS). The way in follows 5420Xnu's gpu.c (GPL-3.0), the GPU itself is gpu.c, gpu_run.c and gpu_queue.c.
 *
 * iOS only finds the driver when it is registered: every lookup wants a state bit that only registerService leads to (0x80306356;
 * docs/NOTES.md, "Into iOS"). It is with build.py --gl, which also names our bundle for iOS's OpenGL; without that,
 * user/gputest.c walks through the registry instead.
 *
 * One job runs at a time, because the page table may only change while the GPU is idle. Everything but the interrupts
 * happens under one lock, which is only held for short: nobody waits for the GPU, flushes the processor's cache or asks iOS for
 * memory with it. After each of these the client has to be looked up again, because its program may have gone meanwhile.
 * gpu_client_test.c runs this file without the kernel. */
#include "gpu_abi.h"
#include "gpu_queue.h"

#ifdef GPU_IN_KERNEL
#include <stdarg.h>
#include "storage.h"
#define ml_io_map ((uintptr_t (*)(uintptr_t, u32))0x800c0bf5)
#define lock_new ((void *(*)(void))0x8032969d) /* IOLockAlloc */
#define lock_take ((void (*)(void *))0x800c2ae9)
#define lock_give ((void (*)(void *))0x800c2b79)
#define assert_wait_timeout ((int (*)(volatile void *, int, u32, u32))0x8002bbbd) /* event, how, interval, unit in ns */
#define thread_block ((int (*)(void *))0x8002c8d9)
#define thread_wakeup ((int (*)(volatile void *, int, int))0x8002ca11) /* event, only one, result */
#define current_task ((void *(*)(void))0x8003f97d)
#define memory_at ((void *(*)(u32, u32, u32))0x8035a161)              /* IOMemoryDescriptor::withPhysicalAddress */
#define memory_of ((void *(*)(uint64_t, uint64_t, u32, void *))0x8035a049) /* ::withAddressRange: address, bytes, direction, task */
#define memory_map ((void *(*)(void *, u32))0x8035fc55)
#define map_address ((uintptr_t (*)(void *))0x8035f955)
#define set_property ((int (*)(void *, const char *, const char *))0x8032e299)
#define register_service ((void (*)(void *, u32))0x80333001) /* IOService::registerService: options */
#define terminate ((int (*)(void *, u32))0x803362d9)
#define panic ((void (*)(const char *, ...))0x80020ec1)
#else
#include "gpu_client_fake.h"
#endif
#define BOTH_WAYS 3u
#define FROM_MEMORY 2u /* kIODirectionOut: the device only reads */
#define WRITE_COMBINED 0x400u
#define NOT_INTERRUPTED 0
#define MS 1000000u
/* An IOMemoryDescriptor's methods, by slot (table at 0x803efed0). */
#define METHOD(object, slot, type) ((type)(*(void ***)(object))[slot])
#define release(object) METHOD(object, 5, void (*)(void *))(object)
#define page_at(memory, offset, length) METHOD(memory, 33, u32 (*)(void *, u32, u32 *))(memory, offset, length)
#define hold(memory, ways) METHOD(memory, 35, int (*)(void *, u32))(memory, ways)
#define let_go(memory) METHOD(memory, 36, int (*)(void *, u32))(memory, BOTH_WAYS) /* complete() doesn't look at the direction (0x8035d294, 0x8035d2e4) */

/* IOKit's results. */
#define FAILED ((int)0xe00002bc)
#define NO_MEMORY ((int)0xe00002bd)
#define NO_RESOURCES ((int)0xe00002be)
#define BAD_ARGUMENT ((int)0xe00002c2)
#define UNSUPPORTED ((int)0xe00002c7)
#define NOT_WRITABLE 2 /* KERN_PROTECTION_FAILURE, which prepare() passes on as it is (0x800971d4, 0x8035d1b4) */

#ifndef JOB_LIMIT_MS
#define JOB_LIMIT_MS 2000u
#endif
#define FAULTS 1000u /* in one job; after that the GPU stands still until the reset, or their interrupts would starve iOS */
#define MAPS 512u
#define FLUSH_PAGES 256u /* a program with more memory of its own mapped gets the whole cache flushed; by address that would take longer */
#define RESULTS 64u /* of each program; others can't push them out, however long it waits before it asks */

static struct client {
    void *owner; /* the user client object, or 0, or BETWEEN */
    u32 changed; /* the page table, since the GPU last looked */
    u32 pages;   /* in these: */
    u32 mapped;
    struct map { u32 at, bytes; void *memory; } maps[MAPS];
    struct result { u32 number, problem, wrong; } results[RESULTS]; /* of its last jobs, in turn; number 0: none */
    u32 ended;                                                      /* how many jobs, for the next place in it */
} clients[GPU_CLIENTS];
#define BETWEEN ((void *)1) /* the place is taken, but its program is still coming or already going */

/* The job on the GPU; number 0: none. ended and problem are set by the interrupts. */
static struct { u32 number, started; volatile u32 ended, problem, wrong, faults; } job;
static u32 last_number, loaded; /* loaded: whose page table is in use, and whose job runs if there is one */
static enum { OFF, ON, BROKEN } power;
static void *lock;
static struct { u32 jobs, faults, resets, pages, refused, read_only, mapped, most_mapped, no_place, whole, by_page, by_page_pages, by_page_ticks; volatile u32 interrupts, early, lost, foreign; } counted;
static struct fault faults[UNITS];
static u32 supply_before;

/* ---- the lock, with a record of how long it is held and for what ---- */
enum why { FOR_SUBMIT, FOR_WAIT, FOR_MAP, FOR_UNMAP, FOR_OPEN, FOR_CLOSE, FOR_INFO, FOR_START, WHYS }; /* START: switching on or resetting the GPU */
static struct { u32 times, longest, interrupted, away; } holds[WHYS]; /* DGT's counts; interrupted: the longest one in which another thread ran */
static u32 held_since, held_watch, started;
static void take(void) {
    lock_take(lock);
    held_since = count(DGT_COUNT);
    held_watch = watch_begin();
    started = 0;
}
static void give(enum why why) {
    u32 away = watch_end(held_watch), took = count(DGT_COUNT) - held_since;
    if (started) why = FOR_START;
    holds[why].times++;
    if (!away && took > holds[why].longest) holds[why].longest = took;
    if (away && took > holds[why].interrupted) {
        holds[why].interrupted = took;
        holds[why].away = away;
    }
    lock_give(lock);
}

/* ---- what gpu.c and gpu_run.c want ---- */
#ifdef GPU_IN_KERNEL
static struct { u32 from, bytes; uintptr_t at; } places[] = {
    /* the processor writes the first two past its cache, and the units read them from RAM */
    {GPU_TABLES, GPU_CLIENTS * GPU_TABLE_BYTES, 0}, {GPU_RING, GPU_FENCE + 4096 - GPU_RING, 0},
    {GPU(0), 0x20000, 0}, {0x07C00000, 0x3000, 0}, {0x07CFF000, 0x1000, 0}, {0x07D00000, 0x3000, 0}, {0x07DFF000, 0x1000, 0},
    {MM, 0x1000, 0}, {PLL8_STATUS & ~0xFFFu, 0x1000, 0}, {0x00500000, 0x1000, 0}, {0x02000000, 0x1000, 0},
};
#define PLACES (sizeof places / sizeof *places)

static int map_places(void) {
    for (u32 i = 0; i < PLACES; i++) {
        if (places[i].at) continue;
        if (places[i].from >= GPU_RING) {
            void *memory = memory_at(places[i].from, places[i].bytes, BOTH_WAYS), *map = memory ? memory_map(memory, WRITE_COMBINED) : 0;
            places[i].at = map ? map_address(map) : 0;
        } else places[i].at = ml_io_map(places[i].from, places[i].bytes);
        if (!places[i].at) return 0;
    }
    return 1;
}

uintptr_t gpu_at(u32 physical) {
    for (u32 i = 0; i < PLACES; i++)
        if (physical - places[i].from < places[i].bytes) return places[i].at + (physical - places[i].from);
    stop("an address that isn't mapped");
}

void say(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    static int inside;
    if (!inside) put("[shim] gpu: ");
    for (; *f; f++) {
        char text[2] = {*f, 0};
        inside = *f != '\n';
        if (*f != '%') put(text);
        else if (*++f == 'x') put_hex(va_arg(ap, u32));
        else if (*f == 'u') put_number(va_arg(ap, u32));
        else put(va_arg(ap, const char *));
    }
    va_end(ap);
}
#else
static int map_places(void) { return 1; }
#endif

u32 gpu_supply(void) { return supply_before; }

/* The bare tests end the run when something is wrong. Here stop() goes back to the last attempt(), which then returns 1.
 * Both work in ARM and in Thumb code. */
static u32 way_back[10], attempting;
static int __attribute__((naked, noinline, returns_twice)) attempt(u32 *state) {
    (void)state;
    __asm__("stmia r0!, {r4-r11, lr}\n mov r1, sp\n str r1, [r0]\n movs r0, #0\n bx lr");
}
static void __attribute__((naked, noinline, noreturn)) go_back(u32 *state) {
    (void)state;
    __asm__("ldmia r0!, {r4-r11, lr}\n ldr r1, [r0]\n mov sp, r1\n movs r0, #1\n bx lr");
}
void __attribute__((noreturn)) stop(const char *why) {
    say("STOPPED: %s\n", why);
    if (!attempting) panic("gpu: %s", why); /* a mistake in here */
    go_back(way_back);
}

/* ---- interrupts ---- */
#define GICD 0x02000000u
static void line(u32 id, int on) {
    u32 bit = 1u << id % 32, word = GICD + 0x400 + id / 4 * 4, shift = id % 4 * 8, config = GICD + 0xC00 + id / 16 * 4;
    REG(GICD + 0x180 + id / 32 * 4) = bit;
    __asm__ volatile("dsb");
    if (!on) return;
    REG(word) = (REG(word) & ~(0xFFu << shift)) | 0x80u << shift;                         /* priority */
    REG(word + 0x400) = (REG(word + 0x400) & ~(0xFFu << shift)) | 1u << shift;            /* to the first processor */
    REG(config) &= ~(2u << id % 16 * 2);                                                  /* on as long as the source is */
    REG(GICD + 0x280 + id / 32 * 4) = bit;
    REG(GICD + 0x100 + id / 32 * 4) = bit;
    __asm__ volatile("dsb");
}

static void lines(int on) {
    line(GPU_LINE, on);
    line(FAULT_LINE(0), on);
    line(FAULT_LINE(1), on);
}

/* From iack() in shim.c, before the controller hears that we are done. Returns 1 if the interrupt was one of ours. */
int gpu_irq(u32 id) {
    if (id == GPU_LINE) {
        u32 status = gpu_interrupt();
        if (status & INT_FLUSHED) {
            counted.interrupts++;
            if (!job.number || REG(GPU_FENCE) != job.number) counted.early++;
            else job.ended = 1;
        }
        if (status & INT_ERRORS) job.problem |= GPU_ERROR;
        if (!status) counted.foreign++;
    } else if (id == FAULT_LINE(0) || id == FAULT_LINE(1)) {
        struct fault *fault = &faults[id == FAULT_LINE(1)];
        if (protection_interrupt(id == FAULT_LINE(1), fault)) {
            counted.faults++;
            if (!(job.problem & GPU_WRONG_ADDRESS)) job.wrong = fault->far;
            job.problem |= GPU_WRONG_ADDRESS;
            if (++job.faults == FAULTS) lines(0);
        } else counted.foreign++;
    } else return 0;
    if (job.ended) thread_wakeup(&job, 0, 0);
    return 1;
}

/* ---- on, and out of a hang ---- */
static void switch_on(void) { /* the steps of gpu_queue_test.c */
    if (!map_places()) stop("no room for the mappings"); /* the cache was flushed before: nothing old in it may land on the tables */
    gpu_on();
    set(AHB_EN, 1u << 6); /* imem_p, which Linux calls mem_iface_clk */
    clear(RESET_AHB, 1u << 8);
    core_clock(&fast);
    protection_clock();
    for (u32 unit = 0; unit < UNITS; unit++) protection_check(unit);
    if (failures) stop("the memory protection doesn't answer, so the GPU gets no memory");
    REG(GPU_FENCE) = 0;
    for (u32 i = 0; i < 8; i++) ring_pages[i] = GPU_RING + i * 4096;
    fence_cpu = fence_gpu = GPU_FENCE;
    table_clear(0);
    protection_on(table_of(0));
    loaded = 0;
    for (u32 unit = 0; unit < UNITS; unit++) { /* the ring is there, the window isn't */
        u32 ring = where(unit, 0, GPU_RING), hole = where(unit, 0, GPU_WINDOW);
        REG(CTX(unit, 0, FSR)) = REG(CTX(unit, 0, FSR));
        if ((ring & 1) || (ring & 0xFFFFF000) != GPU_RING || !(hole & 1)) stop("the page table isn't followed");
    }
}

/* Switches the GPU on, or resets it when it is stuck. With the interrupts off, because gpu_start looks for itself. */
static void start(int again) {
    started = 1;
    failures = 0;
    attempting = 1;
    if (attempt(way_back)) {
        attempting = 0;
        power = BROKEN;
        return;
    }
    if (again) {
        lines(0);
        gpu_halt();
        for (u32 unit = 0; unit < UNITS; unit++) protection_interrupt(unit, &faults[unit]); /* lets go of an access that is held */
    } else switch_on();
    gpu_start(GPU_RING);
    REG(GPU(INT_CLEAR)) = ~0u;
    lines(1);
    attempting = 0;
    power = ON;
}

/* ---- the processor's cache; without the lock ----
 * The GPU doesn't see what is in the processor's cache, so a program's own memory is cleaned out of it before a job (what the program
 * wrote) and after it (or the program reads what was there before). Only pages of iOS's RAM; the pieces of GPU memory aren't cached.
 * Without the lock the program's maps can change meanwhile. That does no harm: every page that is still in the table and in iOS's RAM can be
 * flushed at any time, whoever it belongs to now. */
static int in_ram(u32 page) { return !(page & 4095) && page >= PHYS && page - PHYS <= MEMSIZE - 4096; }

static void flush_for(struct client *c) {
    if (!c->pages) return;
    if (c->pages > FLUSH_PAGES) {
        counted.whole++;
        flush_whole_cache();
        return;
    }
    u32 from = count(DGT_COUNT), pages = 0;
    for (u32 i = 0; i < MAPS; i++) {
        const volatile struct map *m = &c->maps[i];
        if (!m->memory) continue;
        for (u32 at = m->at, end = at + m->bytes; at < end; at += 4096) {
            u32 page = table_page((u32)(c - clients), at);
            if (!page || !in_ram(page)) continue;
            flush_page(page);
            pages++;
        }
    }
    counted.by_page++;
    counted.by_page_pages += pages;
    counted.by_page_ticks += count(DGT_COUNT) - from;
}

static void give_back(void *memory, u32 bytes, int flushed) { /* to iOS; the GPU can't reach it any more */
    if (!flushed && bytes > FLUSH_PAGES * 4096) flush_whole_cache();
    else for (u32 i = 0; !flushed && i < bytes; i += 4096) {
        u32 length = 0, page = page_at(memory, i, &length);
        if (in_ram(page)) flush_page(page);
    }
    let_go(memory);
    release(memory);
}

/* ---- jobs; with the lock held, except for submit and wait_for_job ---- */
static u32 running_ms(void) { return (count(DGT_COUNT) - job.started) / 6750; }

static void nap(u32 ms, enum why why) { /* until the interrupt, at most so long; gives the lock, and the caller takes it again */
    assert_wait_timeout(&job, NOT_INTERRUPTED, ms, MS);
    if (job.ended) thread_wakeup(&job, 0, 0); /* it came before we were waiting */
    give(why);
    thread_block(0);
}

static int job_over(void) { /* looks once; resets the GPU when the job's time is up */
    if (!job.ended && running_ms() >= JOB_LIMIT_MS) {
        if (REG(GPU_FENCE) == job.number) counted.lost++; /* it did end, but its interrupt never came */
        else {
            job.problem |= GPU_STUCK;
            if (counted.resets++ < 10) {
                say("job %u is stuck, reset\n", job.number);
                show_state();
            }
            start(1);
        }
        job.ended = 1;
    }
    if (!job.ended) return 0;
    struct client *c = &clients[loaded]; /* it keeps its place until its last job has ended */
    c->results[c->ended++ % RESULTS] = (struct result){job.number, job.problem, job.wrong};
    job.number = 0;
    return 1;
}

#define ANY ~0u
static void wait_idle(u32 id, enum why why) { /* until no job of this client runs. The lock is given meanwhile, so look at everything again */
    while (job.number && (id == ANY || loaded == id) && !job_over()) {
        u32 ms = running_ms();
        nap(ms < JOB_LIMIT_MS ? JOB_LIMIT_MS - ms : 1, why);
        take();
    }
}

static struct client *client_of(void *object) {
    for (u32 i = 0; i < GPU_CLIENTS; i++)
        if (clients[i].owner == object) return &clients[i];
    return 0;
}

static const struct result *result_of(const struct client *c, u32 number) {
    for (u32 i = 0; c && number && i < RESULTS; i++)
        if (c->results[i].number == number) return &c->results[i];
    return 0;
}

static int submit(void *object, const struct gpu_list *lists, u32 n, u32 *number) { /* one job, the lists in turn */
    for (u32 i = 0; i < n; i++)
        if (!lists[i].words || lists[i].words > 0xFFFFF || lists[i].address & 3) return BAD_ARGUMENT;
    struct client *c = client_of(object);
    if (!c) return FAILED;
    flush_for(c); /* what the program wrote may still be in the cache */
    take();
    wait_idle(ANY, FOR_SUBMIT);
    if (c->owner != object || power != ON) {
        give(FOR_SUBMIT);
        return FAILED;
    }
    u32 id = (u32)(c - clients);
    if (loaded != id || c->changed) table_use(id);
    loaded = id;
    c->changed = 0;
    if (!++last_number) last_number = 1;
    job.started = count(DGT_COUNT);
    job.ended = job.problem = job.wrong = job.faults = 0;
    job.number = *number = last_number;
    counted.jobs++;
    put_invalidate(); /* the program may have changed what the GPU read before, or it was another program's */
    for (u32 i = 0; i < n; i++) { /* at most 3 * GPU_LISTS words, and the ring has room for 8192 */
        put_word(PKT3(CP_INDIRECT_BUFFER, 2)); put_word(lists[i].address); put_word(lists[i].words);
    }
    put_flush(last_number);
    go();
    give(FOR_SUBMIT);
    return 0;
}

static int wait_for_job(void *object, u32 number, u32 ms, u32 *problem, u32 *wrong) {
    u32 start_at = count(DGT_COUNT);
    for (;;) {
        take();
        struct client *c = client_of(object);
        if (job.number == number && number && c && loaded == (u32)(c - clients) && !job_over()) {
            u32 waited = (count(DGT_COUNT) - start_at) / 6750, left = JOB_LIMIT_MS - running_ms();
            if (waited < ms) {
                if (left > JOB_LIMIT_MS) left = 1; /* its time ran out just now */
                nap(left < ms - waited ? left : ms - waited, FOR_WAIT);
                continue;
            }
            *problem = GPU_BUSY;
            *wrong = 0;
            give(FOR_WAIT);
            return 0;
        }
        const struct result *known = result_of(c, number);
        *problem = known ? known->problem : 0;
        *wrong = known ? known->wrong : 0;
        int over = number && job.number != number && last_number - number < 1u << 31; /* also if its result is forgotten */
        give(FOR_WAIT);
        if (c && over) flush_for(c); /* so that the program reads what the GPU wrote; before it hears that the job is over */
        return known ? 0 : BAD_ARGUMENT;
    }
}

/* ---- a program's memory ---- */
static u32 room_for(struct client *c, u32 bytes) { /* the first gap in the window, or 0 */
    u32 at = GPU_WINDOW, before;
    do { /* again until none is in the way. They are mostly in order, so that is twice or so */
        before = at;
        for (u32 i = 0; i < MAPS; i++)
            if (c->maps[i].memory && at < c->maps[i].at + c->maps[i].bytes && c->maps[i].at < at + bytes) at = c->maps[i].at + c->maps[i].bytes;
    } while (at != before);
    return at - GPU_WINDOW <= GPU_WINDOW_BYTES - bytes ? at : 0;
}

static void remove_pages(struct client *c, u32 at, u32 bytes) {
    for (u32 i = 0; i < bytes; i += 4096) table_set((u32)(c - clients), at + i, 0);
    c->changed = 1;
}

static int enter_pages(struct client *c, void *memory, u32 size, u32 how, u32 *at) { /* with the lock. how: READ_ONLY or 0 */
    u32 n = 0;
    while (n < MAPS && c->maps[n].memory) n++;
    if (n == MAPS || !(*at = room_for(c, size))) {
        counted.no_place++;
        return NO_RESOURCES;
    }
    for (u32 i = 0; i < size; i += 4096) {
        u32 length = 0, page = page_at(memory, i, &length);
        if (length < 4096 || !in_ram(page)) {
            say("page %x + %x of a program's memory isn't in iOS's RAM\n", page, length);
            remove_pages(c, *at, i);
            return FAILED;
        }
        table_set((u32)(c - clients), *at + i, page | how);
    }
    c->maps[n] = (struct map){*at, size, memory};
    c->pages += size / 4096;
    c->changed = 1;
    counted.mapped++;
    if (++c->mapped > counted.most_mapped) counted.most_mapped = c->mapped;
    counted.pages += size / 4096;
    return 0;
}

static int map(void *object, uint64_t address, uint64_t bytes, u32 *at) {
    if (!bytes || bytes > GPU_WINDOW_BYTES || (address | bytes) & 4095 || address >> 32) return BAD_ARGUMENT;
    /* What the program can't write, the GPU mustn't either: the pages may be a file's. iOS refuses to hold them for writing, and
     * IOSurface maps a surface like that if its maker couldn't write the memory it is made of (0x80613c76, 0x806154da). */
    u32 ways = BOTH_WAYS;
    void *memory;
    int failed;
    for (;;) {
        if (!(memory = memory_of(address, bytes, ways, current_task()))) return NO_MEMORY;
        failed = hold(memory, ways); /* brings the pages in, perhaps from storage, and keeps them where they are */
        if (!failed) break;
        release(memory);
        if (failed != NOT_WRITABLE || ways == FROM_MEMORY) {
            take();
            u32 told = counted.refused++;
            give(FOR_MAP);
            if (told < 10) say("iOS doesn't hold %x + %x of a program: %x\n", (u32)address, (u32)bytes, (u32)failed);
            return failed;
        }
        ways = FROM_MEMORY;
    }
    take();
    struct client *c = client_of(object);
    failed = c ? enter_pages(c, memory, (u32)bytes, ways == FROM_MEMORY ? READ_ONLY : 0, at) : FAILED;
    if (!failed && ways == FROM_MEMORY) counted.read_only++;
    give(FOR_MAP);
    if (failed) { /* the GPU never saw it */
        let_go(memory);
        release(memory);
    }
    return failed;
}

/* The units must forget the pages before iOS gets them back. The GPU is idle, or runs another client's job; then its table was put in
 * place after this one, and that made the units forget too. */
static void forget_pages(struct client *c) {
    u32 id = (u32)(c - clients);
    if (loaded != id || power != ON) return;
    table_use(id);
    c->changed = 0;
}

static int unmap(void *object, u32 at) {
    struct map found = {0, 0, 0};
    take();
    struct client *c = client_of(object);
    if (c) wait_idle((u32)(c - clients), FOR_UNMAP);
    if (c && c->owner == object)
        for (u32 i = 0; i < MAPS && !found.memory; i++)
            if (c->maps[i].memory && c->maps[i].at == at) {
                found = c->maps[i];
                remove_pages(c, found.at, found.bytes);
                forget_pages(c);
                c->maps[i].memory = 0;
                c->pages -= found.bytes / 4096;
                c->mapped--;
                counted.mapped--;
                counted.pages -= found.bytes / 4096;
            }
    give(FOR_UNMAP);
    if (!found.memory) return BAD_ARGUMENT;
    give_back(found.memory, found.bytes, 0);
    return 0;
}

/* ---- coming and going ---- */
static int open_client(void *object) {
    if (power == OFF) flush_whole_cache(); /* for switch_on */
    take();
    if (power == OFF) start(0);
    u32 id = 0;
    while (id < GPU_CLIENTS && clients[id].owner) id++;
    if (power != ON || id == GPU_CLIENTS) {
        give(FOR_OPEN);
        return 0;
    }
    clients[id].owner = BETWEEN; /* its last job has ended: close_client waited for it */
    for (u32 i = 0; i < RESULTS; i++) clients[id].results[i].number = 0; /* the program's before */
    give(FOR_OPEN);
    table_clear(id);
    u32 slice = GPU_SLICES + id * GPU_SLICE_BYTES;
    for (u32 i = 0; i < GPU_SLICE_BYTES; i += 4096) table_set(id, slice + i, slice + i);
    take();
    clients[id].changed = 1;
    clients[id].owner = object;
    give(FOR_OPEN);
    return 1;
}

static void close_client(void *object) { /* also after the program has died */
    take();
    struct client *c = client_of(object);
    if (!c) {
        give(FOR_CLOSE);
        return;
    }
    c->owner = BETWEEN; /* no more jobs and maps from here on, and nobody else gets the place yet */
    wait_idle((u32)(c - clients), FOR_CLOSE);
    give(FOR_CLOSE);
    u32 pages = c->pages, everything = pages > FLUSH_PAGES;
    for (u32 i = 0; i < MAPS; i++)
        if (c->maps[i].memory) remove_pages(c, c->maps[i].at, c->maps[i].bytes);
    take();
    forget_pages(c);
    give(FOR_CLOSE);
    if (everything) flush_whole_cache();
    for (u32 i = 0; i < MAPS; i++)
        if (c->maps[i].memory) {
            give_back(c->maps[i].memory, c->maps[i].bytes, everything);
            c->maps[i].memory = 0;
        }
    take();
    counted.pages -= pages;
    counted.mapped -= c->mapped;
    c->pages = c->mapped = 0;
    c->owner = 0;
    give(FOR_CLOSE);
}

/* ---- the methods of Apple's objects ---- */
u32 gpu_for_ios; /* build.py --gl sets it */
void __attribute__((weak)) battery_parent_is(void *service); /* battery.c; not in the tests without iOS */
int gpu_driver_start(void *self, void *provider) {
    (void)provider;
    if (battery_parent_is) battery_parent_is(self);
    if (!lock) lock = lock_new();
    set_property(self, "IOUserClientClass", "IMGSGXSharedUserClient");
    say("driver there, %s\n", gpu_for_ios ? "for iOS too" : "not registered");
    if (lock && gpu_for_ios) register_service(self, 0);
    return lock != 0;
}

int gpu_client_start(void *self, void *provider) {
    (void)provider;
    return open_client(self);
}

int gpu_client_close(void *self) {
    close_client(self);
    terminate(self, 0);
    return 0;
}

void gpu_client_stop(void *self, void *provider) { (void)provider; close_client(self); }

int gpu_client_memory(void *self, u32 type, u32 *options, void **memory) {
    (void)options;
    struct client *c = client_of(self);
    if (!c || type != GPU_MEMORY) return UNSUPPORTED;
    *memory = memory_at(GPU_SLICES + (u32)(c - clients) * GPU_SLICE_BYTES, GPU_SLICE_BYTES, BOTH_WAYS);
    return *memory ? 0 : NO_MEMORY;
}

struct arguments { /* IOExternalMethodArguments; the kernel's own reading of it: 0x80370fd8 */
    u32 version, selector, port;
    void *reference;
    u32 references;
    const uint64_t *in;
    u32 ins;
    const void *data_in;
    u32 data_ins;
    void *memory_in;
    uint64_t *out;
    u32 outs;
};

int gpu_client_method(void *self, u32 call, struct arguments *a) {
    static const struct { u32 in, out; } wanted[GPU_CALLS] = {{0, INFO_COUNT}, {2, 1}, {2, 2}, {2, 1}, {1, 0}, {0, 1}};
    if (call >= GPU_CALLS || a->ins != wanted[call].in || a->outs < wanted[call].out) return BAD_ARGUMENT;
    u32 out[2] = {0, 0}, lists = a->data_ins / sizeof(struct gpu_list);
    int result = 0;
    /* The kernel has copied the table, so the program can't change it any more. A bigger one would come in memory_in. */
    if (call == GPU_SUBMIT_LISTS && (!a->data_in || !lists || lists > GPU_LISTS || a->data_ins % sizeof(struct gpu_list))) return BAD_ARGUMENT;
    if (call == GPU_WAIT) {
        result = wait_for_job(self, (u32)a->in[0], (u32)a->in[1], &out[0], &out[1]);
        a->out[0] = out[0];
        a->out[1] = out[1];
        a->outs = 2;
        return result;
    }
    if (call == GPU_SUBMIT) result = submit(self, &(struct gpu_list){(u32)a->in[0], (u32)a->in[1]}, 1, &out[0]);
    else if (call == GPU_SUBMIT_LISTS) result = submit(self, a->data_in, lists, &out[0]);
    else if (call == GPU_MAP) result = map(self, a->in[0], a->in[1], &out[0]);
    else if (call == GPU_UNMAP) result = a->in[0] >> 32 ? BAD_ARGUMENT : unmap(self, (u32)a->in[0]);
    else { /* GPU_INFO */
        take();
        struct client *c = client_of(self);
        u32 programs = 0;
        for (u32 i = 0; i < GPU_CLIENTS; i++) programs += clients[i].owner != 0;
        const u32 info[INFO_COUNT] = {
            [INFO_VERSION] = GPU_VERSION, [INFO_SLICE] = c ? GPU_SLICES + (u32)(c - clients) * GPU_SLICE_BYTES : 0,
            [INFO_SLICE_BYTES] = GPU_SLICE_BYTES, [INFO_PROGRAMS] = programs, [INFO_PAGES_HELD] = counted.pages,
            [INFO_JOBS] = counted.jobs, [INFO_INTERRUPTS] = counted.interrupts, [INFO_FAULTS] = counted.faults,
            [INFO_RESETS] = counted.resets, [INFO_EARLY] = counted.early, [INFO_LOST] = counted.lost};
        for (u32 i = 0; c && i < INFO_COUNT; i++) a->out[i] = info[i];
        give(FOR_INFO);
        if (!c) result = FAILED;
    }
    a->outs = wanted[call].out;
    if (a->outs == 1) a->out[0] = out[0];
    return result;
}

/* From display_start, before the touch thread uses the power chip. */
void gpu_prepare(void) {
    if (map_places()) supply_before = supply_read();
    say("supply S3 %x\n", supply_before);
}

/* From the timer interrupt, so only numbers and the log. */
void gpu_report(void) {
    if (power == OFF) return;
    say("%s, %u jobs, %u interrupts, %u early, %u lost, %u for nothing, %u faults, %u resets, %u pages held, %u refused\n",
        power == ON ? "on" : "BROKEN", counted.jobs, counted.interrupts, counted.early, counted.lost, counted.foreign, counted.faults,
        counted.resets, counted.pages, counted.refused);
    say("memory of programs: %u pieces mapped, at most %u by one program (%u can be), %u found no place; %u so far only to read\n", counted.mapped, counted.most_mapped, MAPS,
        counted.no_place, counted.read_only);
    static const char *const names[WHYS] = {"submit", "wait", "map", "unmap", "open", "close", "info", "GPU on or reset"};
    say("lock, times and longest us (with another thread running meanwhile: us, about ms of it without the processor):");
    for (u32 i = 0; i < WHYS; i++)
        say(" %s %u %u (%u, %u)%s", names[i], holds[i].times, holds[i].longest * 4 / 27, holds[i].interrupted * 4 / 27, holds[i].away, i < WHYS - 1 ? "," : "\n");
    say("flushed for jobs: by address %u times, %u pages, %u us; the whole cache %u times\n", counted.by_page, counted.by_page_pages,
        counted.by_page_ticks / 27 * 4, counted.whole);
}
