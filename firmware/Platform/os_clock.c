#include "board.h"
#include "os_clock.h"
#include "FreeRTOS.h"
#include "task.h"

extern __IO uint32_t uwTick;
extern void xPortSysTickHandler(void);
static uint32_t last_us;
static uint16_t kernel_divider;
volatile uint32_t dw_tick_count, dw_tick_total_us, dw_tick_max_us;
volatile uint32_t dw_clock_clamps;
__attribute__((weak)) void dw_tick_signal(void) {}

/* The HAL timebase remains 1 kHz in both kernel tick configurations.
   Fine timestamps use the same SysTick phase snapshot as the Lab3 baseline;
   native GPIO/VCD independently validates the resulting intervals. */
uint32_t dw_clock_us(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    uint32_t ms = uwTick, value = SysTick->VAL;
    if (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) {
        ms++;
        value = SysTick->VAL;
    }
    uint32_t reload = SysTick->LOAD;
    uint32_t phase = value && value <= reload ? (reload - value) / 48u : 0;
    uint32_t result = ms * 1000u + phase;
    if ((int32_t)(result - last_us) < 0) {
        result = last_us;
        dw_clock_clamps++;
    }
    last_us = result;
    __set_PRIMASK(mask);
    return result;
}

void dw_clock_start(void)
{
    last_us = uwTick * 1000u;
    kernel_divider = 0;
}

uint32_t HAL_GetTick(void)
{
    return uwTick;
}

void vPortSetupTimerInterrupt(void)
{
    SysTick->CTRL = 0;
    SysTick->VAL = 0;
    SysTick->LOAD = SystemCoreClock / 1000u - 1u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk |
                    SysTick_CTRL_ENABLE_Msk;
}

void dw_systick(void)
{
    HAL_IncTick();
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) return;
    if (++kernel_divider < 1000u / configTICK_RATE_HZ) return;
    kernel_divider = 0;
    uint16_t start = TIM3->CNT;
    GPIOC->BSRR = GPIO_PIN_6;
    dw_tick_signal();
    xPortSysTickHandler();
    dw_tick_count++;
    uint32_t dt = (uint16_t)(TIM3->CNT - start);
    dw_tick_total_us += dt;
    if (dt > dw_tick_max_us) dw_tick_max_us = dt;
    GPIOC->BSRR = (uint32_t)GPIO_PIN_6 << 16;
}
