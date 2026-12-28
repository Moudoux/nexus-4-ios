/* gpu_client.c without the kernel: programs that come and go, share the GPU, use wrong addresses, get stuck and die.
 * The kernel's functions are stand-ins, so this tests our own logic, not whether the kernel does what we think. It also
 * runs on the phone, but was written for the emulator (probe/emulate.py). */
#include "gpu_abi.h"
#include "gpu_client_fake.h"
#include "gpu_queue.h"
#include "ramlog.h"

struct arguments {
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
int gpu_driver_start(void *self, void *provider);
int gpu_client_start(void *self, void *provider);
int gpu_client_close(void *self);
void gpu_client_stop(void *self, void *provider);
int gpu_client_memory(void *self, u32 type, u32 *options, void **memory);
int gpu_client_method(void *self, u32 call, struct arguments *a);
void gpu_prepare(void);
void gpu_report(void);
int gpu_irq(u32 id);
void flush_all(void);

#define GICD 0x02000000u
#define GICC 0x02002000u

static void need(int good, const char *what) {
    if (good) return;
    say("wrong: %s\n", what);
    say("GPU CLIENT TEST RESULT: FAILED\n");
    reset();
}

/* ---- the kernel ---- */
static u32 locked, waiting, woken, wait_ms, flushes, page_flushes, irqs;
static void (*meanwhile)(void); /* what another thread does once this one waits for the GPU */
void *lock_new(void) { return &locked; }
void lock_take(void *lock) { need(lock == &locked && !locked, "the lock was already taken: a deadlock"); locked = 1; }
void lock_give(void *lock) { need(lock == &locked && locked, "the lock wasn't taken"); locked = 0; }
int assert_wait_timeout(volatile void *event, int how, u32 interval, u32 unit) {
    (void)event; (void)how;
    need(!waiting && unit == 1000000, "waiting twice");
    waiting = 1;
    woken = 0;
    wait_ms = interval;
    return 0;
}
int thread_wakeup(volatile void *event, int only_one, int result) { (void)event; (void)only_one; (void)result; woken = 1; return 0; }
int thread_block(void *next) {
    (void)next;
    need(waiting, "sleeping without a reason to wake up");
    need(!locked, "waiting for the GPU with the lock");
    if (meanwhile) {
        void (*other)(void) = meanwhile;
        u32 ms = wait_ms, was = woken;
        meanwhile = 0;
        waiting = 0;
        other();
        waiting = 1;
        wait_ms = ms;
        woken |= was;
    }
    for (u32 i = 0; !woken && i < wait_ms * 10; i++) wait_us(100);
    waiting = 0;
    watchdog_pet();
    return !woken;
}
void *current_task(void) { return &locked; }
int set_property(void *object, const char *name, const char *value) { (void)object; say("property %s = %s\n", name, value); return 1; }
void register_service(void *object, u32 options) { (void)object; (void)options; panic("registered without --gl\n"); }
int terminate(void *object, u32 options) { (void)options; gpu_client_stop(object, 0); return 1; }
void panic(const char *f, ...) { say("panic: %s\n", f); reset(); }

/* A program's memory: any address has a page, scattered over 4 MB of iOS's RAM. Addresses 4 MB apart have the same one. */
#define POOL 0xB0400000u
#define PAGES 1024u
#define REFUSED 0x0BAD0000u
#define UNWRITABLE 0x00B00000u /* 1 MB that the program can only read */
#define ELSEWHERE 0x0E15E000u /* "memory" that isn't iOS's RAM */
static u32 page_for(u32 address) { return POOL + ((address >> 12) * 389 + 17) % PAGES * 4096; }
static uint8_t clean[PAGES]; /* flushed since the program or the GPU wrote there. The caches are off here, so this only counts */
void flush_whole_cache(void) {
    need(!locked, "flushing everything with the lock");
    flushes++;
    for (u32 i = 0; i < PAGES; i++) clean[i] = 1;
}
void flush_page(u32 page) {
    need(!locked, "flushing with the lock");
    need(!(page & 4095) && page >= POOL && page - POOL < PAGES * 4096, "flushing a page that no program has");
    page_flushes++;
    clean[(page - POOL) / 4096] = 1;
}
static void written(u32 address, u32 pages) { for (u32 i = 0; i < pages; i++) clean[(page_for(address + i * 4096) - POOL) / 4096] = 0; }
static int all_clean(u32 address, u32 pages) {
    for (u32 i = 0; i < pages; i++) if (!clean[(page_for(address + i * 4096) - POOL) / 4096]) return 0;
    return 1;
}
static u32 *word_at(u32 address) { return (u32 *)(page_for(address) + (address & 4095)); }
static struct memory { void **methods; u32 used, address, bytes, held, direction; } memories[64];
static u32 alive;
static void memory_release(void *m) { need(!((struct memory *)m)->held, "pages let go without complete()"); ((struct memory *)m)->used = 0; alive--; }
static u32 memory_page(void *o, u32 offset, u32 *length) {
    struct memory *m = o;
    need(m->held && offset < m->bytes, "a page asked for that isn't held");
    *length = 4096 - (offset & 4095);
    return m->address == ELSEWHERE && offset ? 0x90000000 : page_for(m->address + offset);
}
static int memory_hold(void *o, u32 direction) { struct memory *m = o; need(!locked, "asking iOS for pages with the lock"); if (m->address == REFUSED) return -1;
    need(direction == m->direction, "prepare()'s direction");
    if (direction != 2 && m->address - UNWRITABLE < 0x100000) return 2; /* KERN_PROTECTION_FAILURE */
    m->held++; return 0; }
static int memory_let_go(void *o, u32 direction) { (void)direction; struct memory *m = o; need(m->held == 1 && !locked, "complete() without prepare(), or with the lock");
    need(m->address == ELSEWHERE || all_clean(m->address, m->bytes / 4096), "pages given back before the flush"); m->held--; return 0; }
static void *memory_methods[40];
static void *memory_new(u32 address, u32 bytes) {
    u32 i = 0;
    while (i < 64 && memories[i].used) i++;
    need(i < 64, "too many memory descriptors");
    memory_methods[5] = (void *)memory_release;
    memory_methods[33] = (void *)memory_page;
    memory_methods[35] = (void *)memory_hold;
    memory_methods[36] = (void *)memory_let_go;
    memories[i] = (struct memory){memory_methods, 1, address, bytes, 0, 3};
    alive++;
    return &memories[i];
}
void *memory_at(u32 physical, u32 bytes, u32 direction) { (void)direction; return memory_new(physical, bytes); }
void *memory_of(uint64_t address, uint64_t bytes, u32 direction, void *task) {
    need((direction == 3 || direction == 2) && task == &locked, "withAddressRange");
    struct memory *m = memory_new((u32)address, (u32)bytes);
    m->direction = direction;
    return m;
}

static void on_irq(void) { /* iack() in shim.c */
    u32 ack = REG(GICC + 0x0C), id = ack & 0x3ff;
    if (id >= 1020) return;
    if (!gpu_irq(id)) REG(GICD + 0x180 + id / 32 * 4) = 1u << id % 32;
    REG(GICC + 0x10) = ack;
    __asm__ volatile("dsb");
    irqs++;
}

/* ---- programs ---- */
struct program { u32 slice, seed; } programs[GPU_CLIENTS + 1];

static int call(struct program *p, u32 number, u32 ins, u32 a, u32 b, uint64_t *out) {
    uint64_t in[2] = {a, b};
    struct arguments arguments = {.in = in, .ins = ins, .out = out, .outs = 16};
    int result = gpu_client_method(p, number, &arguments);
    need(!locked, "a call left the lock taken");
    return result;
}
static u32 info(struct program *p, u32 what) {
    uint64_t out[16];
    need(!call(p, GPU_INFO, 0, 0, 0, out), "info");
    return (u32)out[what];
}
static void enter(struct program *p) {
    need(gpu_client_start(p, 0), "a program can't come in");
    p->slice = info(p, INFO_SLICE);
    void *memory = 0;
    need(!gpu_client_memory(p, GPU_MEMORY, 0, &memory) && ((struct memory *)memory)->address == p->slice, "the piece of memory");
    memory_release(memory);
    need(gpu_client_memory(p, 1, 0, &memory) != 0, "memory of a type that doesn't exist");
}
static u32 map(struct program *p, u32 address, u32 bytes) {
    uint64_t out[16];
    need(!call(p, GPU_MAP, 2, address, bytes, out), "map");
    return (u32)out[0];
}
static u32 submit(struct program *p, u32 words) {
    uint64_t out[16];
    need(!call(p, GPU_SUBMIT, 2, p->slice, words, out), "submit");
    return (u32)out[0];
}
static u32 wrong_address;
static u32 wait(struct program *p, u32 number, u32 ms) {
    uint64_t out[16];
    need(!call(p, GPU_WAIT, 2, number, ms, out), "wait");
    wrong_address = (u32)out[1];
    return (u32)out[0];
}
static struct gpu_list table[GPU_LISTS + 1];
static int submit_table(struct program *p, u32 bytes, u32 *number) {
    uint64_t out[16];
    struct arguments arguments = {.data_in = table, .data_ins = bytes, .out = out, .outs = 1};
    int result = gpu_client_method(p, GPU_SUBMIT_LISTS, &arguments);
    need(!locked, "a call left the lock taken");
    *number = (u32)out[0];
    return result;
}
static u32 list_write(struct program *p, u32 at, u32 address, u32 value) {
    u32 *list = (u32 *)p->slice;
    list[at] = PKT3(CP_MEM_WRITE, 2);
    list[at + 1] = address;
    list[at + 2] = value;
    return at + 3;
}
static u32 list_wait(struct program *p, u32 at, u32 address, u32 value) {
    const u32 words[] = {PKT3(CP_WAIT_REG_MEM, 5), 0x13, address, value, ~0u, 1};
    for (u32 i = 0; i < 6; i++) ((u32 *)p->slice)[at + i] = words[i];
    return at + 6;
}

/* Numbers into the program's own memory (8 pages) and into its piece. */
static u32 value(struct program *p, u32 i) { return (p->seed * 97 + i + 1) * 0x9e3779b1u; }
static u32 work(struct program *p, u32 gpu, u32 address) {
    u32 at = 0;
    written(address, 8);
    p->seed++;
    for (u32 i = 0; i < 32; i++) at = list_write(p, at, gpu + i % 8 * 4096 + i * 100, value(p, i));
    for (u32 i = 32; i < 40; i++) at = list_write(p, at, p->slice + 0x100000 * (i - 31) + i * 4, value(p, i));
    at = submit(p, at);
    need(all_clean(address, 8), "what the program wrote isn't flushed before the job");
    written(address, 8); /* now by the GPU */
    return at;
}
static void look(struct program *p, u32 address, const char *what) {
    need(all_clean(address, 8), "what the GPU wrote isn't flushed after the job");
    for (u32 i = 0; i < 32; i++) need(*word_at(address + i % 8 * 4096 + i * 100) == value(p, i), what);
    for (u32 i = 32; i < 40; i++) need(REG(p->slice + 0x100000 * (i - 31) + i * 4) == value(p, i), what);
}

/* ---- two threads: the second one runs while the first one waits for the GPU ---- */
static struct program *const one = &programs[0], *const two = &programs[1], *const third_program = &programs[2];
static u32 at_one, at_two, done_meanwhile, spare;
static void open_gate(void) { REG(two->slice + 0x2000) = 1; } /* the job that everybody waits for may end */
static u32 closed_gate(struct program *p) { /* a job that lasts until open_gate */
    REG(two->slice + 0x2000) = 0;
    uint64_t out[16]; /* its list lies where work() doesn't write */
    u32 end = list_wait(p, 0x1000, p->slice + 0x2000, 1);
    need(!call(p, GPU_SUBMIT, 2, p->slice + 0x4000, end - 0x1000, out), "submit");
    return (u32)out[0];
}
static void other_unmaps(void) {
    uint64_t out[16];
    need(!call(one, GPU_UNMAP, 1, spare, 0, out), "unmapping while another program's job runs");
    done_meanwhile++;
    open_gate();
}
static void other_submits(void) {
    open_gate();
    need(!wait(one, work(one, at_one, 0x00500000), 1000), "the job that got in between");
    look(one, 0x00500000, "its numbers");
    done_meanwhile++;
}
static void other_closes_two(void) {
    open_gate();
    gpu_client_close(two);
    done_meanwhile++;
}
static u32 unmapped_meanwhile;
static void other_unmaps_same(void) {
    uint64_t out[16];
    open_gate();
    unmapped_meanwhile = !call(two, GPU_UNMAP, 1, spare, 0, out);
    done_meanwhile++;
}
static void other_during_close(void) {
    uint64_t out[16];
    need(call(two, GPU_SUBMIT, 2, two->slice, 6, out) && call(two, GPU_MAP, 2, 0x00700000, 4096, out), "a program that is going can't do any more");
    enter(third_program);
    need(third_program->slice != two->slice, "a place is given away before its program is gone");
    open_gate();
    done_meanwhile++;
}

static void passed(const char *what) { say("%s: OK\n", what); watchdog_pet(); }

void probe_main(void) {
    REG(RESTART_REASON) = REASON_BOOTLOADER;
    watchdog_start(20);
    reset_not_off();
    ramlog_init((void *)log_address(find_tags()));
    say("GPU CLIENT TEST START\n");
    screen_init();
    need(timer_init(), "the timer doesn't count");
    flush_all();
    irq_handler = on_irq;
    __asm__ volatile("cpsie i\n isb");

    struct program *a = &programs[0], *b = &programs[1], *c = &programs[2];
    uint64_t out[16];
    u32 resets;
    gpu_prepare();
    need(gpu_driver_start(&programs, 0), "the driver's start");
    enter(a);
    need(info(a, INFO_VERSION) == GPU_VERSION && info(a, INFO_PROGRAMS) == 1, "info");
    u32 at_a = map(a, 0x00500000, 0x8000);
    need(at_a == GPU_WINDOW && info(a, INFO_PAGES_HELD) == 8, "the first place in the window");
    need(!wait(a, work(a, at_a, 0x00500000), 1000), "the first job");
    look(a, 0x00500000, "the first job's numbers");
    need(info(a, INFO_INTERRUPTS) == 1, "the first job's interrupt");
    passed("one program");

    enter(b);
    u32 at_b = map(b, 0x00908000, 0x8000);
    need(at_b == at_a && a->slice != b->slice, "two programs have the same address, but different memory");
    u32 before = flushes, pages_before = page_flushes;
    for (u32 i = 0; i < 100; i++) {
        u32 one = work(a, at_a, 0x00500000), two = work(b, at_b, 0x00908000);
        need(!wait(b, two, 1000) && !wait(a, one, 1000), "jobs in turn");
        look(a, 0x00500000, "program A's numbers");
        look(b, 0x00908000, "program B's numbers");
    }
    need(flushes == before && page_flushes - pages_before == 3200, "just the pages of each program are flushed, before and after each job");
    need(info(a, INFO_JOBS) == 201 && info(a, INFO_INTERRUPTS) == 201 && !info(a, INFO_LOST), "one interrupt per job");
    passed("two programs");

    /* Several lists, one job: each of 512 waits for the number that the one before it has written, then writes its own. */
    u32 jobs = info(a, INFO_JOBS), number, at = 0;
    REG(a->slice + 0x100000) = 0;
    for (u32 i = 0; i < GPU_LISTS; i++) {
        u32 from = at;
        at = list_write(a, list_wait(a, at, a->slice + 0x100000, i), a->slice + 0x100000, i + 1);
        at = list_write(a, at, at_a + i * 4, value(a, i));
        table[i] = (struct gpu_list){a->slice + from * 4, at - from};
    }
    need(!submit_table(a, sizeof(struct gpu_list) * GPU_LISTS, &number) && !wait(a, number, 1000), "512 lists");
    for (u32 i = 0; i < GPU_LISTS; i++) need(*word_at(0x00500000 + i * 4) == value(a, i), "a number of each list");
    need(info(a, INFO_JOBS) == jobs + 1 && info(a, INFO_INTERRUPTS) == jobs + 1, "they are one job with one interrupt");
    u32 end = list_write(a, 0, at_a, 1);
    for (u32 i = 0; i < 4; i++) table[i] = (struct gpu_list){a->slice, end};
    need(submit_table(a, 0, &number) && submit_table(a, 12, &number) && submit_table(a, sizeof table, &number), "tables of a wrong size");
    table[2].words = 0;
    need(submit_table(a, 32, &number), "an empty list among others");
    table[2] = (struct gpu_list){a->slice + 2, end};
    need(submit_table(a, 32, &number), "a crooked list among others");
    need(info(a, INFO_JOBS) == jobs + 1 && *word_at(0x00500000) == value(a, 0), "nothing of them ran");
    table[1] = (struct gpu_list){a->slice + 0x1000, 3}; /* writes to a wrong address, and the ones after it still run */
    *(u32 *)(a->slice + 0x1000) = PKT3(CP_MEM_WRITE, 2);
    *(u32 *)(a->slice + 0x1004) = b->slice;
    list_write(a, 0x800, at_a + 4, 0x600D);
    table[2] = (struct gpu_list){a->slice + 0x2000, 3};
    need(!submit_table(a, 24, &number) && wait(a, number, 1000) == GPU_WRONG_ADDRESS && wrong_address == b->slice, "a wrong address in the second list");
    need(*word_at(0x00500000) == 1 && *word_at(0x00500004) == 0x600D, "the lists before and after it");
    passed("several lists");

    u32 hole = at_a + 0x8000 + 0x120;
    u32 n = list_write(a, list_write(a, 0, hole, 1), at_a + 4, 0x600D);
    need(wait(a, submit(a, n), 1000) == GPU_WRONG_ADDRESS && wrong_address == hole, "a wrong address is reported");
    need(*word_at(0x00500004) == 0x600D, "the rest of that job ran");
    n = list_write(a, 0, b->slice + 64, 1);
    need(wait(a, submit(a, n), 1000) == GPU_WRONG_ADDRESS && wrong_address == b->slice + 64, "another program's piece is out of reach");
    need(!wait(a, work(a, at_a, 0x00500000), 1000), "the job after that");
    look(a, 0x00500000, "its numbers");
    need(info(a, INFO_FAULTS) == 3, "three faults");
    passed("wrong addresses");

    u32 held = info(a, INFO_PAGES_HELD), known = alive;
    need(call(a, GPU_MAP, 2, 0x1234, 4096, out) && call(a, GPU_MAP, 2, 0x1000, 0, out) && call(a, GPU_MAP, 2, 0x1000, GPU_WINDOW_BYTES, out) &&
         call(a, GPU_MAP, 1, 0x1000, 4096, out) && call(a, GPU_MAP, 2, REFUSED, 4096, out) && call(a, GPU_MAP, 2, ELSEWHERE, 8192, out), "wrong maps");
    need(call(a, GPU_UNMAP, 1, 0x1000, 0, out) && call(a, GPU_SUBMIT, 2, a->slice, 0, out) && call(a, GPU_SUBMIT, 2, a->slice + 1, 4, out) &&
         call(a, GPU_WAIT, 2, 99999, 1, out) && call(a, GPU_WAIT, 2, 0, 1, out) && call(a, GPU_CALLS, 0, 0, 0, out), "other wrong calls");
    need(info(a, INFO_PAGES_HELD) == held && alive == known, "nothing is left of them");
    u32 second = map(a, 0x00700000, 0x3000), third = map(a, 0x00710000, 0x1000);
    need(second == at_a + 0x8000 && third == second + 0x3000, "places in a row");
    need(!wait(a, submit(a, list_write(a, 0, second + 0x2000, 7)), 1000) && *word_at(0x00702000) == 7, "the new page works");
    need(!call(a, GPU_UNMAP, 1, second, 0, out), "unmap");
    need(wait(a, submit(a, list_write(a, 0, second + 0x2000, 8)), 1000) == GPU_WRONG_ADDRESS && *word_at(0x00702000) == 7, "gone after unmap");
    need(map(a, 0x00720000, 0x4000) == third + 0x1000 && map(a, 0x00730000, 0x3000) == second, "gaps are used again if they fit");
    need(info(a, INFO_PAGES_HELD) == held + 8, "pages held");
    passed("mapping");

    /* Memory that the program can only read: the GPU reads it too, and what it writes there is refused. */
    u32 fixed = map(a, UNWRITABLE, 0x2000), faults_before = info(a, INFO_FAULTS);
    *word_at(UNWRITABLE + 0x1010) = 0x5EA1;
    written(UNWRITABLE, 2);
    need(!wait(a, submit(a, list_write(a, list_wait(a, 0, fixed + 0x1010, 0x5EA1), at_a + 4, 0xCAFE)), 1000) && *word_at(0x00500004) == 0xCAFE, "the GPU reads read-only memory");
    need(info(a, INFO_FAULTS) == faults_before, "without a fault");
    n = list_write(a, list_write(a, 0, fixed + 0x1010, 1), at_a + 4, 0x600D);
    need(wait(a, submit(a, n), 1000) == GPU_WRONG_ADDRESS && wrong_address == fixed + 0x1010, "writing to read-only memory is reported");
    need(*word_at(UNWRITABLE + 0x1010) == 0x5EA1 && *word_at(0x00500004) == 0x600D, "it stays as it was, and the rest of that job ran");
    need(!call(a, GPU_UNMAP, 1, fixed, 0, out) && map(a, 0x00740000, 0x2000) == fixed, "its place is used again");
    need(!wait(a, submit(a, list_write(a, 0, fixed + 0x1010, 9)), 1000) && *word_at(0x00741010) == 9, "for memory that can be written");
    need(!call(a, GPU_UNMAP, 1, fixed, 0, out), "unmap");
    passed("read-only memory");

    REG(b->slice + 0x2000) = 0;
    u32 waits = submit(b, list_wait(b, 0, b->slice + 0x2000, 1));
    need(wait(b, waits, 5) == GPU_BUSY, "a job that waits is busy");
    REG(b->slice + 0x2000) = 1;
    need(!wait(b, waits, 1000), "and ends when its number comes");
    waits = submit(b, list_wait(b, 0, b->slice + 0x2000, 2));
    u32 after = work(a, at_a, 0x00500000); /* has to wait until that one is thrown out */
    need(wait(b, waits, 1000) == GPU_STUCK && !wait(a, after, 1000), "a stuck job is ended, the next one runs");
    look(a, 0x00500000, "the numbers after the reset");
    need(info(a, INFO_RESETS) == 1, "one reset");
    passed("a stuck GPU");

    /* A list that isn't there. The emulator tries the same address again and again, which is the worst case: only the
     * reset ends it, and until then the interrupts must leave time for others. */
    need(!call(a, GPU_SUBMIT, 2, GPU_WINDOW + 0x800000, 100, out), "submit");
    need(wait(a, (u32)out[0], 1000) & GPU_WRONG_ADDRESS && wrong_address >> 12 == (GPU_WINDOW + 0x800000) >> 12, "a list without a page");
    need(info(a, INFO_FAULTS) < 1100, "too many interrupts for wrong addresses");
    need(!wait(a, work(a, at_a, 0x00500000), 1000), "the job after it");
    look(a, 0x00500000, "the numbers after it");
    resets = info(a, INFO_RESETS);
    passed("many wrong addresses");

    /* More than 256 pages: everything is flushed. */
    u32 big = map(a, 0x00600000, 300 * 4096);
    before = flushes;
    pages_before = page_flushes;
    written(0x00600000, 300);
    need(!wait(a, submit(a, list_write(a, 0, big + 299 * 4096, 0xB16)), 1000) && *word_at(0x00600000 + 299 * 4096) == 0xB16, "a job with much memory");
    need(flushes == before + 2 && page_flushes == pages_before, "it flushes everything instead of each page");
    need(!call(a, GPU_UNMAP, 1, big, 0, out) && flushes == before + 3, "and once more when the memory goes back");
    /* 64 results are kept for each program. A program that gets no processor time for long still hears how its job ended, however many
     * jobs others had meanwhile (logs/m6-k-1.txt). Only its own jobs push a result out, and only its own results can be asked for. */
    u32 old = submit(a, list_write(a, 0, b->slice + 64, 1)), good = work(a, at_a, 0x00500000);
    for (u32 i = 0; i < 200; i++) need(!wait(b, submit(b, list_write(b, 0, b->slice + 0x3000, i)), 1000), "other jobs");
    need(!call(a, GPU_WAIT, 2, good, 1000, out) && !out[0], "a result after 200 jobs of another program");
    look(a, 0x00500000, "the numbers of that job");
    need(!call(a, GPU_WAIT, 2, old, 1000, out) && out[0] == GPU_WRONG_ADDRESS && out[1] == b->slice + 64, "the wrong address of the job before it");
    need(call(b, GPU_WAIT, 2, old, 1000, out), "another program's result");
    for (u32 i = 0; i < 62; i++) need(!wait(a, submit(a, list_write(a, 0, a->slice + 0x3000, i)), 1000), "its own jobs");
    need(wait(a, old, 1000) == GPU_WRONG_ADDRESS, "the oldest of 64 results");
    need(!wait(a, submit(a, list_write(a, 0, a->slice + 0x3000, 62)), 1000), "one more job of its own");
    need(call(a, GPU_WAIT, 2, old, 1000, out) && !wait(a, good, 1000), "only the oldest of 65 results is forgotten");
    /* Unmapping without waiting for the job first. */
    spare = map(a, 0x00800000, 0x8000);
    work(a, spare, 0x00800000);
    need(!call(a, GPU_UNMAP, 1, spare, 0, out), "unmap right after a job");
    look(a, 0x00800000, "the numbers after unmap");
    passed("flushing");

    at_one = at_a;
    at_two = at_b;
    spare = map(a, 0x00800000, 0x8000);
    held = info(a, INFO_PAGES_HELD);
    closed_gate(b);
    meanwhile = other_unmaps;
    need(!wait(b, work(b, at_b, 0x00908000), 1000) && done_meanwhile == 1, "submit while another program unmaps");
    look(b, 0x00908000, "its numbers after that");
    need(info(a, INFO_PAGES_HELD) == held - 8, "the pages are back");
    closed_gate(b);
    meanwhile = other_submits;
    need(!wait(b, work(b, at_b, 0x00908000), 1000) && done_meanwhile == 2, "submit while another program submits");
    look(b, 0x00908000, "its numbers after the other job");
    spare = map(b, 0x00800000, 0x8000);
    held = info(b, INFO_PAGES_HELD);
    known = alive;
    closed_gate(b);
    meanwhile = other_unmaps_same;
    u32 unmapped = !call(b, GPU_UNMAP, 1, spare, 0, out);
    need(unmapped + unmapped_meanwhile == 1 && done_meanwhile == 3, "only one of two can unmap the same");
    need(info(b, INFO_PAGES_HELD) == held - 8 && alive == known - 1, "it is given back once");
    closed_gate(b);
    jobs = info(a, INFO_JOBS);
    meanwhile = other_closes_two;
    need(call(b, GPU_SUBMIT, 2, b->slice, 6, out) && done_meanwhile == 4, "submit of a program that is closed meanwhile fails");
    need(info(a, INFO_JOBS) == jobs && info(a, INFO_PROGRAMS) == 1, "and no job runs");
    enter(b);
    need(map(b, 0x00908000, 0x8000) == at_b, "the same place again");
    closed_gate(b);
    meanwhile = other_during_close;
    gpu_client_close(b);
    need(done_meanwhile == 5 && info(a, INFO_PROGRAMS) == 2, "a program comes while another goes");
    gpu_client_close(c);
    enter(b);
    need(map(b, 0x00908000, 0x8000) == at_b && !wait(b, work(b, at_b, 0x00908000), 1000), "after all that");
    look(b, 0x00908000, "the numbers after all that");
    need(info(a, INFO_RESETS) == resets, "without a reset");
    passed("two threads");

    held = info(a, INFO_PAGES_HELD);
    known = alive;
    for (u32 i = 0; i < 20; i++) {
        enter(c);
        u32 at = map(c, 0x00A00000 + i * 0x8000, 0x8000);
        work(c, at, 0x00A00000 + i * 0x8000);
        if (i == 7) submit(c, list_wait(c, 0, at, 0x12345678)); /* it dies while its job is stuck */
        gpu_client_close(c);
        need(info(a, INFO_PAGES_HELD) == held && info(a, INFO_PROGRAMS) == 2 && alive == known, "everything of a dead program is gone");
        need(call(c, GPU_INFO, 0, 0, 0, out), "a dead program's calls fail");
    }
    need(info(a, INFO_RESETS) == resets + 1, "only the stuck one needed a reset");
    need(!wait(b, work(b, at_b, 0x00908000), 1000), "the others go on");
    look(b, 0x00908000, "their numbers");
    passed("20 programs that die");

    for (u32 i = 2; i < GPU_CLIENTS; i++) enter(&programs[i]);
    need(!gpu_client_start(&programs[GPU_CLIENTS], 0), "a ninth program is turned away");
    for (u32 i = 0; i < GPU_CLIENTS; i++) gpu_client_close(&programs[i]);
    enter(a);
    need(info(a, INFO_PROGRAMS) == 1 && !info(a, INFO_PAGES_HELD) && !alive, "all gone");
    need(info(a, INFO_INTERRUPTS) + info(a, INFO_RESETS) == info(a, INFO_JOBS) && !info(a, INFO_EARLY), "one interrupt per job that ended");
    passed("eight programs");
    gpu_report();
    say("GPU CLIENT TEST RESULT: PASSED\n");
    reset();
}
