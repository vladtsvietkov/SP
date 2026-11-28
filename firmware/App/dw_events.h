#ifndef DEWWINDOW_EVENTS_H
#define DEWWINDOW_EVENTS_H
#include "qpc.h"
#include <stdint.h>
#include "episode.h"
#include "sd_async.h"
enum DwSignals {
    NTC_VALUE_SIG = Q_USER_SIG, DHT_VALUE_SIG, BMP_VALUE_SIG, MAX_PUB_SIG,
    SAMPLE_SIG, ADC_DONE_SIG, SAMPLE_TIMEOUT_SIG, OUTPUT_SIG,
    UART_LINE_SIG, UART_EMPTY_SIG, LIVE_SIG, DHT_WAKE_SIG, DHT_DONE_SIG,
    BMP_WAKE_SIG, I2C_DONE_SIG, STORE_SIG, STORE_DONE_SIG, SPI_DONE_SIG,
    SNAPSHOT_SIG, STATE_SIG, SD_WAKE_SIG, STORE_LOG_SIG, CONTROLLER_QUERY_SIG,
    I2C_STEP_SIG, STATUS_VALUE_SIG, SENSOR_STATS_SIG
};
typedef struct {
    QEvt super;
    uint32_t started_us, completed_us, ms, planned_ms, missed;
    int32_t first, second;
    uint16_t raw;
    uint8_t kind, error;
    uint8_t bytes[24];
} SensorEvt;
typedef struct { QEvt super; uint32_t lf_us; char text[64]; } CommandEvt;
typedef struct {
    QEvt super;
    uint32_t ms, sampled[3];
    int32_t surface_cC, air_dC, humidity_dPct, bmp_dC, pressure_Pa;
    int32_t dew_cC, margin_cC, mixing_cg_kg;
    uint32_t errors[3];
    uint8_t valid, condition;
} SnapshotEvt;
typedef struct { SnapshotEvt values; uint32_t lf_us; } StatusEvt;
typedef struct {
    uint64_t duration_sum,gap_sum;
    uint32_t n,duration_min,duration_max,gap_min,gap_max,last_us,first_ms,errors,missed,late_ms;
} SensorStats;
typedef struct { QEvt super; SensorStats values; uint8_t kind; } SensorStatsEvt;
typedef struct { QEvt super; dw_episode episode; uint32_t requested_us,generation; } StoreEvt;
typedef struct {
    QEvt super;
    uint32_t id,ms,us,sequence,sector;
    uint8_t flags,ok,ready,error;
} StoreReplyEvt;
extern QActive * const AO_Ntc;
extern QActive * const AO_Controller;
extern QActive * const AO_Output;
extern QActive * const AO_Dht;
extern QActive * const AO_Bmp;
void dw_ao_start(void);
void dw_adc_begin(void);
void dw_adc_cancel(void);
int dw_uart_write(char const *, unsigned);
uint32_t dw_now_us(void);
uint32_t dw_now_ms(void);
static inline int32_t dw_centi(float value) {
    return (int32_t)(value*100.0f+(value<0?-0.5f:0.5f));
}
void dw_bsp_prepare(void);
void dw_bsp_report(char *, unsigned, unsigned);
void dw_bsp_clock(char *,unsigned);
void dw_uart_counts(uint32_t values[3]);
void dw_dht_low(void);
void dw_dht_release(void);
void dw_dht_cancel(void);
void dw_i2c_begin(uint8_t reg, uint8_t const *data, unsigned n, int read);
void dw_i2c_cancel(void);
int dw_i2c_lines_ready(void);
void dw_i2c_fault(unsigned on);
void dw_i2c_prepare(void);
void dw_i2c_service(void);
void dw_led(unsigned on);
void dw_eval_marker(unsigned on);
void dw_adc_marker(unsigned on);
int dw_spi_begin(dw_sd_action const *,uint32_t ticket);
void dw_spi_cancel(void);
void dw_write_marker(unsigned on);
void dw_driver_counts(uint32_t values[4]);
#endif
