/* In place of libdrm and Linux's msm driver, so that Mesa's freedreno runs on our kernel part (xnu/gpu_client.c). Mesa's own
 * layer for msm stays as it is: this answers its calls (include/drm-uapi/msm_drm.h) the way the driver in Linux does.
 *
 * Buffers are pieces of the program's part of the GPU's memory. A job that still runs keeps its buffers: closing one only
 * marks it, and its pages are free again when the job has ended. The kernel part runs one job at a time and waits for the
 * one before, so all jobs up to the last but one have always ended.
 *
 * tools/analysis/mesa_drm_test.sh runs this file on this computer. */
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xf86drm.h>
#include "msm_drm.h"
#include "drm_program.h"
#include "drm_buffers.h"
#include "kernel.h"

#define PAGE 4096u
#define TOKEN 0x40000000 /* a "file" that stands for a buffer */

struct buffer {
    uint32_t pages, first; /* in the piece; 0 pages: free entry. first is unused for the program's own memory */
    uint32_t address;      /* for the GPU */
    void *cpu;
    uint32_t job;          /* the last one that uses it */
    uint32_t users;        /* the handle and drmOwnMemory's token */
    int own;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct buffer *buffers; /* the handle is the index + 1 */
static uint32_t entries, slice, pages, last, ended; /* last: job; ended: all up to this one */
static uint8_t *taken, *slice_cpu;
static struct drm_state state;

static int fail(int error) { /* as libdrm: the number is negative, and errno has it as well */
    errno = error;
    return -error;
}

static int enter(void) {
    uint32_t bytes;
    void *cpu;
    if (slice_cpu) return 0;
    if (kernel_enter(&slice, &bytes, &cpu)) return fail(ENODEV);
    pages = bytes / PAGE;
    if (!(taken = calloc(pages, 1))) return fail(ENOMEM);
    slice_cpu = cpu;
    return 0;
}

/* ---- jobs ---- */
static int after(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

static void let_go(struct buffer *b) {
    if (b->own) kernel_unmap(b->address);
    else {
        memset(taken + b->first, 0, b->pages);
        state.bytes -= b->pages * PAGE;
    }
    state.buffers--;
    b->pages = 0;
}

static void job_ended(uint32_t number) { /* with the lock */
    if (!after(number, ended)) return;
    ended = number;
    for (uint32_t i = 0; i < entries; i++)
        if (buffers[i].pages && !buffers[i].users && !after(buffers[i].job, ended)) let_go(&buffers[i]);
}

/* Takes the lock itself. 0: the job has ended, however it did. */
static int wait_for(uint32_t number, uint32_t ms) {
    pthread_mutex_lock(&lock);
    int over = !after(number, ended), unknown = after(number, last);
    pthread_mutex_unlock(&lock);
    if (over) return 0;
    if (unknown) return fail(EINVAL);
    uint32_t problem = 0, wrong = 0;
    int forgotten = kernel_wait(number, ms, &problem, &wrong);
    if (!forgotten && problem & GPU_BUSY) return fail(ETIMEDOUT);
    pthread_mutex_lock(&lock);
    if (after(number, ended)) { /* nobody else was faster */
        if (!forgotten && problem) {
            if (!state.problems++) {
                state.first_problem = problem;
                state.wrong = wrong;
            }
        }
        job_ended(number);
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static uint32_t ms_until(const struct drm_msm_timespec *t) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t ms = (t->tv_sec - now.tv_sec) * 1000 + (t->tv_nsec - now.tv_nsec + 999999) / 1000000;
    return ms < 0 ? 0 : ms > 1000000 ? 1000000 : (uint32_t)ms;
}

static int wait_until(uint32_t number, const struct drm_msm_timespec *t) {
    int result;
    uint32_t left;
    do left = ms_until(t);
    while ((result = wait_for(number, left)) == -ETIMEDOUT && left);
    return result;
}

/* ---- buffers ---- */
static struct buffer *buffer_of(uint32_t handle) {
    return handle && handle <= entries && buffers[handle - 1].pages && buffers[handle - 1].users ? &buffers[handle - 1] : 0;
}

static struct buffer *new_entry(void) {
    for (uint32_t i = 0; i < entries; i++)
        if (!buffers[i].pages) return &buffers[i];
    struct buffer *more = realloc(buffers, (entries + 256) * sizeof *more);
    if (!more) return 0;
    buffers = more;
    memset(more + entries, 0, 256 * sizeof *more);
    entries += 256;
    return &more[entries - 256];
}

static uint32_t room_for(uint32_t count) { /* the first gap; pages if there is none */
    for (uint32_t i = 0, free = 0; i < pages; i++) {
        free = taken[i] ? 0 : free + 1;
        if (free == count) return i + 1 - count;
    }
    return pages;
}

static int gem_new(struct drm_msm_gem_new *a) {
    if (!a->size || a->size > (uint64_t)pages * PAGE) return fail(a->size ? ENOMEM : EINVAL);
    if (a->flags & MSM_BO_CACHED_COHERENT & ~MSM_BO_WC) return fail(EINVAL);
    uint32_t count = (uint32_t)((a->size + PAGE - 1) / PAGE);
    pthread_mutex_lock(&lock);
    uint32_t at = room_for(count);
    if (at == pages) { /* perhaps the last job holds what is closed already */
        uint32_t number = last;
        pthread_mutex_unlock(&lock);
        if (number) wait_for(number, 1000000);
        pthread_mutex_lock(&lock);
        at = room_for(count);
    }
    struct buffer *b = at == pages ? 0 : new_entry();
    if (!b) {
        state.refused++;
        pthread_mutex_unlock(&lock);
        return fail(ENOMEM);
    }
    memset(taken + at, 1, count);
    *b = (struct buffer){.pages = count, .first = at, .address = slice + at * PAGE, .cpu = slice_cpu + at * PAGE, .job = ended, .users = 1};
    state.buffers++;
    state.bytes += count * PAGE;
    if (state.bytes > state.most_bytes) state.most_bytes = state.bytes;
    a->handle = (uint32_t)(b - buffers) + 1;
    void *cpu = b->cpu;
    pthread_mutex_unlock(&lock);
    memset(cpu, 0, count * PAGE); /* Linux gives out empty pages as well */
    return 0;
}

static int put_down(uint32_t handle) { /* one user less */
    pthread_mutex_lock(&lock);
    struct buffer *b = buffer_of(handle);
    if (b && !--b->users) {
        if (after(b->job, ended)) state.late++;
        else let_go(b);
    }
    pthread_mutex_unlock(&lock);
    return b ? 0 : fail(EINVAL);
}

static int gem_info(struct drm_msm_gem_info *a) {
    int result = 0;
    pthread_mutex_lock(&lock);
    struct buffer *b = buffer_of(a->handle);
    if (!b) result = EINVAL;
    else if (a->info == MSM_INFO_GET_OFFSET || a->info == MSM_INFO_GET_IOVA) a->value = b->address; /* drmMapBuffer knows it by that */
    else if (a->info != MSM_INFO_SET_NAME) result = EINVAL;
    pthread_mutex_unlock(&lock);
    return result ? fail(result) : 0;
}

static int cpu_prep(const struct drm_msm_gem_cpu_prep *a) {
    pthread_mutex_lock(&lock);
    struct buffer *b = buffer_of(a->handle);
    uint32_t job = b ? b->job : 0;
    pthread_mutex_unlock(&lock);
    if (!b) return fail(EINVAL);
    if (!(a->op & MSM_PREP_NOSYNC)) return wait_until(job, &a->timeout);
    return wait_for(job, 0) ? fail(EBUSY) : 0;
}

/* ---- submitting ---- */
static int submit(struct drm_msm_gem_submit *a) {
    const struct drm_msm_gem_submit_bo *bos = (const void *)(uintptr_t)a->bos;
    const struct drm_msm_gem_submit_cmd *cmds = (const void *)(uintptr_t)a->cmds;
    struct gpu_list lists[GPU_LISTS];
    if (a->flags & (MSM_SUBMIT_FENCE_FD_IN | MSM_SUBMIT_FENCE_FD_OUT | MSM_SUBMIT_SYNCOBJ_IN | MSM_SUBMIT_SYNCOBJ_OUT)) return fail(EINVAL);
    if (!a->nr_cmds || a->nr_cmds > GPU_LISTS) return fail(EINVAL);
    int result = 0;
    pthread_mutex_lock(&lock); /* until the job runs: nobody may close its buffers before they carry its number */
    for (uint32_t i = 0; i < a->nr_bos && !result; i++)
        if (!buffer_of(bos[i].handle)) result = EINVAL;
    for (uint32_t i = 0; i < a->nr_cmds && !result; i++) {
        const struct drm_msm_gem_submit_cmd *c = &cmds[i];
        const struct buffer *b = c->submit_idx < a->nr_bos ? buffer_of(bos[c->submit_idx].handle) : 0;
        if (!b || c->type != MSM_SUBMIT_CMD_BUF || c->nr_relocs || !c->size || (c->size | c->submit_offset) & 3 ||
            (uint64_t)c->submit_offset + c->size > (uint64_t)b->pages * PAGE) result = EINVAL;
        else lists[i] = (struct gpu_list){b->address + c->submit_offset, c->size / 4};
    }
    uint32_t number = 0;
    if (!result) {
        __sync_synchronize();
        if (kernel_submit(lists, a->nr_cmds, &number)) result = EIO;
    }
    if (!result) {
        if (!last) ended = number - 1;
        uint32_t before = last;
        last = number;
        for (uint32_t i = 0; i < a->nr_bos; i++) buffer_of(bos[i].handle)->job = number;
        state.jobs++;
        state.lists += a->nr_cmds;
        a->fence = number;
        if (before && after(before, ended)) { /* the kernel part has waited for it; how did it end? */
            pthread_mutex_unlock(&lock);
            wait_for(before, 0);
            return 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return result ? fail(result) : 0;
}

static int get_param(struct drm_msm_param *a) {
    switch (a->param) {
    case MSM_PARAM_GPU_ID: a->value = 320; return 0;
    case MSM_PARAM_CHIP_ID: a->value = 0x03020001; return 0; /* measured; docs/NOTES.md, "Our GPU is 3.2.0.1" */
    case MSM_PARAM_GMEM_SIZE: a->value = 512 << 10; return 0;
    case MSM_PARAM_GMEM_BASE: a->value = 0x100000; return 0; /* as Mesa's drm-shim; the a3xx code doesn't use it */
    case MSM_PARAM_MAX_FREQ: a->value = 128000000; return 0;
    case MSM_PARAM_PRIORITIES: a->value = 1; return 0;
    case MSM_PARAM_FAULTS: a->value = state.problems; return 0;
    default: return fail(EINVAL); /* no time stamps, for example */
    }
}

/* ---- libdrm's functions ---- */
int drmCommandWriteRead(int fd, unsigned long command, void *data, unsigned long size) {
    (void)fd;
    (void)size;
    int result = enter();
    if (result) return result;
    switch (command) {
    case DRM_MSM_GET_PARAM: return get_param(data);
    case DRM_MSM_GEM_NEW: return gem_new(data);
    case DRM_MSM_GEM_INFO: return gem_info(data);
    case DRM_MSM_GEM_CPU_PREP: return cpu_prep(data);
    case DRM_MSM_GEM_CPU_FINI: return 0;
    case DRM_MSM_GEM_SUBMIT: return submit(data);
    case DRM_MSM_WAIT_FENCE: return wait_until(((struct drm_msm_wait_fence *)data)->fence, &((struct drm_msm_wait_fence *)data)->timeout);
    case DRM_MSM_GEM_MADVISE: ((struct drm_msm_gem_madvise *)data)->retained = 1; return 0; /* its pages always stay */
    case DRM_MSM_SUBMITQUEUE_NEW: ((struct drm_msm_submitqueue *)data)->id = 1; return 0;
    case DRM_MSM_SUBMITQUEUE_CLOSE: return 0;
    default: return fail(EINVAL);
    }
}
int drmCommandWrite(int fd, unsigned long command, void *data, unsigned long size) { return drmCommandWriteRead(fd, command, data, size); }

int drmIoctl(int fd, unsigned long request, void *arg) { /* this one returns -1 */
    (void)fd;
    if (request == DRM_IOCTL_GEM_CLOSE) return put_down(((struct drm_gem_close *)arg)->handle) ? -1 : 0;
    errno = EINVAL;
    return -1;
}

drmVersionPtr drmGetVersion(int fd) {
    (void)fd;
    drmVersionPtr v = calloc(1, sizeof *v);
    if (!v) return 0;
    v->version_major = 1;
    v->version_minor = 4; /* buffers have fixed addresses; from 5 on Mesa asks for more than we have */
    v->name = strdup("msm");
    v->name_len = 3;
    return v;
}
void drmFreeVersion(drmVersionPtr v) {
    if (v) free(v->name);
    free(v);
}
int drmGetCap(int fd, uint64_t capability, uint64_t *value) {
    (void)fd;
    (void)capability;
    *value = 0;
    return 0;
}

int drmPrimeFDToHandle(int fd, int prime, uint32_t *handle) {
    (void)fd;
    pthread_mutex_lock(&lock);
    struct buffer *b = prime & TOKEN ? buffer_of((uint32_t)(prime & ~TOKEN)) : 0;
    if (b) b->users++;
    pthread_mutex_unlock(&lock);
    if (!b) return fail(EBADF);
    *handle = (uint32_t)(prime & ~TOKEN);
    return 0;
}
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime) {
    (void)fd;
    (void)handle;
    (void)flags;
    (void)prime;
    return fail(ENOSYS); /* nobody to give it to yet */
}

/* Mesa only calls these when drmGetCap has promised them. */
int drmSyncobjDestroy(int fd, uint32_t handle) { (void)fd; (void)handle; return fail(ENOSYS); }
int drmSyncobjFDToHandle(int fd, int from, uint32_t *handle) { (void)fd; (void)from; (void)handle; return fail(ENOSYS); }
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int file) { (void)fd; (void)handle; (void)file; return fail(ENOSYS); }
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *file) { (void)fd; (void)handle; (void)file; return fail(ENOSYS); }
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count) { (void)fd; (void)handles; (void)count; return fail(ENOSYS); }

/* ---- in place of mmap(), munmap() and lseek() ---- */
void *drmMapBuffer(int fd, uint64_t offset, size_t size) {
    (void)fd;
    void *at = (void *)-1;
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < entries; i++)
        if (buffers[i].pages && buffers[i].users && buffers[i].address == offset && size <= (size_t)buffers[i].pages * PAGE) at = buffers[i].cpu;
    pthread_mutex_unlock(&lock);
    if (at == (void *)-1) errno = EINVAL;
    return at;
}
void drmUnmapBuffer(void *map, size_t size) { /* the piece stays mapped as a whole */
    (void)map;
    (void)size;
}
int drmBufferSize(int fd, uint32_t handle) {
    (void)fd;
    pthread_mutex_lock(&lock);
    struct buffer *b = buffer_of(handle);
    int size = b ? (int)(b->pages * PAGE) : 0;
    pthread_mutex_unlock(&lock);
    return size;
}

/* ---- for the program ---- */
int drmOwnMemory(void *memory, uint32_t bytes) {
    uint32_t address;
    if (!bytes || ((uintptr_t)memory | bytes) & (PAGE - 1) || enter() || kernel_map(memory, bytes, &address)) return -1;
    pthread_mutex_lock(&lock);
    struct buffer *b = new_entry();
    if (b) {
        *b = (struct buffer){.pages = bytes / PAGE, .address = address, .cpu = memory, .job = ended, .users = 1, .own = 1};
        state.buffers++;
    } else kernel_unmap(address);
    int token = b ? TOKEN | (int)(b - buffers + 1) : -1;
    pthread_mutex_unlock(&lock);
    return token;
}
void drmForget(int prime) { put_down((uint32_t)(prime & ~TOKEN)); }

void drmAwaitJobs(void) {
    pthread_mutex_lock(&lock);
    uint32_t number = last;
    pthread_mutex_unlock(&lock);
    while (wait_for(number, 1000000) == -ETIMEDOUT) {}
}

void drmState(struct drm_state *to) {
    pthread_mutex_lock(&lock);
    *to = state;
    pthread_mutex_unlock(&lock);
}
