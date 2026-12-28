#pragma once
/* For programs that use Mesa; the functions Mesa itself calls are libdrm's. */
#include <stdint.h>
/* Lets the GPU draw into whole pages of the program's own memory. What comes out goes into a winsys_handle of the type
 * WINSYS_HANDLE_TYPE_FD, or is -1. Mesa's resource then holds it; drmForget lets go of ours. */
int drmOwnMemory(void *memory, uint32_t bytes);
void drmForget(int prime);
/* After glFinish(), before the program looks at its own memory. Mesa can see by itself that the GPU is done, and then doesn't ask
 * the kernel part; but only that throws out what the processor's cache holds from before. */
void drmAwaitJobs(void);
/* How jobs have ended so far, and what is taken of the memory. */
struct drm_state { uint32_t jobs, lists, problems, first_problem, wrong, buffers, bytes, most_bytes, refused, late; };
void drmState(struct drm_state *state);
