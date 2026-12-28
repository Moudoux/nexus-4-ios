#pragma once
#include <stdint.h>
#include "touch.h"
/* From touch.c: the power chip's registers. No lock: only for the one thread that has them (see buttons_start). -1: no answer. */
int pmic_read(uint32_t reg);
int pmic_write(uint32_t reg, uint32_t value);
/* From buttons.c */
void buttons_start(void); /* the touch thread calls it after its own last use of the power chip */
void buttons_report(void);
void buttons_give(struct touch_state *to);
