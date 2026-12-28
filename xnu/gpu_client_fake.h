#pragma once
/* In place of the kernel's functions, for gpu_client.c without iOS: written in gpu_client_test.c. */
#include <stdint.h>
#include "board.h"
void *lock_new(void);
void lock_take(void *lock);
void lock_give(void *lock);
int assert_wait_timeout(volatile void *event, int how, u32 interval, u32 unit);
int thread_block(void *next);
int thread_wakeup(volatile void *event, int only_one, int result);
void *current_task(void);
void *memory_at(u32 physical, u32 bytes, u32 direction);
void *memory_of(uint64_t address, uint64_t bytes, u32 direction, void *task);
int set_property(void *object, const char *name, const char *value);
int terminate(void *object, u32 options);
void register_service(void *object, u32 options);
void __attribute__((noreturn)) panic(const char *f, ...);
void flush_whole_cache(void);
void flush_page(u32 physical);
static inline u32 watch_begin(void) { return 0; }
static inline u32 watch_end(u32 watch) { (void)watch; return 0; }
