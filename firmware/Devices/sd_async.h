#ifndef DEW_SD_ASYNC_H
#define DEW_SD_ASYNC_H
#include <stdint.h>
enum { DW_SD_INIT, DW_SD_READ, DW_SD_WRITE };
typedef struct {
    uint8_t tx[24], length;
    int8_t cs; /* -1 unchanged, 0 selected, 1 deselected */
    uint16_t delay_ms;
} dw_sd_action;
typedef struct {
    uint8_t state,operation,context,command,high_capacity,response,tries,error,success;
    uint16_t offset;
    uint32_t argument,began,wait_since,sector;
    uint8_t *block; /* borrowed only by the owner; ISR receives copied chunks */
} dw_sd_async;
void dw_sd_begin(dw_sd_async *,unsigned operation,uint32_t sector,uint8_t *,uint32_t now);
/* Each completion computes one bounded next transfer; no waits or device IO. */
int dw_sd_advance(dw_sd_async *,uint32_t now,uint8_t const *rx,unsigned n,dw_sd_action *);
#endif
