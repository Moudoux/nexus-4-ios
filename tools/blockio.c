/* Copies blocks of 4096 bytes between a file and standard input or output:
 *   blockio r|w FILE FIRST COUNT
 * For the rescue image, whose dd can't go past 2 GiB: there it reads everything before
 * the place, and a write fails. Linux system calls directly, no C library. */
#include <stdint.h>

static long call(long n, long a, long b, long c, long d, long e, long f) {
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r3 __asm__("r3") = d,
        r4 __asm__("r4") = e, r5 __asm__("r5") = f;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}
enum { O_WRONLY = 1, O_LARGEFILE = 0x20000 };
enum { EXIT = 1, READ = 3, WRITE = 4, OPEN = 5, FSYNC = 118, PREAD64 = 180, PWRITE64 = 181 };

static char buffer[1 << 20];

static void fail(const char *what) {
    long n = 0;
    while (what[n]) n++;
    call(WRITE, 2, (long)what, n, 0, 0, 0);
    call(EXIT, 1, 0, 0, 0, 0, 0);
}

static uint32_t number(const char *s) {
    uint32_t v = 0;
    if (!*s) fail("number expected\n");
    for (; *s; s++) {
        if (*s < '0' || *s > '9') fail("number expected\n");
        v = v * 10 + (*s - '0');
    }
    return v;
}

__attribute__((used)) static void run(long *stack) {
    char **args = (char **)(stack + 1);
    if (stack[0] != 5 || (args[1][0] != 'r' && args[1][0] != 'w')) fail("blockio r|w FILE FIRST COUNT\n");
    int writing = args[1][0] == 'w';
    uint64_t at = (uint64_t)number(args[3]) << 12, left = (uint64_t)number(args[4]) << 12;
    long file = call(OPEN, (long)args[2], (writing ? O_WRONLY : 0) | O_LARGEFILE, 0, 0, 0, 0);
    if (file < 0) fail("can't open\n");
    while (left) {
        long want = left < sizeof buffer ? (long)left : (long)sizeof buffer, have = 0;
        while (have < want) {
            long n = writing ? call(READ, 0, (long)buffer + have, want - have, 0, 0, 0)
                             : call(PREAD64, file, (long)buffer + have, want - have, 0, (long)(uint32_t)(at + have), (long)((at + have) >> 32));
            if (n <= 0) fail("read failed or too short\n");
            have += n;
        }
        for (long done = 0; done < want;) {
            long n = writing ? call(PWRITE64, file, (long)buffer + done, want - done, 0, (long)(uint32_t)(at + done), (long)((at + done) >> 32))
                             : call(WRITE, 1, (long)buffer + done, want - done, 0, 0, 0);
            if (n <= 0) fail("write failed\n");
            done += n;
        }
        at += want;
        left -= want;
    }
    if (writing && call(FSYNC, file, 0, 0, 0, 0, 0)) fail("sync failed\n");
    call(EXIT, 0, 0, 0, 0, 0, 0);
}

__attribute__((naked)) void _start(void) { __asm__("mov r0, sp\n bic sp, sp, #7\n b run"); }
