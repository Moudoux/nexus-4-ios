/* Writes physical memory to standard output, for the rescue image: peek ADDRESS BYTES (decimal, whole pages).
 * Only reads. Linux system calls directly, no C library. */
#include <stdint.h>

static long call(long n, long a, long b, long c, long d, long e, long f) {
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r3 __asm__("r3") = d,
        r4 __asm__("r4") = e, r5 __asm__("r5") = f;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}
enum { EXIT = 1, WRITE = 4, OPEN = 5, MMAP2 = 192 };
enum { O_SYNC = 0x101000, PROT_READ = 1, MAP_SHARED = 1 };

static uint32_t buffer[1 << 14];

static void fail(const char *what) {
    long n = 0;
    while (what[n]) n++;
    call(WRITE, 2, (long)what, n, 0, 0, 0);
    call(EXIT, 1, 0, 0, 0, 0, 0);
}

static uint32_t number(const char *s) {
    uint32_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') fail("number expected\n");
        v = v * 10 + (*s - '0');
    }
    if (!v || v & 4095) fail("whole pages expected\n");
    return v;
}

__attribute__((used)) static void run(long *stack) {
    char **args = (char **)(stack + 1);
    if (stack[0] != 3) fail("peek ADDRESS BYTES\n");
    uint32_t at = number(args[1]), bytes = number(args[2]);
    long file = call(OPEN, (long)"/dev/mem", O_SYNC, 0, 0, 0, 0);
    if (file < 0) fail("can't open /dev/mem\n");
    long map = call(MMAP2, 0, bytes, PROT_READ, MAP_SHARED, file, at >> 12);
    if ((unsigned long)map > -4096ul) fail("can't map\n");
    for (uint32_t done = 0; done < bytes;) {
        uint32_t want = bytes - done < sizeof buffer ? bytes - done : sizeof buffer;
        for (uint32_t i = 0; i < want / 4; i++) buffer[i] = ((volatile uint32_t *)(map + done))[i];
        for (uint32_t sent = 0; sent < want;) {
            long n = call(WRITE, 1, (long)buffer + sent, want - sent, 0, 0, 0);
            if (n <= 0) fail("write failed\n");
            sent += n;
        }
        done += want;
    }
    call(EXIT, 0, 0, 0, 0, 0, 0);
}

__attribute__((naked)) void _start(void) { __asm__("mov r0, sp\n bic sp, sp, #7\n b run"); }
