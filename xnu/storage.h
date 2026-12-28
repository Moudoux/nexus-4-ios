#pragma once
#include <stdint.h>
/* From shim.c */
void put(const char *s);
void put_number(uint32_t v);
void put_hex(uint32_t v);
uint32_t dgt(void); /* 6.75 MHz */
void drivers_run(void); /* code outside shim.c can run now */
void screen_release(void); /* no more text on the screen */
/* From caches.c */
void cache_report(void);
void flush_whole_cache(void);
void flush_page(uint32_t physical);
/* From display.c */
#define MDP_LINE 107u /* GIC_SPI_START + 75: mako-kernel's irqs-8064.h:120 */
void display_report(void);
void display_irq(void);
void display_end(void); /* the last picture into the buffers */
/* From storage.c */
void storage_report(void);
/* From touch.c */
void touch_start(void);
void touch_report(void);
/* From light.c */
void light_end(void); /* from the timer interrupt, shortly before a run ends: on, and it stays on */
void light_report(void);
/* From speed.c */
void speed_report(void);
void speed_tick(void);
void speed_up(void);
void speed_state(void);
void speed_test_start(void);
/* From processes.c */
void processes_sample(const uint32_t *regs);
void processes_caller(uint32_t back, const uint32_t *frame);
void processes_report(int all);
uint32_t process_now(void);          /* the running one's number */
uint32_t watch_begin(void);          /* from here on, count the samples in which another thread runs */
uint32_t watch_end(uint32_t watch);  /* how many there were: about one for each ms */
