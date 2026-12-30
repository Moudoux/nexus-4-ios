#pragma once
/* From battery.c */
void battery_start(void);          /* buttons.c, when the power chip is its own: shows the registers, starts the thread that tells iOS */
void battery_step(void);           /* buttons.c, once each round: a few transfers, never a wait */
void battery_parent_is(void *service); /* gpu_client.c: iOS's battery service hangs on this one, as in 5420Xnu */
void battery_report(void);
