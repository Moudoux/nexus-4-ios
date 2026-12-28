#pragma once
#include "touch.h"
/* The light behind the screen. iOS's display driver (display.c) says when it is wanted, a thread of light.c does it. */
void light_start(void);
void light_want(int on);
void light_give(struct touch_state *to); /* no fingers while the screen is dark */
/* light_end and light_report: storage.h */
