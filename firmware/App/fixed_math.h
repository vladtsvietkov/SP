#ifndef DEWWINDOW_FIXED_MATH_H
#define DEWWINDOW_FIXED_MATH_H
#include <stdint.h>
typedef struct { int32_t dew_cC,margin_cC,mixing_cg_kg; } dw_fixed_result;
int dw_fixed_dew(int32_t air_dC,int32_t humidity_dPct,int32_t surface_cC,
                 int32_t pressure_Pa,uint8_t valid,dw_fixed_result *out);
int dw_fixed_ntc(uint16_t raw,int32_t *centi);
#endif
