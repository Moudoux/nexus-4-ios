/* Which programs use the processor: a timer of our own (the GPT, 993 times a second) counts who it interrupts, and for
 * the program that draws the screen also where. The kernel's timer is no good for that: it fires at thread switches, so it
 * counts those. tools/analysis/hot.py turns the addresses into the names of Apple's functions. */
#include "storage.h"

typedef uint32_t u32;
#define THREAD_TASK 0x260 /* this and the next from the kernel's current_proc (0x80303fcc) */
#define TASK_PROCESS 0x200
#define PROCESS_ID 8         /* proc_pid (0x802a72b0) */
#define PROCESS_NAME 0x190   /* proc_selfname (0x802a7450), 17 bytes with the end */
#define MOST 128

static struct { u32 pid, now, total; char name[17]; } seen[MOST];
static u32 count, others;

/* Where WATCHED was: the addresses in steps of 16 bytes, and the return addresses as they are. */
#define WATCHED "backboardd"
#define PLACES 2048u /* a power of two */
#define ENOUGH 300u  /* samples; with fewer in a period nothing is printed */
static struct place { u32 at, n; } code[PLACES], callers[PLACES];
/* While WATCHED is in the kernel: where its program made the call or fault, and from where that was called. */
#define USER_REGS 0x330 /* in the thread; the kernel's exception handlers save them there, pc at 60 (0x800c6af8) */
static struct place entries[PLACES], entry_callers[PLACES];
static struct place kernel[PLACES]; /* where process 0 was, the idle loop included */
static struct place early[PLACES];  /* who sets the kernel's timer to a time that is over */
static u32 watched, in_kernel, no_room;
u32 calls[1024]; /* counted in vectors.S */
static u32 calls_before[1024];
extern u32 waits[32], fired[32]; /* shim.c */

static void add(struct place *list, u32 at) {
    for (u32 i = 0, k = (at >> 4) * 0x9E3779B1u >> 21; i < 16; i++, k = (k + 1) % PLACES)
        if (!list[k].n || list[k].at == at) { list[k].at = at; list[k].n++; return; }
    no_room++;
}

/* The busiest places, which are taken out of the list; then the list is empty for the next period. */
static void put_places(const char *title, struct place *list, u32 most) {
    put(title);
    while (most--) {
        u32 best = 0;
        for (u32 i = 1; i < PLACES; i++) if (list[i].n > list[best].n) best = i;
        if (list[best].n < 2) break;
        put(" "); put_hex(list[best].at); put(":"); put_number(list[best].n);
        list[best].n = 0;
    }
    put("\n");
    for (u32 i = 0; i < PLACES; i++) list[i].n = 0;
}

static void clear(struct place *list) { for (u32 i = 0; i < PLACES; i++) list[i].n = 0; }

/* Every return address on the way to set_decrementer. The kernel keeps its frames in r7: the previous one, then lr. */
void processes_caller(u32 back, const u32 *frame) {
    add(early, back);
    for (u32 i = 0; i < 6; i++) {
        u32 at = (u32)frame;
        if (at < 0x80000000u || at & 3) return;
        const u32 *next = (const u32 *)frame[0];
        add(early, frame[1]);
        if ((u32)next <= at || (u32)next - at > 0x2000) return;
        frame = next;
    }
}

static void put_powers(const char *title, u32 *list) {
    put(title);
    for (u32 i = 0; i < 32; i++) {
        if (list[i]) { put(" "); put_number(i); put(":"); put_number(list[i]); }
        list[i] = 0;
    }
    put("\n");
}

static void put_calls(void) {
    put("[shim] calls:");
    for (u32 most = 16; most--;) {
        u32 best = 0;
        for (u32 i = 1; i < 1024; i++) if (calls[i] - calls_before[i] > calls[best] - calls_before[best]) best = i;
        u32 n = calls[best] - calls_before[best];
        if (!n) break;
        put(" "); if (best >= 512) { put("-"); put_number(1024 - best); } else put_number(best);
        put(":"); put_number(n);
        calls_before[best] = calls[best];
    }
    put("\n");
    for (u32 i = 0; i < 1024; i++) calls_before[i] = calls[i];
}

static void put_watched(void) {
    if (watched >= ENOUGH) {
        put("[shim] hot: "); put_number(watched);
        put(" samples of " WATCHED ", "); put_number(in_kernel);
        put(" in the kernel, "); put_number(no_room); put(" without room\n");
        put_places("[shim] hot code:", code, 120);
        put_places("[shim] hot callers:", callers, 40);
        put_places("[shim] hot entries:", entries, 30);
        put_places("[shim] hot entry callers:", entry_callers, 30);
        put_places("[shim] hot idle:", kernel, 12);
        put_places("[shim] early timers:", early, 30);
    } else {
        clear(code); clear(callers); clear(entries); clear(entry_callers); clear(kernel); clear(early);
    }
    watched = in_kernel = no_room = 0;
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* For measuring how long a thread was without the processor. Two threads can ask at the same time; the timer only counts. */
#define WATCHES 16u
static struct { volatile u32 thread, away; } watches[WATCHES];
static u32 thread_now(void) {
    u32 thread;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 4" : "=r"(thread));
    return thread;
}
u32 watch_begin(void) {
    u32 i = 0, thread = thread_now();
    if (!thread) return WATCHES;
    while (i < WATCHES && !__sync_bool_compare_and_swap(&watches[i].thread, 0, thread)) i++;
    return i; /* WATCHES if there is no room */
}
u32 watch_end(u32 i) {
    if (i >= WATCHES) return 0;
    u32 away = watches[i].away;
    watches[i].away = 0;
    __sync_synchronize();
    watches[i].thread = 0;
    return away;
}
static u32 process_of(u32 thread) {
    u32 task = thread ? *(volatile u32 *)(thread + THREAD_TASK) : 0, process = task ? *(volatile u32 *)(task + TASK_PROCESS) : 0;
    return process ? *(volatile u32 *)(process + PROCESS_ID) : 0;
}
u32 process_now(void) { return process_of(thread_now()); }

/* regs: the interrupted program's r0 to r15 and cpsr. */
void processes_sample(const u32 *regs) {
    uintptr_t thread;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 4" : "=r"(thread));
    if (!thread) return;
    for (u32 i = 0; i < WATCHES; i++) if (watches[i].thread && watches[i].thread != thread) watches[i].away++;
    uintptr_t task = *(volatile u32 *)(thread + THREAD_TASK), process = task ? *(volatile u32 *)(task + TASK_PROCESS) : 0;
    u32 pid = process ? *(volatile u32 *)(process + PROCESS_ID) : 0, i = 0;
    while (i < count && seen[i].pid != pid) i++;
    if (i == MOST) { others++; return; }
    if (i == count) { seen[i].pid = pid; count++; }
    seen[i].now++;
    if (pid) /* a new program starts out as "xpcproxy" */
        for (u32 j = 0; j < 16; j++) seen[i].name[j] = *(volatile char *)(process + PROCESS_NAME + j);
    if (!regs) return;
    if (!pid) { add(kernel, regs[15] & ~15u); return; }
    if (!same(seen[i].name, WATCHED)) return;
    watched++;
    if (regs[16] & 15) {
        const u32 *user = (const u32 *)(thread + USER_REGS);
        in_kernel++;
        add(entries, user[15]);
        add(entry_callers, user[14]);
    }
    add(code, regs[15] & ~15u);
    add(callers, regs[14]);
}

/* Those with at least 1% of the samples since the last report; at the end, all of them. */
void processes_report(int all) {
    u32 sum = 0;
    for (u32 i = 0; i < count; i++) sum += seen[i].now;
    put(all ? "[shim] samples in total:" : "[shim] samples:");
    for (u32 i = 0; i < count; i++) {
        u32 n = all ? seen[i].total + seen[i].now : seen[i].now;
        if (all || (n && n * 100 >= sum)) {
            put(" "); put_number(seen[i].pid);
            if (seen[i].pid) { put(" "); put(seen[i].name); } else put(" kernel");
            put(" "); put_number(n); put(",");
        }
        if (!all) { seen[i].total += seen[i].now; seen[i].now = 0; }
    }
    put(" others "); put_number(others); put("\n");
    put_calls();
    put_powers("[shim] timer set ahead by 2^:", waits);
    put_powers("[shim] timer fired after 2^:", fired);
    if (all) { put("[shim] hw.ncpu is "); put_number(*(volatile u32 *)0x80459da0); put("\n"); } /* machine_info.max_cpus */
    static u32 reports;
    if (all || ++reports % 2 == 0) put_watched(); /* every 20 s */
}
