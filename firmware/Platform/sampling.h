#ifndef DEWWINDOW_SAMPLING_H
#define DEWWINDOW_SAMPLING_H
#include "sensors.h"
#include "sd.h"
void sample_init(void);
void sample_dht_irq(void);
void sample_bmp_fault(int nack);
dw_error sample_ntc(float *surface);
dw_error sample_bmp(int32_t *temperature, int32_t *pressure);
dw_error sample_dht(int32_t *temperature, int32_t *humidity);
extern dw_sd sample_card;
#endif
