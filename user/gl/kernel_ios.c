/* The way from drm.c to the GPU's kernel part (xnu/gpu_client.c), through IOKit. As in gputest.c, the driver is found by going
 * through the registry, because it isn't registered. */
#include <stddef.h>
#include "gpu_abi.h"
#include "kernel.h"

typedef uint32_t port;
extern port mach_task_self_;
int IORegistryCreateIterator(port, const char *, uint32_t, port *);
port IOIteratorNext(port);
int IOObjectConformsTo(port, const char *);
int IOObjectRelease(port);
int IOServiceOpen(port, port, uint32_t, port *);
int IOConnectCallMethod(port, uint32_t, const uint64_t *, uint32_t, const void *, size_t, uint64_t *, uint32_t *, void *, size_t *);
int IOConnectMapMemory(port, uint32_t, port, uintptr_t *, uint32_t *, uint32_t);
#define WRITE_COMBINED 0x401u /* anywhere, and past the cache */

static port gpu;

static int call(uint32_t which, const uint64_t *in, uint32_t ins, const void *data, size_t bytes, uint64_t *out, uint32_t outs) {
    return IOConnectCallMethod(gpu, which, in, ins, data, bytes, out, &outs, 0, 0);
}

int kernel_enter(uint32_t *slice, uint32_t *bytes, void **cpu) {
    port all, one, found = 0;
    int result = IORegistryCreateIterator(0, "IOService", 1, &all);
    if (result) return result;
    while (!found && (one = IOIteratorNext(all))) {
        if (IOObjectConformsTo(one, GPU_CLASS)) found = one;
        else IOObjectRelease(one);
    }
    IOObjectRelease(all);
    if (!found) return -1;
    if ((result = IOServiceOpen(found, mach_task_self_, 0, &gpu))) return result;
    uint64_t info[INFO_COUNT] = {0};
    if ((result = call(GPU_INFO, 0, 0, 0, 0, info, INFO_COUNT))) return result;
    if (info[INFO_VERSION] != GPU_VERSION) return -2;
    uintptr_t at = 0;
    *slice = (uint32_t)info[INFO_SLICE];
    if ((result = IOConnectMapMemory(gpu, GPU_MEMORY, mach_task_self_, &at, bytes, WRITE_COMBINED))) return result;
    *cpu = (void *)at;
    return *bytes == info[INFO_SLICE_BYTES] ? 0 : -3;
}

int kernel_submit(const struct gpu_list *lists, uint32_t count, uint32_t *number) {
    uint64_t out = 0;
    int result = call(GPU_SUBMIT_LISTS, 0, 0, lists, count * sizeof *lists, &out, 1);
    *number = (uint32_t)out;
    return result;
}

int kernel_wait(uint32_t number, uint32_t ms, uint32_t *problem, uint32_t *wrong) {
    uint64_t out[2] = {0};
    int result = call(GPU_WAIT, (const uint64_t[]){number, ms}, 2, 0, 0, out, 2);
    *problem = (uint32_t)out[0];
    *wrong = (uint32_t)out[1];
    return result;
}

int kernel_map(void *memory, uint32_t bytes, uint32_t *address) {
    uint64_t out = 0;
    int result = call(GPU_MAP, (const uint64_t[]){(uintptr_t)memory, bytes}, 2, 0, 0, &out, 1);
    *address = (uint32_t)out;
    return result;
}
int kernel_unmap(uint32_t address) { return call(GPU_UNMAP, (const uint64_t[]){address}, 1, 0, 0, 0, 0); }
