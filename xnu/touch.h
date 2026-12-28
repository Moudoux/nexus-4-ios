#pragma once
/* What the kernel's touch driver (touch.c) and the program that reads it (user/touchd.c) agree on. */
#include <stdint.h>
#define FINGERS 5
#define TOUCH_WIDTH 1536
#define TOUCH_HEIGHT 2560
#define LOG_LINE 128 /* kern.n4log takes exactly this many bytes */
#define TOUCH_TICKS_PER_MS 6750u
#define BUTTON_CHANGES 16u
enum { BUTTON_POWER = 1, BUTTON_UP = 2, BUTTON_DOWN = 4 };
struct touch_state { /* kern.n4touch */
    uint32_t sequence, count;
    struct { uint16_t down, x, y; } finger[FINGERS];
    uint32_t ticks;                 /* now, 6.75 MHz */
    uint32_t changes;               /* of the buttons, since the start */
    uint8_t buttons[BUTTON_CHANGES]; /* what was pressed after each: change number n is in n % BUTTON_CHANGES */
};
