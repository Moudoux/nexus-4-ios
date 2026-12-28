/* Tests user/gl/drm.c by itself, with the pretended kernel part (mesa_drm_test.sh). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <xf86drm.h>
#include "msm_drm.h"
#include "drm_buffers.h"
#include "drm_program.h"
#include "mesa_kernel.h"

#define MB (1u << 20)
static void need_(int good, const char *what, int line) {
    if (good) return;
    printf("RESULT: FAILED: line %d: %s\n", line, what);
    exit(1);
}
#define need(good) need_(good, #good, __LINE__)

static uint32_t new_buffer(uint64_t size) {
    struct drm_msm_gem_new a = {.size = size, .flags = MSM_BO_WC};
    return drmCommandWriteRead(0, DRM_MSM_GEM_NEW, &a, sizeof a) ? 0 : a.handle;
}
static uint32_t address_of(uint32_t handle) {
    struct drm_msm_gem_info a = {.handle = handle, .info = MSM_INFO_GET_IOVA};
    return drmCommandWriteRead(0, DRM_MSM_GEM_INFO, &a, sizeof a) ? 0 : (uint32_t)a.value;
}
static int drop(uint32_t handle) { return drmIoctl(0, DRM_IOCTL_GEM_CLOSE, &(struct drm_gem_close){.handle = handle}); }
static uint32_t *cpu_of(uint32_t handle, uint32_t size) { return drmMapBuffer(0, address_of(handle), size); }
static int submit(const uint32_t *handles, uint32_t bos, uint32_t lists, uint32_t *fence) {
    struct drm_msm_gem_submit_bo b[8] = {{0}};
    static struct drm_msm_gem_submit_cmd c[600];
    for (uint32_t i = 0; i < bos; i++) b[i] = (struct drm_msm_gem_submit_bo){.flags = MSM_SUBMIT_BO_READ, .handle = handles[i]};
    for (uint32_t i = 0; i < lists; i++) c[i] = (struct drm_msm_gem_submit_cmd){.type = MSM_SUBMIT_CMD_BUF, .submit_offset = i * 4, .size = 4};
    struct drm_msm_gem_submit a = {.flags = MSM_PIPE_3D0, .nr_bos = bos, .nr_cmds = lists, .bos = (uintptr_t)b, .cmds = (uintptr_t)c, .queueid = 1};
    int result = drmCommandWriteRead(0, DRM_MSM_GEM_SUBMIT, &a, sizeof a);
    if (fence) *fence = a.fence;
    return result;
}
static int wait(uint32_t fence, int ms) {
    struct drm_msm_wait_fence a = {.fence = fence, .queueid = 1};
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    a.timeout = (struct drm_msm_timespec){now.tv_sec + ms / 1000, now.tv_nsec + ms % 1000 * 1000000};
    return drmCommandWrite(0, DRM_MSM_WAIT_FENCE, &a, sizeof a);
}
static struct drm_state state(void) {
    struct drm_state s;
    drmState(&s);
    return s;
}

int main(void) {
    pretended.plain_lists = 1;
    drmVersionPtr version = drmGetVersion(0);
    need(!strcmp(version->name, "msm") && version->version_major == 1);
    drmFreeVersion(version);

    uint32_t a = new_buffer(5000), b = new_buffer(4096);
    need(a && b && a != b && address_of(b) == address_of(a) + 8192);
    need(!cpu_of(a, 8192)[0] && !cpu_of(a, 8192)[2047]); /* empty, although the memory wasn't */
    need(cpu_of(a, 8193) == MAP_FAILED && drmMapBuffer(0, 0x1000, 4096) == MAP_FAILED);
    need(drmBufferSize(0, a) == 8192 && !new_buffer(0));

    /* closed while its job runs: its pages stay away from others until the job has ended */
    uint32_t fence, old = address_of(a);
    cpu_of(a, 4096)[0] = 0x80000000;
    need(!submit((uint32_t[]){a, b}, 2, 1, &fence));
    need(!drop(a) && !address_of(a) && drop(a) == -1 && errno == EINVAL);
    uint32_t c = new_buffer(8192);
    need(c && address_of(c) != old && state().late == 1);
    need(wait(fence, 0) == -ETIMEDOUT);
    struct drm_msm_gem_cpu_prep prep = {.handle = b, .op = MSM_PREP_READ | MSM_PREP_NOSYNC};
    need(drmCommandWrite(0, DRM_MSM_GEM_CPU_PREP, &prep, sizeof prep) == -EBUSY);
    prep.handle = c; /* not part of the job */
    need(!drmCommandWrite(0, DRM_MSM_GEM_CPU_PREP, &prep, sizeof prep));
    need(!wait(fence, 100));
    prep.handle = b;
    need(!drmCommandWrite(0, DRM_MSM_GEM_CPU_PREP, &prep, sizeof prep));
    uint32_t d = new_buffer(8192);
    need(address_of(d) == old && !cpu_of(d, 4096)[0]);

    pretended.slow = 1; /* the time that waiting may take */
    need(!submit(&b, 1, 1, &fence));
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    need(wait(fence, 30) == -ETIMEDOUT);
    clock_gettime(CLOCK_MONOTONIC, &to);
    need((to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000 >= 29);
    pretended.slow = 0;
    need(!wait(fence, 100) && wait(fence + 1, 0) == -EINVAL); /* a job that doesn't exist */

    /* the next job ends the one before */
    uint32_t first, second;
    need(!submit(&c, 1, 1, &first) && !submit(&b, 1, 1, &second) && second == first + 1);
    need(!wait(first, 0) && wait(second, 0) == -ETIMEDOUT && !wait(second, 100));
    for (uint32_t i = 0; i < 100; i++) need(!submit(&b, 1, 1, 0));
    need(!wait(first, 0)); /* longer ago than the kernel part remembers */

    /* lists */
    uint32_t before = pretended.lists;
    need(!submit(&b, 1, 512, &fence) && pretended.lists == before + 512 && !wait(fence, 100));
    need(submit(&b, 1, 513, 0) == -EINVAL && submit(&b, 1, 0, 0) == -EINVAL);
    need(submit((uint32_t[]){b, 999}, 2, 1, 0) == -EINVAL && submit(&(uint32_t){0}, 1, 1, 0) == -EINVAL);

    /* full */
    need(!drop(b) && !drop(c) && !drop(d));
    need(state().bytes == 0 && state().buffers == 0);
    uint32_t most = new_buffer(56 * MB);
    need(most && !new_buffer(4096) && errno == ENOMEM && !new_buffer(57 * MB) && state().refused == 1);
    need(!submit(&most, 1, 1, 0) && !drop(most) && state().bytes == 56 * MB);
    uint32_t after = new_buffer(56 * MB); /* waits until the job lets go of it */
    need(after && !drop(after) && state().bytes == 0);
    uint32_t many[56];
    for (uint32_t i = 0; i < 56; i++) need((many[i] = new_buffer(MB)));
    need(!new_buffer(1));
    for (uint32_t i = 0; i < 56; i += 2) need(!drop(many[i]));
    need(!new_buffer(2 * MB) && errno == ENOMEM); /* only single gaps */
    need(!drop(many[7]) && new_buffer(3 * MB));

    /* the program's own memory */
    void *own = mmap(0, 8 * 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    need(drmOwnMemory((char *)own + 4, 4096) == -1 && drmOwnMemory(own, 100) == -1);
    int token = drmOwnMemory(own, 8 * 4096);
    uint32_t handle = 0;
    need(token >= 0 && !drmPrimeFDToHandle(0, token, &handle) && drmBufferSize(0, handle) == 8 * 4096);
    need(cpu_of(handle, 8 * 4096) == own && drmPrimeFDToHandle(0, 3, &handle) == -EBADF);
    drmForget(token);
    need(address_of(handle)); /* Mesa still has it */
    need(!submit(&handle, 1, 1, &fence) && !drop(handle));
    need(!wait(fence, 100) && !address_of(handle));
    need((token = drmOwnMemory(own, 8 * 4096)) >= 0); /* so it was let go of */
    drmForget(token);
    puts("RESULT: PASSED");
}
