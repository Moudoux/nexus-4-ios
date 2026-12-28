/* Memory, locks and threads for a program for iOS in the emulator (ios_process.py), in place of iOS's own, which need its kernel.
 * It writes a jump to each function here over the one of that name in the libraries. trap_...: goes to Python. Only one thread
 * runs at a time and it is only changed in trap_yield, so nothing here has to be atomic. */
#include <stddef.h>
#include <stdint.h>

void trap_yield(uint32_t microseconds);
uint32_t trap_time(void); /* microseconds */
void trap_thread(uint32_t *self, void (*start)(void), uint32_t stack_top);
void trap_wrong(const char *what, uint32_t about) __attribute__((noreturn));

/* ---- memory: powers of two, each piece behind 16 bytes with its size; fresh and freed memory has junk in it ---- */
extern uint32_t heap, heap_end;
uint32_t heap, heap_end; /* Python sets them */
#define IN_USE 0x600D600Du
#define FREE 0xF4EEF4EEu
struct piece { uint32_t class, state, size; struct piece *next; };
static struct piece *unused[32];

static void fill(void *to, uint32_t value, uint32_t bytes) {
    uint32_t *w = to;
    for (uint32_t i = 0; i < (bytes + 3) / 4; i++) w[i] = value;
}
static struct piece *piece_of(void *memory) {
    struct piece *p = (struct piece *)memory - 1;
    if (p->state != IN_USE) trap_wrong(p->state == FREE ? "memory that was given back already" : "memory that isn't from malloc", (uint32_t)memory);
    return p;
}
static void *take(uint32_t size, uint32_t junk) {
    uint32_t class = 4;
    while (class < 28 && 1u << class < size) class++;
    struct piece *p = unused[class];
    if (p) unused[class] = p->next;
    else {
        p = (struct piece *)heap;
        heap += 16 + (1u << class);
        if (size > 1u << 27 || heap > heap_end) trap_wrong("the heap is full", size);
    }
    p->class = class;
    p->state = IN_USE;
    p->size = size;
    fill(p + 1, junk, 1u << class);
    return p + 1;
}
void *ios_malloc(size_t size) { return take(size, 0xA5A5A5A5u); }
void *ios_calloc(size_t count, size_t size) {
    if ((uint64_t)count * size >> 31) trap_wrong("calloc's arguments", count);
    return take(count * size, 0);
}
size_t ios_malloc_size(void *memory) { return memory ? 1u << piece_of(memory)->class : 0; }
void ios_free(void *memory) {
    if (!memory) return;
    struct piece *p = piece_of(memory);
    fill(memory, 0x5A5A5A5Au, 1u << p->class);
    p->state = FREE;
    p->next = unused[p->class];
    unused[p->class] = p;
}
void *ios_realloc(void *memory, size_t size) {
    uint32_t *to = take(size, 0xA5A5A5A5u), *from = memory;
    if (from) {
        uint32_t old = piece_of(from)->size;
        for (uint32_t i = 0; i < ((old < size ? old : size) + 3) / 4; i++) to[i] = from[i];
        ios_free(from);
    }
    return to;
}
int ios_posix_memalign(void **to, size_t alignment, size_t size) {
    if (alignment <= 16) {
        *to = ios_malloc(size);
        return 0;
    }
    /* a piece within a piece: its own header makes free() work, and it goes back as the smaller one that it is */
    uint32_t class = 4;
    while (1u << class < size) class++;
    uint32_t outer = (uint32_t)take((1u << class) + 2 * alignment, 0xA5A5A5A5u);
    uint32_t at = (outer + sizeof(struct piece) + alignment - 1) & ~(alignment - 1);
    ((struct piece *)at)[-1] = (struct piece){class, IN_USE, size, 0};
    *to = (void *)at;
    return 0;
}

/* ---- threads ---- */
#define TLS_AT 44u /* words from pthread_t to its own variables: 0x2063206e in iOS's libsystem_pthread */
struct thread { uint32_t about[TLS_AT], own[512]; void *(*run)(void *); void *with, *result; uint32_t finished; };
static struct thread *self(void) {
    uint32_t at;
    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(at));
    return *(struct thread **)(at & ~3u);
}
struct thread *new_thread(void) {
    struct thread *t = take(sizeof *t, 0);
    t->own[0] = (uint32_t)t;
    return t;
}
static void start(void) {
    struct thread *t = self();
    t->result = t->run(t->with);
    t->finished = 1;
    for (;;) trap_yield(0);
}
int ios_pthread_create(struct thread **to, const void *how, void *(*run)(void *), void *with) {
    (void)how;
    struct thread *t = new_thread();
    t->run = run;
    t->with = with;
    *to = t;
    enum { STACK = 512 << 10 }; /* as iOS gives a second thread */
    trap_thread(t->own, start, ((uint32_t)ios_malloc(STACK) + STACK - 64) & ~7u);
    return 0;
}
int ios_pthread_join(struct thread *t, void **result) {
    while (!t->finished) trap_yield(0);
    if (result) *result = t->result;
    return 0;
}
int ios_pthread_setname_np(const char *name) { return (void)name, 0; }
int ios_pthread_sigmask(int how, const void *set, uint32_t *old) {
    (void)how, (void)set;
    if (old) *old = 0;
    return 0;
}

/* ---- locks; a pthread_mutex_t has 11 words, a pthread_cond_t 7 ---- */
#define PLAIN 0x32AAABA7u     /* PTHREAD_MUTEX_INITIALIZER */
#define RECURSIVE 0x32AAABA2u /* PTHREAD_RECURSIVE_MUTEX_INITIALIZER */
#define READY 0x4D555458u
#define CONDITION 0x3CB0B1BBu /* PTHREAD_COND_INITIALIZER */
#define ENDED 0xDEADDEADu
struct mutex { uint32_t mark, recursive, depth; struct thread *owner; };
int ios_pthread_mutex_init(struct mutex *m, const uint32_t *how) {
    *m = (struct mutex){READY, how && (how[2] >> 2 & 3) == 2, 0, 0}; /* where: pthread_mutexattr_settype */
    return 0;
}
static void known(struct mutex *m) {
    if (m->mark == PLAIN || m->mark == RECURSIVE) *m = (struct mutex){READY, m->mark == RECURSIVE, 0, 0};
    if (m->mark != READY) trap_wrong("a lock that isn't one", (uint32_t)m);
}
int ios_pthread_mutex_trylock(struct mutex *m) {
    known(m);
    if (m->depth && !(m->owner == self() && m->recursive)) return 16;
    m->owner = self();
    m->depth++;
    return 0;
}
int ios_pthread_mutex_lock(struct mutex *m) {
    known(m);
    if (m->depth && m->owner == self() && !m->recursive) trap_wrong("a thread waits for its own lock", (uint32_t)m);
    while (ios_pthread_mutex_trylock(m)) trap_yield(0);
    return 0;
}
int ios_pthread_mutex_unlock(struct mutex *m) {
    known(m);
    if (!m->depth || m->owner != self()) trap_wrong("unlocks what isn't its own", (uint32_t)m);
    m->depth--;
    return 0;
}
int ios_pthread_mutex_destroy(struct mutex *m) {
    known(m);
    if (m->depth) trap_wrong("ends a lock that is taken", (uint32_t)m);
    m->mark = ENDED;
    return 0;
}
struct condition { uint32_t mark, turn; };
static void known_condition(struct condition *c) {
    if (c->mark != CONDITION) trap_wrong("a condition that isn't one", (uint32_t)c);
}
int ios_pthread_cond_init(struct condition *c, const void *how) {
    (void)how;
    *c = (struct condition){CONDITION, 0};
    return 0;
}
int ios_pthread_cond_broadcast(struct condition *c) {
    known_condition(c);
    c->turn++;
    return 0;
}
int ios_pthread_cond_signal(struct condition *c) { return ios_pthread_cond_broadcast(c); } /* waking more is allowed */
int ios_pthread_cond_destroy(struct condition *c) {
    known_condition(c);
    c->mark = ENDED;
    return 0;
}
static int wait_until(struct condition *c, struct mutex *m, int timed, uint32_t microseconds) {
    known_condition(c);
    uint32_t turn = c->turn, from = trap_time();
    if (m->recursive && m->depth > 1) trap_wrong("waits with a lock taken twice", (uint32_t)m);
    ios_pthread_mutex_unlock(m);
    int late = 0;
    while (c->turn == turn && !(late = timed && trap_time() - from >= microseconds)) trap_yield(timed ? 100 : 0);
    ios_pthread_mutex_lock(m);
    return late ? 60 : 0;
}
int ios_pthread_cond_wait(struct condition *c, struct mutex *m) { return wait_until(c, m, 0, 0); }
int ios_pthread_cond_timedwait_relative_np(struct condition *c, struct mutex *m, const int32_t *time) {
    return wait_until(c, m, 1, time[0] > 2000 ? 2000000000u : (uint32_t)time[0] * 1000000u + (uint32_t)time[1] / 1000u);
}

/* ---- the rest ---- */
int ios_usleep(uint32_t microseconds) { return trap_yield(microseconds ? microseconds : 1), 0; }
int ios_gettimeofday(uint32_t *to, void *zone) {
    (void)zone;
    uint32_t now = trap_time();
    to[0] = 1700000000u + now / 1000000u;
    to[1] = now % 1000000u;
    return 0;
}
