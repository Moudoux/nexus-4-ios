/* The loop of xnu/speed.c under Linux on the rescue image, where the processor's speed is known: millions of additions per
 * second, then nanoseconds per read from the L2 cache (384 KiB, each address read from the one before). Runs on core 0. */
#include <stdint.h>
static long call(long n, long a, long b, long c) {
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}
enum { EXIT = 1, WRITE = 4, SCHED_SETAFFINITY = 241, CLOCK_GETTIME = 263, LINES = 3072 };
static struct { uint32_t next, pad[31]; } line[LINES] __attribute__((aligned(128)));

static uint32_t now_ns(void) {
    int32_t t[2];
    call(CLOCK_GETTIME, 1, (long)t, 0);
    return (uint32_t)t[0] * 1000000000u + (uint32_t)t[1];
}
static void number(uint32_t v, char end) {
    char d[12];
    int i = 11;
    d[i] = end;
    do d[--i] = '0' + v % 10; while (v /= 10);
    call(WRITE, 1, (long)(d + i), 12 - i);
}
void _start(void) {
    uint32_t mask = 1, best = ~0u, x = 0;
    call(SCHED_SETAFFINITY, 0, 4, (long)&mask);
    for (int i = 0; i < 40; i++) {
        uint32_t rounds = 20000, start = now_ns();
        __asm__ volatile("1:\n .rept 64\n add %1, %1, #1\n .endr\n subs %0, %0, #1\n bne 1b" : "+r"(rounds), "+r"(x) : : "cc");
        uint32_t took = now_ns() - start;
        if (took < best) best = took;
    }
    number(1280000000u / (best / 1000) / 1000, ' ');
    /* a full cycle through all lines in an order the prefetcher can't guess: i -> 5i + 1 mod 1024 steps, odd stride */
    for (uint32_t i = 0; i < LINES; i++) line[i].next = (i + 1027) % LINES;
    best = ~0u;
    for (int i = 0; i < 20; i++) {
        uint32_t at = 0, start = now_ns();
        for (uint32_t n = 0; n < LINES * 4; n++) at = *(volatile uint32_t *)&line[at].next;
        uint32_t took = now_ns() - start;
        x += at;
        if (took < best) best = took;
    }
    number(best / (LINES * 4 / 100), '\n'); /* hundredths of a nanosecond */
    call(EXIT, 0, 0, 0);
}
