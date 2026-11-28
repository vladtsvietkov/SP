#include "sampling.h"
#include "board.h"
#include "gpio_i2c.h"
#include "FreeRTOS.h"
#include "task.h"

static bmp180 baro;
static int fault_nack;

static dw_error read_reg(void *ctx, uint8_t addr, uint8_t reg, uint8_t *buf, size_t n)
{
    (void)ctx;
    return gpio_i2c_read(fault_nack ? 0x76 : addr, reg, buf, n);
}

static dw_error write_reg(void *ctx, uint8_t addr, uint8_t reg, const uint8_t *buf, size_t n)
{
    (void)ctx;
    return gpio_i2c_write(fault_nack ? 0x76 : addr, reg, buf, n);
}

static void wait_ms(void *ctx, uint32_t ms) {
    (void)ctx;
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
        vTaskDelay(pdMS_TO_TICKS(ms) + 1u);
    else HAL_Delay(ms);
}

void sample_init(void) {
    gpio_i2c_init();
    HAL_NVIC_SetPriority(EXTI4_15_IRQn,0,0);
    HAL_NVIC_EnableIRQ(EXTI4_15_IRQn);
}
void sample_bmp_fault(int nack) {
    if (fault_nack != nack) { fault_nack = nack; baro.ready = 0; }
}

dw_error sample_bmp(int32_t *temperature, int32_t *pressure)
{
    if (!baro.ready) {
        dw_bus bus = {0, read_reg, write_reg, wait_ms};
        dw_error e = bmp_init(&baro, bus);
        if (e) return e;
    }
    return bmp_read(&baro, temperature, pressure);
}

dw_error sample_ntc(float *surface)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (HAL_ADC_Start(&hadc1) != HAL_OK) return DW_TIMEOUT;
        HAL_StatusTypeDef status = HAL_ADC_PollForConversion(&hadc1, 5);
        if (status == HAL_OK) sum += HAL_ADC_GetValue(&hadc1);
        HAL_ADC_Stop(&hadc1);
        if (status != HAL_OK) return DW_TIMEOUT;
    }
    return ntc_decode((uint16_t)(sum / 8), surface);
}

static volatile uint8_t dht_frame[5], dht_highs, dht_rising, dht_active, dht_lost;
static volatile uint16_t dht_rise_us;

/* No kernel API is called at this priority. The edge timestamps remain short
   unsigned16 TIM3 intervals, independent of the long-run clock extension. */
void sample_dht_irq(void)
{
    uint32_t rising=EXTI->RPR1 & GPIO_PIN_6;
    uint32_t falling=EXTI->FPR1 & GPIO_PIN_6;
    if (rising) EXTI->RPR1=GPIO_PIN_6;
    if (falling) EXTI->FPR1=GPIO_PIN_6;
    if (!dht_active) return;
    uint16_t stamp=board_us();
    if (rising && falling) { dht_lost=1; return; }
    if (rising) { dht_rise_us=stamp; dht_rising=1; }
    if (falling && dht_rising) {
        dht_rising=0;
        unsigned n=dht_highs;
        if (n && n<=40) {
            unsigned byte=(n-1u)/8u;
            dht_frame[byte]=(uint8_t)((dht_frame[byte]<<1) |
                ((uint16_t)(stamp-dht_rise_us)>50));
        }
        if (n<41) dht_highs=n+1;
    }
}

dw_error sample_dht(int32_t *temperature, int32_t *humidity)
{
    uint8_t frame[5] = {0};
    GPIO_InitTypeDef g = {0};
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_6, GPIO_PIN_RESET);
    g.Pin = GPIO_PIN_6; g.Mode = GPIO_MODE_OUTPUT_OD; g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &g);
    board_delay_us(1100);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_6, GPIO_PIN_SET);
    dht_highs=dht_rising=dht_lost=0;
    for (unsigned i=0;i<5;i++) dht_frame[i]=0;
    EXTI->RPR1=GPIO_PIN_6; EXTI->FPR1=GPIO_PIN_6;
    dht_active=1;
    g.Mode = GPIO_MODE_IT_RISING_FALLING;
    HAL_GPIO_Init(GPIOA, &g);
    uint16_t started=board_us();
    while (dht_highs<41 && (uint16_t)(board_us()-started)<8000) {}
    EXTI->IMR1 &= ~GPIO_PIN_6;
    dht_active=0;
    if (dht_highs!=41) return DW_TIMEOUT;
    if (dht_lost) return DW_CHECKSUM;
    for (unsigned i=0;i<5;i++) frame[i]=dht_frame[i];
    return dht_decode(frame, temperature, humidity);
}

static uint8_t card_byte(void *ctx, uint8_t b)
{
    (void)ctx;
    uint8_t answer = 255;
    if (HAL_SPI_TransmitReceive(&hspi1, &b, &answer, 1, 20) != HAL_OK) return 255;
    return answer;
}

static void card_select(void *ctx, int high)
{
    (void)ctx;
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_0, high ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static uint32_t card_ms(void *ctx) { (void)ctx; return HAL_GetTick(); }
dw_sd sample_card = {0, card_byte, card_select, card_ms, 0};
