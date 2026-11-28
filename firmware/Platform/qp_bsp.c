#include "dw_events.h"
#include "board.h"
#include "os_clock.h"
#include <string.h>
extern void dw_ntc_ctor(void), dw_controller_ctor(void), dw_output_ctor(void);
extern void dw_dht_ctor(void), dw_bmp_ctor(void);
static QEvtPtr ntc_queue[8], controller_queue[8], output_queue[8];
static QEvtPtr dht_queue[8], bmp_queue[8];
static StackType_t ntc_stack[160], controller_stack[192], output_stack[256], idle_stack[80];
static StackType_t dht_stack[128], bmp_stack[160];
static StaticTask_t idle_tcb;
static QSubscrList subscribers[MAX_PUB_SIG];
/* Eight blocks reserved from UART admission for sensor/control/IO chains. */
static QF_MPOOL_EL(CommandEvt) event_pool[14];
Q_ASSERT_STATIC(sizeof(SnapshotEvt)<=sizeof(CommandEvt));
Q_ASSERT_STATIC(sizeof(SensorEvt)<=sizeof(CommandEvt));
Q_ASSERT_STATIC(sizeof(StatusEvt)<=sizeof(CommandEvt));
Q_ASSERT_STATIC(sizeof(SensorStatsEvt)<=sizeof(CommandEvt));
static uint8_t tx[512];
static volatile unsigned tx_in, tx_out;
static char rx[64];
static unsigned rx_n;
static uint8_t rx_overflow;
static volatile uint32_t ore, rx_drop, pool_drop;
#if DW_DIAGNOSTIC == 28
static struct {
    unsigned reads, parity, framing, noise, overrun;
    uint8_t data[16], flags[16];
    volatile uint8_t done;
} rx_diag;

static void record_rx_flags(uint32_t flags) {
    rx_diag.parity += !!(flags & USART_ISR_PE);
    rx_diag.framing += !!(flags & USART_ISR_FE);
    rx_diag.noise += !!(flags & USART_ISR_NE);
    rx_diag.overrun += !!(flags & USART_ISR_ORE);
}

static void record_rx_byte(uint8_t byte, uint32_t flags) {
    unsigned index = rx_diag.reads++;
    if (index < sizeof(rx_diag.data)) {
        rx_diag.data[index] = byte;
        rx_diag.flags[index] = flags & (USART_ISR_PE | USART_ISR_FE | USART_ISR_NE | USART_ISR_ORE);
    }
    /* PA7 is the RDR marker on this read-only scan stand. */
    GPIOA->BSRR = index & 1U ? (uint32_t)GPIO_PIN_7 << 16 : GPIO_PIN_7;
    rx_diag.done = byte == '\n';
}
#endif
static QActive *actors[5]; /* priority 1..5; immutable after startup */
static uint32_t cpu_us[6],switches[6],switched_at,rtc_at[5],rtc_n[5],rtc_max[5];
static uint8_t queue_peak[5];
static uint32_t measurement_epoch;
static uint32_t pool_invalid[5];
static unsigned post_failure[4];
void dw_post_failed(unsigned priority,unsigned signal,unsigned before,unsigned now) {
    post_failure[0]=priority;post_failure[1]=signal;
    post_failure[2]=before;post_failure[3]=now;
}
void dw_pool_invalid(void *block,void *next,void *start,void *end,unsigned free) {
    pool_invalid[0]=(uintptr_t)block;pool_invalid[1]=(uintptr_t)next;
    pool_invalid[2]=(uintptr_t)start;pool_invalid[3]=(uintptr_t)end;pool_invalid[4]=free;
}
static uint32_t *paint_low,*paint_high;
extern char _estack;
extern uint32_t _Min_Stack_Size;
static QEvt const empty_evt = QEVT_INITIALIZER(UART_EMPTY_SIG);
uint32_t dw_now_us(void) { return dw_clock_us(); }
uint32_t dw_now_ms(void) { return HAL_GetTick(); }
void dw_adc_begin(void) {
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    ADC1->IER = ADC_IER_EOCIE | ADC_IER_OVRIE;
    ADC1->CR |= ADC_CR_ADSTART;
}
void dw_adc_cancel(void) {
    ADC1->IER = 0;
    if (ADC1->CR & ADC_CR_ADSTART) ADC1->CR |= ADC_CR_ADSTP;
    GPIOA->BSRR = (uint32_t)GPIO_PIN_1 << 16;
}
void ADC1_IRQHandler(void) {
    BaseType_t wake = pdFALSE;
    uint32_t flags = ADC1->ISR;
    if (flags & ADC_ISR_EOC) {
        uint16_t raw = ADC1->DR;
        ADC1->IER = 0;
        SensorEvt *e;
        Q_NEW_X_FROM_ISR(e, SensorEvt, 0, ADC_DONE_SIG);
        if (e) {
            e->raw = raw;
            QACTIVE_POST_X_FROM_ISR(AO_Ntc, &e->super, 0, &wake, 0);
        } else pool_drop++;
    }
    ADC1->ISR = flags & (ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR);
    portYIELD_FROM_ISR(wake);
}
int dw_uart_write(char const *text, unsigned n) {
    /* Output is the only writer after the startup banner. The IRQ sees
       only bytes published through tx_in and can drain the previous text
       while the next text is copied. */
    unsigned head=tx_in;
    unsigned free=(tx_out-head-1U)&511U;
    if(n>free)return 0;
    unsigned first=sizeof(tx)-head;
    if(first>n)first=n;
    memcpy(tx+head,text,first);
    memcpy(tx,text+first,n-first);
    taskENTER_CRITICAL();
    __DMB();
    tx_in=(head+n)&511U;
    USART2->CR1 |= USART_CR1_TXEIE_TXFNFIE;
    taskEXIT_CRITICAL();
    return 1;
}
void USART2_IRQHandler(void) {
    BaseType_t wake = pdFALSE;
    uint32_t flags = USART2->ISR;
    if ((flags & USART_ISR_TXE_TXFNF) && (USART2->CR1 & USART_CR1_TXEIE_TXFNFIE)) {
        if (tx_in != tx_out) { USART2->TDR = tx[tx_out]; tx_out = (tx_out+1u)&511u; }
        else {
            USART2->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
            QACTIVE_POST_X_FROM_ISR(AO_Output, &empty_evt, 0, &wake, 0);
        }
    }
    if (flags & USART_ISR_ORE) { USART2->ICR = USART_ICR_ORECF; ore++; }
#if DW_DIAGNOSTIC == 28
    if (!rx_diag.done && (flags & (USART_ISR_PE | USART_ISR_FE | USART_ISR_NE | USART_ISR_ORE)))
        record_rx_flags(flags);
#endif
    if (flags & USART_ISR_RXNE_RXFNE) {
        char c = (char)USART2->RDR;
#if DW_DIAGNOSTIC == 28
        if (!rx_diag.done) record_rx_byte((uint8_t)c, flags);
#endif
        if (c == '\n') {
            CommandEvt *e;
            Q_NEW_X_FROM_ISR(e, CommandEvt, 8, UART_LINE_SIG);
            if (e) {
                e->lf_us=dw_now_us();
                rx[rx_n] = 0;
                memcpy(e->text, rx_overflow ? "ERR line-too-long" : rx, rx_overflow ? 18u : rx_n+1u);
                if (!QACTIVE_POST_X_FROM_ISR(AO_Output, &e->super, 0, &wake, 0)) rx_drop++;
            } else pool_drop++;
            rx_n = rx_overflow = 0;
        } else if (c != '\r') {
            if (rx_n < 63u) rx[rx_n++] = c;
            else rx_overflow = 1;
        }
    }
    portYIELD_FROM_ISR(wake);
}
void dw_led(unsigned on) { GPIOA->BSRR=on?GPIO_PIN_5:(uint32_t)GPIO_PIN_5<<16; }
void dw_adc_marker(unsigned on) { GPIOA->BSRR=on?GPIO_PIN_1:(uint32_t)GPIO_PIN_1<<16; }
void dw_eval_marker(unsigned on) { GPIOA->BSRR=on?GPIO_PIN_4:(uint32_t)GPIO_PIN_4<<16; }
void dw_driver_counts(uint32_t values[4]) {
    extern volatile uint32_t dw_i2c_step_count,dw_spi_irq_count,dw_dht_irq_count;
    values[0]=dw_i2c_step_count;values[1]=dw_spi_irq_count;values[2]=dw_dht_irq_count;
    extern volatile uint32_t dw_spi_early_rx;values[3]=dw_spi_early_rx;
}
static unsigned actor_index(void *tcb) {
    for(unsigned i=0;i<5;i++)if(actors[i]&&tcb==actors[i]->thread)return i;
    return 5;
}
void dw_trace_in(void *tcb) {
    unsigned i=actor_index(tcb);switched_at=dw_now_us();switches[i]++;
    GPIOA->BSRR=(7U<<(8U+16U))|((i&7U)<<8U);
}
void dw_trace_out(void *tcb) { cpu_us[actor_index(tcb)]+=dw_now_us()-switched_at; }
void dw_queue_peak(void *queue,unsigned used) {
    for(unsigned i=0;i<5;i++)if(actors[i]&&queue==actors[i]->eQueue&&used>queue_peak[i])queue_peak[i]=(uint8_t)used;
}
void dw_rtc_begin(unsigned priority) { rtc_at[priority-1U]=dw_now_us(); }
void dw_rtc_end(unsigned priority) {
    unsigned i=priority-1U;uint32_t us=dw_now_us()-rtc_at[i];rtc_n[i]++;
    if(us>rtc_max[i])rtc_max[i]=us;
}
void dw_uart_counts(uint32_t v[3]) { v[0]=ore;v[1]=rx_drop;v[2]=pool_drop; }
static void report_text(char **p,char *end,char const *s) {
    while(*s&&*p<end)*(*p)++=*s++;
}
static void report_number(char **p,char *end,uint32_t v) {
    char b[10];unsigned n=0;do{b[n++]=(char)('0'+v%10U);v/=10U;}while(v);
    while(n&&*p<end)*(*p)++=b[--n];
}
static void report_kv(char **p,char *end,char const *key,uint32_t value) {
    report_text(p,end,key);report_number(p,end,value);
}
#if DW_DIAGNOSTIC == 28
void dw_bsp_rx_diag(char *s, unsigned size) {
    static const char hex[] = "0123456789abcdef";
    char *out = s, *end = s + size - 1U;
    if (rx_diag.done) {
        report_text(&out, end, "RXD");
        report_kv(&out, end, " reads=", rx_diag.reads);
        report_kv(&out, end, " pe=", rx_diag.parity);
        report_kv(&out, end, " fe=", rx_diag.framing);
        report_kv(&out, end, " ne=", rx_diag.noise);
        report_kv(&out, end, " ore=", rx_diag.overrun);
        report_text(&out, end, " frames=");
        for (unsigned i = 0; i < rx_diag.reads && i < sizeof(rx_diag.data) && end - out >= 3; ++i) {
            uint8_t byte = rx_diag.data[i];
            *out++ = hex[byte >> 4U];
            *out++ = hex[byte & 15U];
            *out++ = hex[rx_diag.flags[i]];
        }
    }
    *out = '\0';
}
#endif
static uint32_t msp_use(void) {
    uint32_t *free=paint_low;
    while(free<paint_high&&*free==UINT32_C(0x39e2bc15))free++;
    return (uintptr_t)&_estack-(uintptr_t)free;
}
void dw_bsp_clock(char *s,unsigned n) {
    char *p=s,*end=s+n-1U;uint32_t now=dw_now_us(),idle;
    taskENTER_CRITICAL();idle=cpu_us[5];
    if(actor_index(xTaskGetCurrentTaskHandle())==5)idle+=now-switched_at;
    taskEXIT_CRITICAL();
    extern volatile uint32_t dw_clock_clamps;
    report_text(&p,end,"CLOCK");report_kv(&p,end," ms=",dw_now_ms());report_kv(&p,end," us=",now);
    report_kv(&p,end," wraps=",now/1000U);report_kv(&p,end," clamp=",dw_clock_clamps);
    report_kv(&p,end," stack=",msp_use());report_text(&p,end," heap=0");
    uint32_t window=now-measurement_epoch;
    report_kv(&p,end," busy_pm=",window?1000U-(uint32_t)((uint64_t)idle*1000U/window):0);*p=0;
}
void dw_bsp_report(char *s,unsigned n,unsigned row) {
    char *p=s,*end=s+n-1U;
    if(row<6U){
        static char const *names[]={"Output","BMP","Control","NTC","DHT","IDLE"};
        taskENTER_CRITICAL();
        uint32_t cpu=cpu_us[row],count=switches[row];
        if(actor_index(xTaskGetCurrentTaskHandle())==row)cpu+=dw_now_us()-switched_at;
        taskEXIT_CRITICAL();
        static uint16_t const words[]={256,160,192,160,128,80};
        report_text(&p,end,"TASK name=");report_text(&p,end,names[row]);
        report_kv(&p,end," us=",cpu);report_kv(&p,end," switches=",count);
        report_kv(&p,end," free_words=",uxTaskGetStackHighWaterMark(row<5?actors[row]->thread:xTaskGetIdleTaskHandle()));
        report_kv(&p,end," reserve_words=",words[row]);report_kv(&p,end," priority=",row<5?row+1U:0);
        if(row<5){
            report_kv(&p,end," q_peak=",queue_peak[row]);report_kv(&p,end," rtc_n=",rtc_n[row]);
            report_kv(&p,end," rtc_max_us=",rtc_max[row]);
        }
        report_kv(&p,end," window_us=",dw_now_us()-measurement_epoch);
    }else if(row==6){
        report_text(&p,end,"MEM");report_kv(&p,end," stack=",msp_use());
        report_kv(&p,end," reserve=",(uintptr_t)&_Min_Stack_Size);
        report_text(&p,end," heap=0");report_kv(&p,end," rx=",sizeof(rx));
        report_text(&p,end," QSTAT");report_kv(&p,end," poolMin=",QF_getPoolMin(1));
        report_kv(&p,end," ORE=",ore);report_kv(&p,end," rxDrop=",rx_drop);report_kv(&p,end," poolDrop=",pool_drop);
    }else{
        extern volatile uint32_t dw_tick_count,dw_tick_total_us,dw_tick_max_us;
        report_text(&p,end,"OS");report_kv(&p,end," tick_hz=",DW_TICK_HZ);
        report_kv(&p,end," ticks=",dw_tick_count);report_kv(&p,end," tick_us=",dw_tick_total_us);
        report_kv(&p,end," tick_max_us=",dw_tick_max_us);report_text(&p,end," heap=0 stack_check=2");
    }
    *p=0;
}
void runtime_paint_stack(void) {
    paint_low=(uint32_t *)((uintptr_t)&_estack-(uintptr_t)&_Min_Stack_Size);
    paint_high=(uint32_t *)(__get_MSP()-32U);
    for(uint32_t *p=paint_low;p<paint_high;p++)*p=UINT32_C(0x39e2bc15);
}
void runtime_step(void) {}
void runtime_start(void) {
    /* Board startup, before any RTC: enable ADC once, with the HAL init timeout. */
    if (ADC_Enable(&hadc1) != HAL_OK) Error_Handler();
    ADC1->ISR = ADC_ISR_EOC | ADC_ISR_EOS | ADC_ISR_OVR;
    dw_clock_start();
    QF_init();
    QF_poolInit(event_pool, sizeof(event_pool), sizeof(CommandEvt));
    QActive_psInit(subscribers, Q_DIM(subscribers));
    dw_i2c_prepare();
    dw_ntc_ctor(); dw_controller_ctor(); dw_output_ctor(); dw_dht_ctor(); dw_bmp_ctor();
    actors[0]=AO_Output;actors[1]=AO_Bmp;actors[2]=AO_Controller;actors[3]=AO_Ntc;actors[4]=AO_Dht;
    QActive_setAttr(AO_Output, TASK_NAME_ATTR, "Output");
    QActive_start(AO_Output, QF_prioSpec(1,0), output_queue,Q_DIM(output_queue),output_stack,sizeof(output_stack),0);
    QActive_setAttr(AO_Controller, TASK_NAME_ATTR, "Control");
    QActive_start(AO_Controller,QF_prioSpec(3,0),controller_queue,Q_DIM(controller_queue),controller_stack,sizeof(controller_stack),0);
    QActive_setAttr(AO_Ntc, TASK_NAME_ATTR, "NTC");
    QActive_start(AO_Ntc,QF_prioSpec(4,0),ntc_queue,Q_DIM(ntc_queue),ntc_stack,sizeof(ntc_stack),0);
    QActive_setAttr(AO_Bmp, TASK_NAME_ATTR, "BMP");
    QActive_start(AO_Bmp,QF_prioSpec(2,0),bmp_queue,Q_DIM(bmp_queue),bmp_stack,sizeof(bmp_stack),0);
    QActive_setAttr(AO_Dht, TASK_NAME_ATTR, "DHT");
    QActive_start(AO_Dht,QF_prioSpec(5,0),dht_queue,Q_DIM(dht_queue),dht_stack,sizeof(dht_stack),0);
    measurement_epoch=dw_now_us();(void)QF_run();
}
void QF_onStartup(void) {
    HAL_NVIC_SetPriority(ADC1_IRQn,3,0); HAL_NVIC_EnableIRQ(ADC1_IRQn);
    HAL_NVIC_SetPriority(USART2_IRQn,3,0); HAL_NVIC_EnableIRQ(USART2_IRQn);
    HAL_NVIC_SetPriority(TIM14_IRQn,3,0); HAL_NVIC_EnableIRQ(TIM14_IRQn);
    HAL_NVIC_SetPriority(SPI1_IRQn,3,0); HAL_NVIC_EnableIRQ(SPI1_IRQn);
    USART2->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
    USART2->CR3 |= USART_CR3_EIE;
    char boot[160],*p=boot,*end=boot+sizeof(boot)-1U;
    report_text(&p,end,"BOOT DewWindow lab5 id=" DW_BUILD_ID " QP/C8.1.6 FreeRTOS11.1.0");
    report_kv(&p,end," ms=",dw_now_ms());report_kv(&p,end," sysclk=",SystemCoreClock);
    report_text(&p,end," baud=115200\n");dw_uart_write(boot,(unsigned)(p-boot));
}
void QF_onCleanup(void) {}
void vApplicationTickHook(void) {
    BaseType_t wake = pdFALSE;
    QTIMEEVT_TICK_FROM_ISR(0,&wake,0);
    portYIELD_FROM_ISR(wake);
}
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack,uint32_t *size) {
    *tcb=&idle_tcb; *stack=idle_stack; *size=Q_DIM(idle_stack);
}
static void panic_char(char c) {
    /* Bounded diagnostic output after execution has already failed; no AO or
     * driver completion waits occur on a nominal RTC path. */
    for(unsigned spin=0;spin<40000U&&!(USART2->ISR&USART_ISR_TXE_TXFNF);spin++){}
    if(USART2->ISR&USART_ISR_TXE_TXFNF)USART2->TDR=(uint8_t)c;
}
Q_NORETURN Q_onError(char const *module, int_t id) {
    uint32_t prior_mask=__get_PRIMASK();
    __disable_irq();
    char buffer[20],*p=buffer;
    report_text(&p,buffer+19,"\nFATAL id=");
    report_number(&p,buffer+19,(uint32_t)id);
    for(char *c=buffer;c<p;c++)panic_char(*c);
    for(unsigned i=0;i<5;i++){
        panic_char(' ');p=buffer;report_number(&p,buffer+19,pool_invalid[i]);
        for(char *c=buffer;c<p;c++)panic_char(*c);
    }
    StackType_t *stacks[]={output_stack,bmp_stack,controller_stack,ntc_stack,dht_stack,idle_stack};
    unsigned const sizes[]={Q_DIM(output_stack),Q_DIM(bmp_stack),Q_DIM(controller_stack),Q_DIM(ntc_stack),Q_DIM(dht_stack),Q_DIM(idle_stack)};
    for(unsigned i=0;i<6;i++){
        unsigned free=0;while(free<sizes[i]&&stacks[i][free]==UINT32_C(0xa5a5a5a5))free++;
        panic_char(' ');p=buffer;report_number(&p,buffer+19,free);
        for(char *c=buffer;c<p;c++)panic_char(*c);
    }
    p=buffer;report_text(&p,buffer+19," module=");
    for(char *c=buffer;c<p;c++)panic_char(*c);
    if(module)for(unsigned i=0;i<96&&module[i];i++)panic_char(module[i]);
    p=buffer;report_text(&p,buffer+19," irq=");report_number(&p,buffer+19,__get_IPSR());
    report_text(&p,buffer+19," mask=");report_number(&p,buffer+19,prior_mask);
    for(char *c=buffer;c<p;c++)panic_char(*c);
    if(post_failure[0]){
        for(char const *c=" post=";*c;c++)panic_char(*c);
        for(unsigned i=0;i<4;i++){
            if(i)panic_char('/');
            p=buffer;report_number(&p,buffer+19,post_failure[i]);
            for(char *c=buffer;c<p;c++)panic_char(*c);
        }
    }
    panic_char('\n');
    for (;;) { GPIOA->ODR |= GPIO_PIN_5; }
}
void dw_assert(char const *file,unsigned line) { Q_onError(file,(int_t)(line+10000U)); }
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) { Q_onError(name,20000+(int_t)uxTaskPriorityGet(t)); }
