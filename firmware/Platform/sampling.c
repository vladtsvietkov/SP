#include "sampling.h"
#include "board.h"
#include "gpio_i2c.h"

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

static void wait_ms(void *ctx, uint32_t ms) { (void)ctx; HAL_Delay(ms); }

void sample_init(void) { gpio_i2c_init(); }
void sample_bmp_fault(int nack) { fault_nack = nack; baro.ready = 0; }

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

static int wait_level(int level, uint16_t limit)
{
    uint16_t start = board_us();
    while ((int)HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_6) != level)
        if ((uint16_t)(board_us() - start) > limit) return 0;
    return 1;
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
    g.Mode = GPIO_MODE_INPUT;
    HAL_GPIO_Init(GPIOA, &g);
    if (!wait_level(0, 120) || !wait_level(1, 120) || !wait_level(0, 120))
        return DW_TIMEOUT;
    for (unsigned i = 0; i < 40; i++) {
        if (!wait_level(1, 100)) return DW_TIMEOUT;
        uint16_t start = board_us();
        if (!wait_level(0, 120)) return DW_TIMEOUT;
        frame[i / 8] = (uint8_t)((frame[i / 8] << 1) |
                                ((uint16_t)(board_us() - start) > 50));
    }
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
