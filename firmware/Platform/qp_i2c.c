#include "dw_events.h"
#include "board.h"
#include "i2c_async.h"
#include <string.h>
/* Only BMP calls this transport. Each self-event executes one GPIO phase,
 * returns from RTC, and permits higher-priority sensor/control preemption.
 * TIM3 remains the unchanged 1MHz timestamp source, not an IRQ dispatcher. */
static dw_i2c_async bus;
static uint16_t generation;
static uint8_t active;
volatile uint32_t dw_i2c_step_count;
static QEvt const step=QEVT_INITIALIZER(I2C_STEP_SIG);
static void pin(unsigned bit,int release){
    GPIOB->BSRR=1U<<(bit+16U);
    uint32_t mode=GPIOB->MODER&~(3U<<(bit*2U));
    GPIOB->MODER=mode|(release?0U:1U<<(bit*2U));
}
static void scl(void *ctx,int v){(void)ctx;pin(8,v);}
static void sda(void *ctx,int v){(void)ctx;pin(9,v);}
static int get_scl(void *ctx){(void)ctx;return !!(GPIOB->IDR&GPIO_PIN_8);}
static int get_sda(void *ctx){(void)ctx;return !!(GPIOB->IDR&GPIO_PIN_9);}
void dw_i2c_prepare(void){
    GPIOB->OTYPER|=GPIO_PIN_8|GPIO_PIN_9;
    GPIOB->PUPDR=(GPIOB->PUPDR&~(15U<<16))|(5U<<16);
    dw_i2c_pins pins={0,scl,sda,get_scl,get_sda};dw_i2c_init(&bus,pins);
    scl(0,1);sda(0,1);TIM3->DIER&=~TIM_DIER_CC1IE;TIM3->CCER&=~TIM_CCER_CC1E;
}
void dw_i2c_begin(uint8_t reg,uint8_t const *data,unsigned n,int read){
    generation++;active=1;
    dw_i2c_request(&bus,reg,data,n,read,dw_now_us());
    QACTIVE_POST(AO_Bmp,&step,0);
}
void dw_i2c_cancel(void){active=0;scl(0,1);sda(0,1);}
int dw_i2c_lines_ready(void){return get_scl(0) && get_sda(0);}
void dw_i2c_fault(unsigned on){bus.address=on?0x76:0x77;}
void dw_i2c_service(void){
    if(!active)return;
    dw_i2c_step_count++;
    if(!dw_i2c_tick(&bus,dw_now_us())){QACTIVE_POST(AO_Bmp,&step,0);return;}
    active=0;SensorEvt *e=Q_NEW(SensorEvt,I2C_DONE_SIG);
    e->raw=generation;e->error=bus.error;memcpy(e->bytes,bus.data,bus.length);
    QACTIVE_POST(AO_Bmp,&e->super,0);
}
