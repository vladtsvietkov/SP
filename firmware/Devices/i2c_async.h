#ifndef DEW_I2C_ASYNC_H
#define DEW_I2C_ASYNC_H
#include "sensors.h"
typedef struct {
    void *ctx;
    void (*scl)(void *,int);
    void (*sda)(void *,int);
    int (*get_scl)(void *);
    int (*get_sda)(void *);
} dw_i2c_pins;
typedef struct {
    dw_i2c_pins pins;
    uint32_t began_us, high_us;
    uint8_t state, stage, bit, byte, reg, data[24], length, index, read, address;
    dw_error error;
} dw_i2c_async;
void dw_i2c_init(dw_i2c_async *,dw_i2c_pins);
void dw_i2c_request(dw_i2c_async *,uint8_t reg,uint8_t const *,unsigned,int read,uint32_t now);
/* One bounded electrical transition per dispatch; 1 means completion. */
int dw_i2c_tick(dw_i2c_async *,uint32_t now);
#endif
