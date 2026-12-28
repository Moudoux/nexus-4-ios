/* Uses the GPU from programs in iOS, through the kernel part (xnu/gpu_client.c). touchd starts it (user/build.py --gpu),
 * and the results go to the log. The pass conditions are in docs/PLAN.md, milestone 6.
 *
 * The first process only starts others and looks how they end: IOKit's ports don't survive a fork, so it doesn't use any. */
#include <stddef.h>
#include <stdint.h>
#include "gpu_abi.h"
#include "gpu_draw_picture.h"

typedef uint32_t port;
extern port mach_task_self_;
const void *IOServiceMatching(const char *);
port IOServiceGetMatchingService(port, const void *);
int IORegistryCreateIterator(port, const char *, uint32_t, port *);
port IOIteratorNext(port);
int IOObjectConformsTo(port, const char *);
int IOServiceOpen(port, port, uint32_t, port *);
int IOConnectCallScalarMethod(port, uint32_t, const uint64_t *, uint32_t, uint64_t *, uint32_t *);
int IOConnectMapMemory(port, uint32_t, port, uintptr_t *, uint32_t *, uint32_t);
void *mmap(void *, size_t, int, int, int, int64_t);
int mprotect(void *, size_t, int);
int fork(void);
int execve(const char *, const char *const *, const char *const *);
int kill(int, int);
int waitpid(int, int *, int);
void _exit(int) __attribute__((noreturn));
int usleep(uint32_t);
uint64_t mach_absolute_time(void);
int mach_timebase_info(uint32_t *);
void say(const char *text); /* touchd.c */
#define PRIVATE_MEMORY 0x1002 /* MAP_ANON | MAP_PRIVATE */
#define WRITE_COMBINED 0x401  /* anywhere */

/* ---- text ---- */
static char line[120];
static int length;
static void text(const char *s) { while (*s && length < (int)sizeof line - 1) line[length++] = *s++; }
static void number(uint32_t v) {
    char digits[11] = {0};
    int i = 10;
    do digits[--i] = '0' + v % 10; while (v /= 10);
    text(digits + i);
}
static void hex(uint32_t v) { for (int i = 28; i >= 0; i -= 4) text((char[2]){"0123456789abcdef"[v >> i & 15], 0}); }
static void end(void) {
    line[length] = 0;
    length = 0;
    say(line);
}
static void fail(const char *what, uint32_t a, uint32_t b) {
    text("gputest: WRONG: "); text(what); text(" "); hex(a); text(" "); hex(b); end();
    _exit(1);
}

/* ---- the kernel part ---- */
static port gpu;
static uint32_t slice, *slice_cpu, gpu_memory, *memory, seed;
#define BYTES 0x40000u /* the program's own memory; the first pages of its piece hold the commands */

static int call(uint32_t which, uint32_t ins, uint32_t a, uint32_t b, uint32_t outs, uint32_t *x, uint32_t *y) {
    uint64_t in[2] = {a, b}, out[16] = {0};
    int result = IOConnectCallScalarMethod(gpu, which, in, ins, out, &outs);
    if (x) *x = (uint32_t)out[0];
    if (y) *y = (uint32_t)out[1];
    return result;
}
static void info(uint32_t *to) {
    uint64_t out[16] = {0};
    uint32_t outs = INFO_COUNT;
    int result = IOConnectCallScalarMethod(gpu, GPU_INFO, 0, 0, out, &outs);
    if (result) fail("info", (uint32_t)result, 0);
    for (int i = 0; i < INFO_COUNT; i++) to[i] = (uint32_t)out[i];
}

static void enter(void) {
    port all, one, found = 0;
    int result = IORegistryCreateIterator(0, "IOService", 1, &all);
    if (result) fail("registry", (uint32_t)result, 0);
    while (!found && (one = IOIteratorNext(all))) if (IOObjectConformsTo(one, GPU_CLASS)) found = one;
    if (!found) fail("the driver isn't in the registry", 0, 0);
    if ((result = IOServiceOpen(found, mach_task_self_, 0, &gpu))) fail("open", (uint32_t)result, 0);
    uint32_t about[INFO_COUNT], bytes = 0;
    info(about);
    if (about[INFO_VERSION] != GPU_VERSION) fail("version", about[INFO_VERSION], GPU_VERSION);
    slice = about[INFO_SLICE];
    uintptr_t at = 0;
    if ((result = IOConnectMapMemory(gpu, GPU_MEMORY, mach_task_self_, &at, &bytes, WRITE_COMBINED))) fail("its piece of memory", (uint32_t)result, 0);
    if (bytes != about[INFO_SLICE_BYTES]) fail("the size of its piece", bytes, about[INFO_SLICE_BYTES]);
    slice_cpu = (uint32_t *)at;
}
static uint32_t *new_memory(uint32_t bytes) {
    uint32_t *at = mmap(0, bytes, 3, PRIVATE_MEMORY, -1, 0);
    if (at == (void *)-1) fail("mmap", 0, 0);
    return at;
}
static uint32_t *new_mapped(uint32_t bytes, uint32_t *gpu_address) {
    uint32_t *at = new_memory(bytes);
    int result = call(GPU_MAP, 2, (uint32_t)(uintptr_t)at, bytes, 1, gpu_address, 0);
    if (result) fail("map", (uint32_t)result, 0);
    return at;
}
static void map(void) { memory = new_mapped(BYTES, &gpu_memory); }

/* Commands, as in xnu/gpu_run.h: write a number to memory; wait for one. */
static uint32_t put_write(uint32_t at, uint32_t address, uint32_t value) {
    slice_cpu[at] = 3u << 30 | 1 << 16 | 0x3D << 8;
    slice_cpu[at + 1] = address;
    slice_cpu[at + 2] = value;
    return at + 3;
}
static uint32_t put_wait(uint32_t at, uint32_t address, uint32_t value) {
    const uint32_t words[] = {3u << 30 | 4 << 16 | 0x3C << 8, 0x13, address, value, ~0u, 1};
    for (int i = 0; i < 6; i++) slice_cpu[at + i] = words[i];
    return at + 6;
}
static uint32_t submit_at(uint32_t address, uint32_t words) {
    uint32_t job;
    __asm__ volatile("dsb"); /* what is written past the cache */
    int result = call(GPU_SUBMIT, 2, address, words, 1, &job, 0);
    if (result) fail("submit", (uint32_t)result, words);
    return job;
}
static uint32_t submit(uint32_t words) { return submit_at(slice, words); }
static uint32_t wait(uint32_t job, uint32_t ms, uint32_t *address) {
    uint32_t how;
    int result = call(GPU_WAIT, 2, job, ms, 2, &how, address);
    if (result) fail("wait", (uint32_t)result, job);
    return how;
}

/* Each job writes 64 numbers to the program's own memory, which is cached, and 16 to its piece. What it must not touch
 * is checked too: the words behind them. */
#define NUMBERS 80u
static uint32_t offset(uint32_t i) { return ((seed * 7 + i) % 64 * 4096 + (seed * 131 + i * 52) % 4088) & ~3u; }
static uint32_t in_piece(uint32_t i) { return 0x100000 * (i - 63) + (seed * 131 + i * 52) % 4088 / 4 * 4; }
static uint32_t value(uint32_t i) { return (seed * NUMBERS + i + 1) * 0x9e3779b1u ^ slice; }
static void work(void) {
    uint32_t at = 0, how, wrong;
    seed++;
    for (uint32_t i = 0; i < 64; i++) {
        memory[offset(i) / 4] = memory[offset(i) / 4 + 1] = ~value(i); /* in the cache when the job starts */
        at = put_write(at, gpu_memory + offset(i), value(i));
    }
    for (uint32_t i = 64; i < NUMBERS; i++) {
        slice_cpu[in_piece(i) / 4] = 0;
        at = put_write(at, slice + in_piece(i), value(i));
    }
    if ((how = wait(submit(at), 5000, &wrong))) fail("a job ended with", how, wrong);
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t *word = &memory[offset(i) / 4];
        if (word[0] != value(i)) fail("a number in its own memory", word[0], value(i));
        if (word[1] != ~value(i)) fail("the word behind a number", word[1], ~value(i));
    }
    for (uint32_t i = 64; i < NUMBERS; i++)
        if (slice_cpu[in_piece(i) / 4] != value(i)) fail("a number in its piece", slice_cpu[in_piece(i) / 4], value(i));
}

/* ---- drawing: Mesa's commands, as in xnu/gpu_draw_test.c (gpu_draw_picture.h). Commands, corners, shaders and picture are all in
 * one piece of memory, `canvas`: the program's piece of GPU memory, or memory of iOS. After every picture all of it is compared
 * with `should`, so a changed pixel outside the triangle or a changed page behind the picture is found too. ---- */
static uint32_t *canvas, *should, canvas_gpu, hole;
static uint8_t covered[PIXELS];
#define PICTURE_AT (PICTURE_PAGE * 1024)
static void both(uint32_t at, uint32_t to) { canvas[at] = should[at] = to; }
static void clean(void) { for (uint32_t i = 0; i < PIXELS; i++) both(PICTURE_AT + i, EMPTY(i)); }
static uint32_t faults_so_far(void) {
    uint32_t about[INFO_COUNT];
    info(about);
    return about[INFO_FAULTS];
}

static void new_canvas(int in_piece_of_gpu) {
    enter();
    if (in_piece_of_gpu) {
        canvas = slice_cpu;
        canvas_gpu = slice;
        hole = slice == 0xE2000000 ? slice + 0x3800000 : 0xE2000000; /* another program's */
    } else {
        canvas = new_mapped(PAGES * 4096, &canvas_gpu);
        hole = canvas_gpu + PAGES * 4096;
    }
    should = new_memory(PAGES * 4096);
    for (uint32_t i = 0; i < PAGES * 1024; i++) both(i, EMPTY(i));
    for (uint32_t n = 0; n < sizeof shaders / sizeof *shaders; n++)
        for (uint32_t i = 0; i < shaders[n].count; i++) both(shaders[n].page * 1024 + i, shaders[n].words[i]);
    clean();
}

static uint32_t draw(const struct triangle *t, uint32_t colour, uint32_t picture, uint32_t *address) { /* how it ended */
    uint32_t words[LIST_WORDS], count;
    make_corners(t, words);
    for (uint32_t i = 0; i < CORNER_WORDS; i++) both(VERTICES * 1024 + i, words[i]);
    /* Without Mesa's own command for emptying the GPU's cache: the kernel part does it. */
    count = make_list(colour, canvas_gpu, picture, canvas_gpu + VERTICES * 4096, 0, words);
    for (uint32_t i = 0; i < count; i++) both(LIST * 1024 + i, words[i]);
    return wait(submit_at(canvas_gpu + LIST * 4096, count), 5000, address);
}
static void good_draw(const char *what, const struct triangle *t, uint32_t colour) {
    uint32_t address, how = draw(t, colour, canvas_gpu + PICTURE_AT * 4, &address);
    if (how) fail(what, how, address);
}
static void compare(const char *what) {
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < PAGES * 1024; i++) {
        uint32_t is = canvas[i], want = should[i], pixel = i - PICTURE_AT;
        if (is == want || wrong++ >= 6) continue;
        text("gputest: ");
        if (pixel < PIXELS) { text("pixel "); number(pixel % SIDE); text(", "); number(pixel / SIDE); }
        else { text("page "); number(i / 1024); text(", word "); number(i % 1024); }
        text(" is "); hex(is); text(", not "); hex(want); end();
    }
    if (wrong) fail(what, wrong, 0);
}
static void plain(const char *what, const struct triangle *t, uint32_t colour) {
    good_draw(what, t, colour);
    cover(t, covered);
    for (uint32_t i = 0; i < PIXELS; i++) /* an edge through the middle of a pixel: it may have either */
        if (covered[i] == INSIDE || (covered[i] == ON_EDGE && canvas[PICTURE_AT + i] == colour_of(colour))) should[PICTURE_AT + i] = colour_of(colour);
    compare(what);
    clean();
}

static void gradient(void) {
    const char *what = "gradient";
    int e[3], area = edge(steep.corner[0], steep.corner[1], steep.corner[2]);
    uint32_t wrong = 0;
    if (area < 0) area = -area;
    good_draw(what, &steep, 0);
    cover(&steep, covered);
    for (uint32_t i = 0; i < PIXELS; i++) {
        if (covered[i] == OUTSIDE) continue;
        uint32_t is = canvas[PICTURE_AT + i];
        weights(&steep, i, e);
        wrong += GRADIENT_BAD(gradient_error(e, area, is), area);
        should[PICTURE_AT + i] = is;
    }
    compare(what);
    if (wrong) fail("pixels of the gradient", wrong, 0);
    clean();
}

static void shared_edge(void) { /* it runs through the middle of 192 pixels; each belongs to exactly one of the two */
    static uint8_t times[PIXELS];
    const uint32_t colour = colour_of(0x1324);
    uint32_t wrong = 0;
    for (uint32_t half = 0; half < 2; half++) {
        good_draw("shared edge", &halves[half], 0x1324);
        cover(&halves[half], covered);
        for (uint32_t i = 0; i < PIXELS; i++) {
            if (canvas[PICTURE_AT + i] != colour) continue;
            times[i]++;
            should[PICTURE_AT + i] = colour;
            wrong += covered[i] == OUTSIDE;
        }
        compare("shared edge");
        clean();
    }
    for (uint32_t i = 0; i < PIXELS; i++) wrong += times[i] != (i % SIDE - 32 < 192 && i / SIDE - 32 < 192);
    if (wrong) fail("pixels along a shared edge", wrong, 0);
}

static void no_picture(void) {
    uint32_t address, before = faults_so_far(), how = draw(&small, 0x1234, hole, &address), found = faults_so_far() - before;
    if (how != GPU_WRONG_ADDRESS || address - hole >= PIXELS * 4) fail("a picture without pages is reported as", how, address);
    if (!found) fail("a picture without pages isn't counted", 0, 0);
    compare("something changed by a picture without pages");
    text("gputest: a picture without pages: "); number(found); text(" wrong addresses reported"); end();
}

static void pictures(int in_piece_of_gpu) {
    new_canvas(in_piece_of_gpu);
    plain("the first triangle", &first, 0x1234);
    gradient();
    shared_edge();
    plain("before moving", &again, 0x4231);
    plain("moved corners", &moved, 0x2143);
    no_picture();
    plain("after a picture without pages", &first, 0x3412);
}
/* Since a value of mach_absolute_time(), up to about a minute. Not with gettimeofday: iOS sets that clock while we run (logs/m6-k-1.txt). */
uint32_t microseconds_since(uint64_t from) { /* gltest.c uses it too */
    static uint32_t base[2]; /* a tick is base[0] / base[1] ns */
    if (!base[1]) mach_timebase_info(base);
    uint32_t ticks = (uint32_t)(mach_absolute_time() - from);
    return ticks / 1000 * base[0] / base[1] + ticks % 1000 * base[0] / base[1] / 1000;
}

static void pictures_in_piece(void) { pictures(1); }
static void pictures_in_ios(void) { pictures(0); }

#define VARIED 60
static void varied(int in_piece_of_gpu, uint32_t seed) { /* seed 1: the first ones have run without iOS */
    new_canvas(in_piece_of_gpu);
    uint64_t from = mach_absolute_time();
    for (int i = 0; i < VARIED; i++) {
        struct triangle t = some_triangle(&seed);
        plain("varied triangles", &t, 0x1111 + (seed >> 8 & 0x3333));
    }
    uint32_t took = microseconds_since(from);
    text("gputest: "); number(VARIED); text(in_piece_of_gpu ? " pictures in GPU memory" : " pictures in memory of iOS");
    text(", us each with checking: "); number(took / VARIED); end();
}
static void varied_in_piece(void) { varied(1, 1); }
static void varied_in_ios(void) { varied(0, 1); }
static void varied_others(void) { varied(0, 2); }

/* ---- the processes ---- */
#ifdef GL_TESTS
static void visible(void) { /* iOS's own graphics look for this class. The image is made with --gl */
    if (!IOServiceGetMatchingService(0, IOServiceMatching("IOAcceleratorES"))) fail("iOS can't find the driver", 0, 0);
}
#else
static void hidden(void) {
    if (IOServiceGetMatchingService(0, IOServiceMatching("IOAcceleratorES"))) fail("iOS can find the driver", 0, 0);
    if (!IOServiceGetMatchingService(0, IOServiceMatching("IOPlatformExpertDevice"))) fail("the lookup itself doesn't work", 0, 0);
}
#endif
static void many(void) {
    enter();
    map();
    uint64_t from = mach_absolute_time();
    for (int i = 0; i < 500; i++) work();
    uint32_t took = microseconds_since(from);
    text("gputest: 500 jobs, us each with checking: "); number(took / 500); end();
}
/* Its own memory with 512 pages more: from 257 on the kernel part flushes the whole cache instead of each page. A number in every page, and
 * in the word behind it one that has to stay. */
static void much_memory(void) {
    enter();
    map();
    uint32_t big_gpu, *big = new_mapped(512 * 4096, &big_gpu), how, wrong;
    for (uint32_t turn = 1; turn <= 20; turn++) {
        uint32_t at = 0;
        for (uint32_t i = 0; i < 512; i++) {
            uint32_t place = i * 1024 + (turn * 131 + i * 13) % 1023;
            big[place] = 0;
            big[place + 1] = ~(turn << 16 | i);
            at = put_write(at, big_gpu + place * 4, turn << 16 | i);
        }
        if ((how = wait(submit(at), 5000, &wrong))) fail("a job with much memory ended with", how, wrong);
        for (uint32_t i = 0; i < 512; i++) {
            uint32_t place = i * 1024 + (turn * 131 + i * 13) % 1023;
            if (big[place] != (turn << 16 | i)) fail("a number in much memory", big[place], turn << 16 | i);
            if (big[place + 1] != ~(turn << 16 | i)) fail("the word behind it", big[place + 1], ~(turn << 16 | i));
        }
        work(); /* its other memory is flushed too */
    }
    int result = call(GPU_UNMAP, 1, big_gpu, 0, 0, 0, 0);
    if (result) fail("unmap", (uint32_t)result, 0);
    for (int i = 0; i < 20; i++) work(); /* by page again */
}
/* Memory that the program can only read, as some surfaces are for backboardd: iOS doesn't hold it for writing, so the kernel part has to
 * hold it for reading, and the GPU may read it but not write there. */
static void read_only(void) {
    enter();
    map();
    uint32_t *fixed = new_memory(4 * 4096), at_gpu, how, address;
    for (uint32_t i = 0; i < 4096; i++) fixed[i] = value(i);
    if (mprotect(fixed, 4 * 4096, 1)) fail("mprotect", 0, 0);
    int result = call(GPU_MAP, 2, (uint32_t)(uintptr_t)fixed, 4 * 4096, 1, &at_gpu, 0);
    if (result) fail("mapping read-only memory", (uint32_t)result, 0);
    memory[2] = 0;
    uint32_t words = 0;
    for (uint32_t i = 0; i < 4; i++) words = put_wait(words, at_gpu + i * 4096 + 0x120, value(i * 1024 + 0x48)); /* it goes on when it reads that */
    if ((how = wait(submit(put_write(words, gpu_memory + 8, 0x600D)), 5000, &address)) || memory[2] != 0x600D) fail("reading read-only memory", how, address);
    how = wait(submit(put_write(put_write(0, at_gpu + 0x1120, 1), gpu_memory + 8, 0xCAFE)), 5000, &address);
    if (how != GPU_WRONG_ADDRESS || address >> 12 != (at_gpu + 0x1120) >> 12) fail("writing to read-only memory is reported as", how, address);
    if (memory[2] != 0xCAFE) fail("the rest of that job", memory[2], 0xCAFE);
    for (uint32_t i = 0; i < 4096; i++) if (fixed[i] != value(i)) fail("read-only memory has changed", fixed[i], value(i));
    if ((result = call(GPU_UNMAP, 1, at_gpu, 0, 0, 0, 0))) fail("unmap", (uint32_t)result, 0);
    for (int i = 0; i < 20; i++) work();
}
static void wrong_addresses(void) {
    enter();
    map();
    uint32_t hole = gpu_memory + BYTES + 0x1040, other = slice == 0xE2000000 ? slice + 0x3800000 : 0xE2000000, address, how;
    uint32_t words = put_write(put_write(0, hole, 1), gpu_memory + 8, 0x600D);
    how = wait(submit(words), 5000, &address);
    if (how != GPU_WRONG_ADDRESS || address >> 12 != hole >> 12) fail("a wrong address is reported as", how, address);
    if (memory[2] != 0x600D) fail("the rest of that job", memory[2], 0x600D);
    how = wait(submit(put_write(0, other, 1)), 5000, &address);
    if (how != GPU_WRONG_ADDRESS || address >> 12 != other >> 12) fail("another program's memory is reported as", how, address);
    int result = call(GPU_UNMAP, 1, gpu_memory, 0, 0, 0, 0);
    if (result) fail("unmap", (uint32_t)result, 0);
    how = wait(submit(put_write(0, gpu_memory + 8, 2)), 5000, &address);
    if (how != GPU_WRONG_ADDRESS || memory[2] != 0x600D) fail("memory after unmap", how, memory[2]);
    map();
    for (int i = 0; i < 20; i++) work();
}
static void stuck(void) {
    enter();
    map();
    slice_cpu[0x8000] = 0;
    uint32_t job = submit(put_wait(0, slice + 0x20000, 0x12345678)), how = wait(job, 100, 0);
    if (how != GPU_BUSY) fail("a job that waits is", how, 0);
    if ((how = wait(job, 5000, 0)) != GPU_STUCK) fail("a stuck job ended with", how, 0);
    for (int i = 0; i < 20; i++) work();
}
static void to_be_killed(void) {
    enter();
    map();
    for (;;) work();
}
static void killed_while_stuck(void) {
    enter();
    map();
    slice_cpu[0x8000] = 0;
    wait(submit(put_wait(0, slice + 0x20000, 0x12345678)), 60000, 0);
}
static void nothing_left(void) {
    uint32_t about[INFO_COUNT];
    enter();
    for (int i = 0; i < 60; usleep(50000), i++) { /* the kernel hears of a death a little later */
        info(about);
        if (about[INFO_PROGRAMS] == 1 && !about[INFO_PAGES_HELD]) return;
    }
    fail("dead programs left (programs, pages)", about[INFO_PROGRAMS], about[INFO_PAGES_HELD]);
}
static int drawn; /* the processes that drew to addresses without a page; how many faults each gets depends on the GPU */
static void totals(void) {
    uint32_t about[INFO_COUNT];
    enter();
    info(about);
    text("gputest: jobs "); number(about[INFO_JOBS]); text(", interrupts "); number(about[INFO_INTERRUPTS]);
    text(", faults "); number(about[INFO_FAULTS]); text(", resets "); number(about[INFO_RESETS]);
    text(", early "); number(about[INFO_EARLY]); text(", lost "); number(about[INFO_LOST]); end();
    if (about[INFO_INTERRUPTS] + about[INFO_RESETS] != about[INFO_JOBS]) fail("not one interrupt per job", about[INFO_JOBS], about[INFO_INTERRUPTS]);
    if (about[INFO_EARLY] || about[INFO_LOST]) fail("early or lost interrupts", about[INFO_EARLY], about[INFO_LOST]);
    if ((drawn ? about[INFO_FAULTS] < 3 + (uint32_t)drawn : about[INFO_FAULTS] != 3) || about[INFO_RESETS] != 2) fail("faults and resets", about[INFO_FAULTS], about[INFO_RESETS]);
}

static int start(void (*what)(void)) {
    int child = fork();
    if (child) return child;
    what();
    _exit(0);
}
static int ended(int child) {
    int status = -1;
    return child > 0 && waitpid(child, &status, 0) == child && !status;
}
static int bad;
static void result(const char *what, int good) {
    if (!length) text("gputest: ");
    text(what); text(good ? ": OK" : ": FAILED"); end();
    bad += !good;
}

#if defined MESA_TESTS || defined GL_TESTS
/* Starts a program with a test's name, and gives it 30 seconds. */
static void other(const char *kind, const char *path, const char *const *arguments, const char *const *settings, const char *way, const char *test) {
    int child = fork(), status = -1, over = 0;
    if (!child) {
        execve(path, arguments, settings);
        _exit(127);
    }
    for (int wait = 0; child > 0 && wait < 300 && !(over = waitpid(child, &status, 1)); wait++) usleep(100000);
    if (child > 0 && !over) {
        text("gputest: "); text(test); text(" doesn't end"); end();
        kill(child, 9);
        waitpid(child, 0, 0);
    }
    if (status) { text("gputest: it ended with "); hex((uint32_t)status); end(); }
    text("gputest: "); text(kind); text(", "); text(way);
    result(test, over == child && !status);
}
#endif
#ifdef GL_TESTS
/* user/gltest.c: iOS's own OpenGL. It is in this program, which has to start anew because IOKit's ports don't survive a fork. */
static void through_ios(void) {
    static const char *const tests[] = {GL_TESTS}, *const settings[] = {"PATH=/usr/bin:/bin", 0};
    for (uint32_t i = 0; i < sizeof tests / sizeof *tests; i++)
        other("iOS's OpenGL", "/usr/libexec/ptpd", (const char *const[]){"ptpd", "--gltest", tests[i], 0}, settings, "", tests[i]);
    result("nothing left of iOS's OpenGL", ended(start(nothing_left)));
}
#endif
#ifdef MESA_TESTS
/* user/mesatest.c has Mesa in it, so it is a program of its own. tools/patch_rootfs.py puts it there. */
static void mesa(void) {
    static const char path[] = "/usr/standalone/update/ramdisk/H4SURamDisk.dmg", *const tests[] = {MESA_TESTS}, *const ways[] = {MESA_DEBUG};
    const uint32_t count = sizeof tests / sizeof *tests;
    for (uint32_t n = 0; n < count * (sizeof ways / sizeof *ways); n++) {
        const uint32_t i = n % count;
        const char *way = ways[n / count];
        char debug[64] = "FD_MESA_DEBUG=";
        for (uint32_t at = 14; *way && at < sizeof debug - 1;) debug[at++] = *way++;
        const char *const settings[] = {debug, "PATH=/usr/bin:/bin", 0};
        other("Mesa", path, (const char *const[]){"mesatest", tests[i], 0}, settings, debug + 14, tests[i]);
    }
    result("nothing left of Mesa", ended(start(nothing_left)));
    result("totals with Mesa", ended(start(totals)));
}
#endif

void gputest(void) {
    for (int i = 0; i < 40; i++) usleep(900000); /* iOS comes first */
    say("gputest: start");
#ifdef GL_TESTS
    result("there for iOS", ended(start(visible)));
#else
    result("hidden from iOS", ended(start(hidden)));
#endif
    int good = ended(start(many));
    result("one program", good);
    if (good) {
        int one = start(many), two = start(many), first = ended(one), second = ended(two);
        result("two programs at once", first && second);
        result("much memory", ended(start(much_memory)));
        result("wrong addresses", ended(start(wrong_addresses)));
        result("a stuck job", ended(start(stuck)));
        good = 1;
        for (int i = 0; i < 20; i++) {
            int child = start(i == 10 ? killed_while_stuck : to_be_killed);
            usleep(100000 + (uint32_t)i * 7000);
            good &= !waitpid(child, 0, 1); /* WNOHANG: it must still be at work */
            kill(child, 9);
            waitpid(child, 0, 0);
        }
        result("20 programs killed at work", good);
        result("nothing left of them", ended(start(nothing_left)));
        result("one program after all that", ended(start(many)));
        result("totals", ended(start(totals)));
        int in_piece = ended(start(pictures_in_piece)), in_ios = ended(start(pictures_in_ios));
        result("drawing into GPU memory", in_piece);
        result("drawing into memory of iOS", in_ios);
        if (in_piece && in_ios) {
            drawn = 2;
            int one = start(varied_in_piece), two = start(varied_in_ios), first_good = ended(one), second_good = ended(two);
            result("two programs drawing at once", first_good && second_good);
            one = start(varied_others), two = start(many), first_good = ended(one), second_good = ended(two);
            result("one drawing, one writing numbers", first_good && second_good);
            drawn++; /* one more fault */
            result("read-only memory", ended(start(read_only)));
            result("nothing left of these", ended(start(nothing_left)));
            result("totals with drawing", ended(start(totals)));
#ifdef MESA_TESTS
            mesa();
#endif
#ifdef GL_TESTS
            through_ios();
#endif
        }
    }
    say(bad ? "gputest: RESULT FAILED" : "gputest: RESULT PASSED");
}
