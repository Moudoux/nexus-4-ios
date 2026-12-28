/* A pretended GPU kernel part (user/gl/kernel.h) for running Mesa and user/gl/drm.c on this computer. It draws nothing. A job "runs"
 * until somebody waits for it or the next one comes; what it reads (its lists, the lists they call, and 64 bytes at every
 * address in them) must be the same at its end as at its start. Then the numbers are written that the lists tell the GPU to write
 * when it is done (CP_EVENT_WRITE), because Mesa looks at them to see which buffers are free. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "kernel.h"
#include "mesa_kernel.h"

#define SLICE 0xE2000000u
#define BYTES 0x3800000u
#define WINDOW 0x91000000u
void *__real_mmap(void *, size_t, int, int, int, off_t);
struct pretended pretended;
static uint8_t *memory, *own;
static uint32_t own_bytes, running, count;
static struct gpu_list lists[GPU_LISTS];
static uint64_t before;
static struct { uint32_t address, value; } writes[GPU_LISTS * 4];
static uint32_t writes_count;

static void need(int good, const char *what, uint32_t about) {
    if (good) return;
    printf("pretended kernel: WRONG: %s %x\n", what, about);
    fflush(stdout);
    _Exit(1);
}
static const uint32_t *at(uint32_t address, uint32_t bytes) {
    if (address - SLICE < BYTES && bytes <= BYTES - (address - SLICE)) return (const uint32_t *)(memory + (address - SLICE));
    if (own && address - WINDOW < own_bytes && bytes <= own_bytes - (address - WINDOW)) return (const uint32_t *)(own + (address - WINDOW));
    return 0;
}
static uint64_t mix(uint64_t sum, uint32_t word) { return (sum ^ word) * 0x100000001B3u; }

static uint64_t walk(uint32_t address, uint32_t words, uint32_t depth) {
    const uint32_t *list = at(address, words * 4);
    need(list && !(address & 3) && depth < 3, "a list outside the memory, or too deep", address);
    uint64_t sum = words;
    for (uint32_t i = 0; i < words;) {
        uint32_t head = list[i], kind = head >> 30, size = kind == 2 ? 0 : (head >> 16 & 0x3FFF) + 1, op = head >> 8 & 0xFF;
        need(kind != 1 && i + size < words + (kind == 2), "a command that isn't one", head);
        sum = mix(sum, head);
        for (uint32_t n = 1; n <= size; n++) {
            uint32_t word = list[i + n];
            const uint32_t *there = kind == 3 && op == 0x10 ? 0 : at(word & ~3u, 64); /* CP_NOP has text in it */
            sum = mix(sum, word);
            for (uint32_t k = 0; there && k < 16; k++) sum = mix(sum, there[k]);
        }
        if (kind == 3 && op == 0x46 && size == 3) {
            need(at(list[i + 2], 4) && writes_count < sizeof writes / sizeof *writes, "a number written outside the memory", list[i + 2]);
            writes[writes_count].address = list[i + 2];
            writes[writes_count++].value = list[i + 3];
        }
        if (kind == 3 && (op == 0x3F || op == 0x37)) sum ^= walk(list[i + 1], list[i + 2] & 0xFFFFF, depth + 1) * 31;
        i += 1 + size;
    }
    pretended.words += words;
    return sum;
}
static uint64_t look(void) {
    uint64_t sum = count;
    writes_count = 0;
    for (uint32_t i = 0; i < count; i++) sum = sum * 33 + walk(lists[i].address, lists[i].words, 0);
    return sum;
}
static void write_numbers(void) {
    for (uint32_t i = 0; i < writes_count; i++) *(uint32_t *)(uintptr_t)at(writes[i].address, 4) = writes[i].value;
}
static void end(void) {
    if (!running) return;
    if (!pretended.plain_lists) need(look() == before, "memory that a job was still using has changed; job", running);
    write_numbers();
    running = 0;
}

int kernel_enter(uint32_t *slice, uint32_t *bytes, void **cpu) {
    memory = __real_mmap(0, BYTES, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    need(memory != MAP_FAILED, "mmap", 0);
    for (uint32_t i = 0; i < BYTES; i += 4096) memory[i] = 0xEE; /* another program's leftovers */
    *slice = SLICE;
    *bytes = BYTES;
    *cpu = memory;
    return 0;
}
int kernel_submit(const struct gpu_list *from, uint32_t n, uint32_t *number) {
    need(n && n <= GPU_LISTS, "how many lists", n);
    end();
    count = n;
    for (uint32_t i = 0; i < n; i++) lists[i] = from[i];
    if (!pretended.plain_lists) before = look();
    if (getenv("WRITTEN_EARLY")) write_numbers(); /* a mistake, to see that it is noticed */
    pretended.jobs++;
    pretended.lists += n;
    if (n > pretended.most_lists) pretended.most_lists = n;
    *number = running = 5000 + pretended.jobs; /* other programs had some before */
    return 0;
}
int kernel_wait(uint32_t number, uint32_t ms, uint32_t *problem, uint32_t *wrong) {
    *problem = *wrong = 0;
    if (number == running && (!ms || pretended.slow)) *problem = GPU_BUSY;
    else if (number == running) end();
    else if (number + 64 <= 5000 + pretended.jobs) return -1; /* too long ago */
    return 0;
}
int kernel_map(void *from, uint32_t bytes, uint32_t *address) {
    if (own) return -1;
    own = from;
    own_bytes = bytes;
    *address = WINDOW;
    return 0;
}
int kernel_unmap(uint32_t address) {
    need(own && address == WINDOW, "unmapping", address);
    need(!running, "pages let go while a job runs", running); /* the real one would wait */
    own = 0;
    return 0;
}

/* The Mesa on this computer isn't changed, so it still calls these for its buffers. */
#include "drm_buffers.h"
int __real_munmap(void *, size_t);
off_t __real_lseek(int, off_t, int);
void *__wrap_mmap(void *where, size_t size, int prot, int flags, int fd, off_t offset) {
    if ((uint64_t)offset - SLICE < BYTES || (own && (uint64_t)offset - WINDOW < own_bytes)) return drmMapBuffer(fd, (uint64_t)offset, size);
    return __real_mmap(where, size, prot, flags, fd, offset);
}
int __wrap_munmap(void *where, size_t size) {
    uint8_t *w = where;
    if ((memory && w >= memory && w < memory + BYTES) || (own && w >= own && w < own + own_bytes)) return 0;
    return __real_munmap(where, size);
}
off_t __wrap_lseek(int fd, off_t to, int how) {
    if (fd & 0x40000000) return drmBufferSize(0, (uint32_t)(fd & ~0x40000000));
    return __real_lseek(fd, to, how);
}
/* Files with 64-bit places have names of their own; here they are the same. */
void *__wrap_mmap64(void *, size_t, int, int, int, off_t) __attribute__((alias("__wrap_mmap")));
off_t __wrap_lseek64(int, off_t, int) __attribute__((alias("__wrap_lseek")));
