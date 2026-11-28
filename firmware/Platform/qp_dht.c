#include "dw_events.h"
#include "board.h"
#include "sensors.h"
/* IRQ-only capture context. Priority0 records edges; deferred priority3 copies
 * the finished frame into an immutable event. No kernel call at priority0. */
static volatile uint8_t frame[5],highs,rising,active,lost;
static volatile uint16_t rise_us;
volatile uint32_t dw_dht_irq_count;
void dw_dht_low(void) {
    GPIO_InitTypeDef g={0};
    EXTI->IMR1&=~GPIO_PIN_6;
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_6,GPIO_PIN_RESET);
    g.Pin=GPIO_PIN_6; g.Mode=GPIO_MODE_OUTPUT_OD;g.Pull=GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA,&g);
}
void dw_dht_release(void) {
    GPIO_InitTypeDef g={0};
    highs=rising=lost=0;
    for(unsigned i=0;i<5;i++) frame[i]=0;
    active=0;
    HAL_GPIO_WritePin(GPIOA,GPIO_PIN_6,GPIO_PIN_SET);
    /* Discard the master's release edge before enabling capture. Trigger bits
     * remain configured after the first frame even while IMR is masked. */
    EXTI->RPR1=GPIO_PIN_6;EXTI->FPR1=GPIO_PIN_6;
    active=1;
    g.Pin=GPIO_PIN_6;g.Mode=GPIO_MODE_IT_RISING_FALLING;g.Pull=GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA,&g);
}
void dw_dht_cancel(void) { EXTI->IMR1&=~GPIO_PIN_6;active=0; }
void sample_dht_irq(void) {
    dw_dht_irq_count++;
    uint32_t r=EXTI->RPR1&GPIO_PIN_6,f=EXTI->FPR1&GPIO_PIN_6;
    if(r)EXTI->RPR1=GPIO_PIN_6;
    if(f)EXTI->FPR1=GPIO_PIN_6;
    if(!active)return;
    uint16_t stamp=board_us();
    if(r&&f){lost=1;return;}
    if(r){rise_us=stamp;rising=1;}
    if(f&&rising){
        rising=0;unsigned n=highs;
        if(n&&n<=40){unsigned byte=(n-1u)/8u;frame[byte]=(uint8_t)((frame[byte]<<1)|((uint16_t)(stamp-rise_us)>50));}
        if(n<41)highs=n+1;
        if(highs==41){active=0;EXTI->IMR1&=~GPIO_PIN_6;NVIC_SetPendingIRQ(TIM14_IRQn);}
    }
}
void TIM14_IRQHandler(void) {
    BaseType_t wake=pdFALSE;
    SensorEvt *e;
    Q_NEW_X_FROM_ISR(e,SensorEvt,0,DHT_DONE_SIG);
    if(e){
        for(unsigned i=0;i<5;i++)e->bytes[i]=frame[i];
        e->error=lost?DW_CHECKSUM:DW_OK;
        QACTIVE_POST_X_FROM_ISR(AO_Dht,&e->super,0,&wake,0);
    }
    portYIELD_FROM_ISR(wake);
}
