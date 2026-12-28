#pragma once
/* What drm.c wants of the GPU's kernel part: kernel_ios.c asks the real one, tools/analysis/mesa_kernel.c pretends on this computer.
 * All return 0 or an error of theirs. */
#include <stdint.h>
#include "gpu_abi.h"
int kernel_enter(uint32_t *slice, uint32_t *bytes, void **cpu); /* the program's piece of GPU memory */
int kernel_submit(const struct gpu_list *lists, uint32_t count, uint32_t *number);
int kernel_wait(uint32_t number, uint32_t ms, uint32_t *problem, uint32_t *wrong); /* not 0: the job ended too long ago */
int kernel_map(void *memory, uint32_t bytes, uint32_t *address); /* the program's own pages, for the GPU */
int kernel_unmap(uint32_t address);
