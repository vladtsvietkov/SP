#ifndef DEWWINDOW_OS_CLOCK_H
#define DEWWINDOW_OS_CLOCK_H
#include <stdint.h>
void dw_clock_start(void);
uint32_t dw_clock_us(void);
void dw_systick(void);
extern volatile uint32_t dw_tick_count, dw_tick_total_us, dw_tick_max_us;
extern volatile uint32_t dw_clock_clamps;
#endif
