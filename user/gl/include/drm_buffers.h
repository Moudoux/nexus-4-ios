#pragma once
/* In place of mmap(), munmap() and lseek() on libdrm's files, for Mesa in iOS (mesa-ios.patch). In drm.c. */
#include <stddef.h>
#include <stdint.h>
void *drmMapBuffer(int fd, uint64_t offset, size_t size);
void drmUnmapBuffer(void *map, size_t size);
int drmBufferSize(int fd, uint32_t handle);
