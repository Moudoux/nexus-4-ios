/* What Mesa uses and iOS 9 doesn't have yet. */
#include <errno.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

int clock_gettime(clockid_t clock, struct timespec *t) {
    if (clock == CLOCK_REALTIME) {
        struct timeval now;
        gettimeofday(&now, 0);
        *t = (struct timespec){now.tv_sec, now.tv_usec * 1000};
        return 0;
    }
    if (clock != CLOCK_MONOTONIC && clock != CLOCK_MONOTONIC_RAW) {
        errno = EINVAL;
        return -1;
    }
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    /* in two parts, because ticks * numer may not fit */
    uint64_t ticks = mach_absolute_time(), ns = ticks / base.denom * base.numer + ticks % base.denom * base.numer / base.denom;
    uint64_t seconds = ns / 1000000000;
    *t = (struct timespec){(time_t)seconds, (long)(ns - seconds * 1000000000)};
    return 0;
}

struct memory { char **at; size_t *size, used, room; };
static int add(void *cookie, const char *text, int bytes) {
    struct memory *m = cookie;
    if (m->used + (size_t)bytes + 1 > m->room) {
        size_t room = (m->used + (size_t)bytes + 1) * 2;
        char *more = realloc(*m->at, room);
        if (!more) return -1;
        *m->at = more;
        m->room = room;
    }
    memcpy(*m->at + m->used, text, (size_t)bytes);
    m->used += (size_t)bytes;
    (*m->at)[m->used] = 0;
    *m->size = m->used;
    return bytes;
}
static int done(void *cookie) {
    free(cookie);
    return 0;
}
FILE *open_memstream(char **at, size_t *size) {
    struct memory *m = calloc(1, sizeof *m);
    if (!m) return 0;
    if (!(*at = calloc(1, 1))) {
        free(m);
        return 0;
    }
    *size = 0;
    m->at = at;
    m->size = size;
    m->room = 1;
    FILE *f = funopen(m, 0, add, 0, done);
    if (!f) free(m);
    return f;
}
