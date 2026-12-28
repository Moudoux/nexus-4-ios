#pragma once
/* What the kernel's touch driver (touch.c) and the program that reads it (user/touchd.c) agree on. */
#include <stdint.h>
#define FINGERS 5
#define TOUCH_WIDTH 1536
#define TOUCH_HEIGHT 2560
#define LOG_LINE 128 /* kern.n4log takes exactly this many bytes */
struct touch_state { /* kern.n4touch */
    uint32_t sequence, count;
    struct { uint16_t down, x, y; } finger[FINGERS];
};
