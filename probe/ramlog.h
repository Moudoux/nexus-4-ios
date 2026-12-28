#ifndef RAMLOG_H
#define RAMLOG_H
#include <stdint.h>
/* The stock kernel's RAM console (drivers/staging/android/persistent_ram.c),
 * which a Linux started afterwards shows as /proc/last_kmsg. */
#define RAMLOG_REGION (124 * 1024 * 2) /* LGE_RAM_CONSOLE_SIZE */
#define RAMLOG_RESERVED (1024 * 1024)  /* LGE_PERSISTENT_RAM_SIZE */
void ramlog_init(void *region);
void ramlog_write(const char *s, uint32_t n);
void ramlog_sync(void);
#endif
