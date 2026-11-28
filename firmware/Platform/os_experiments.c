#include "runtime.h"
#include "board.h"
#include "os_clock.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include <stdio.h>

extern UART_HandleTypeDef huart2;
#ifndef DW_BUILD_ID
#define DW_BUILD_ID "diagnostic-local"
#endif
static StaticTask_t control_tcb,low_tcb,medium_tcb,high_tcb,idle_tcb,worker_tcb;
static StackType_t control_stack[320],low_stack[160],medium_stack[160],high_stack[192],idle_stack[80];
/* Guard backing contains a deliberately overflowing worker without corrupting
   another task. The declared worker stack itself is reduced in modes 3/4. */
static StackType_t worker_backing[768];
static TaskHandle_t control,low,medium,high,worker;
static StaticSemaphore_t mutex_ctl,binary_ctl;
static SemaphoreHandle_t mutex,binary;
static volatile unsigned mode,starve;
static volatile uint32_t started,latency,low_progress,isr_started,isr_sent;
static uint32_t cpu[5],switch_at;
static void *const task_ids[]={&control_tcb,&low_tcb,&medium_tcb,&high_tcb,&idle_tcb};

static void line(const char *text)
{
    HAL_UART_Transmit(&huart2,(const uint8_t *)text,__builtin_strlen(text),500);
}
static void halt(const char *reason)
{
    __disable_irq(); line(reason); for (;;) {}
}
void dw_assert(const char *file,unsigned n) { (void)file;(void)n;halt("FATAL assert\r\n"); }
void vApplicationStackOverflowHook(TaskHandle_t task,char *name)
{
    (void)task;(void)name;halt("FATAL stack_overflow worker\r\n");
}
void vApplicationMallocFailedHook(void) { halt("FATAL malloc_failed heap=128\r\n"); }
void runtime_paint_stack(void) {}
void runtime_step(void) {}
void dw_trace_out(void *t)
{
    uint32_t dt=dw_clock_us()-switch_at;
    for (unsigned i=0;i<5;i++) if (t==task_ids[i]) cpu[i]+=dt;
}
void dw_trace_in(void *t)
{
    switch_at=dw_clock_us();
    unsigned id=6;
    for (unsigned i=0;i<5;i++) if (t==task_ids[i]) id=i;
    GPIOA->BSRR=7u<<(8+16);
    GPIOA->BSRR=(id&7u)<<8;
}
void vApplicationGetIdleTaskMemory(StaticTask_t **t,StackType_t **s,uint32_t *n)
{ *t=&idle_tcb; *s=idle_stack; *n=80; }

static void burn(uint32_t us)
{
    uint32_t at=dw_clock_us();
    while (dw_clock_us()-at<us) __asm volatile("":::"memory");
}
void dw_tick_signal(void)
{
    if (mode==7 && isr_sent<32 && dw_tick_count%20==0) {
        BaseType_t woken=pdFALSE;
        GPIOA->BSRR=GPIO_PIN_7;
        isr_started=dw_clock_us();
        isr_sent++;
        vTaskNotifyGiveFromISR(high,&woken);
        portYIELD_FROM_ISR(woken);
    }
}
static void medium_task(void *arg)
{
    (void)arg;
    for (;;) { ulTaskNotifyTake(pdTRUE,portMAX_DELAY);burn(150000); }
}
static void low_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        while (starve) { low_progress++;vTaskDelay(1); }
        if (mode!=1 && mode!=2) continue;
        SemaphoreHandle_t gate=mode==1?mutex:binary;
        xSemaphoreTake(gate,portMAX_DELAY);
        xTaskNotifyGive(high);
        /* The high task blocks first. A mutex boosts this holder above medium. */
        xTaskNotifyGive(medium);
        burn(80000);
        xSemaphoreGive(gate);
    }
}
static void high_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        if (mode==6 || mode==7) GPIOA->BSRR=(uint32_t)GPIO_PIN_7<<16;
        if (mode==1 || mode==2) {
            uint32_t at=dw_clock_us();
            SemaphoreHandle_t gate=mode==1?mutex:binary;
            xSemaphoreTake(gate,portMAX_DELAY);
            latency=dw_clock_us()-at;
            xSemaphoreGive(gate);
        } else latency=dw_clock_us()-(mode==7?isr_started:started);
        xTaskNotifyGive(control);
    }
}
__attribute__((noinline)) static uint32_t stack_payload(void)
{
    volatile uint32_t payload[160];
    for (unsigned i=0;i<160;i++) payload[i]=0x72480000u+i;
    taskYIELD();
    return payload[0]+payload[159];
}
static void worker_task(void *arg)
{
    (void)arg;
    volatile uint32_t result=stack_payload(); (void)result;
    xTaskNotifyGive(control);
    vTaskSuspend(NULL);
}
static void controller(void *arg)
{
    (void)arg; char b[220];
    vTaskDelay(pdMS_TO_TICKS(100));
    if (DW_DIAGNOSTIC>=2) {
        worker=xTaskCreateStatic(worker_task,"worker",DW_DIAGNOSTIC==2?256:96,
            NULL,4,worker_backing+512,&worker_tcb);
        /* Only diagnostics create the deliberate fault worker after init;
           product tasks are all created before scheduler start. */
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        unsigned changed=0;
        for (unsigned i=0;i<512;i++) if (worker_backing[i]!=0xa55a1234u) changed++;
        snprintf(b,sizeof b,"STACK mode=%u free_words=%u guard_changed=%u check=%u\r\n",
            DW_DIAGNOSTIC,(unsigned)uxTaskGetStackHighWaterMark(worker),changed,configCHECK_FOR_STACK_OVERFLOW);
        line(b);line("DIAG done\r\n");vTaskSuspend(NULL);
    }
    for (mode=1;mode<=2;mode++) {
        for (unsigned i=0;i<30;i++) {
            xTaskNotifyGive(low);
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            snprintf(b,sizeof b,"INVERSION kind=%s n=%u wait_us=%lu\r\n",
                mode==1?"mutex":"binary",i+1,(unsigned long)latency);line(b);
        }
    }
    mode=3;starve=1;
    vTaskPrioritySet(NULL,5);
    xTaskNotifyGive(low);
    uint32_t before=low_progress,idle_before=cpu[4],low_before=cpu[1];
    burn(200000);
    uint32_t blocked=low_progress-before,idle_dt=cpu[4]-idle_before,low_dt=cpu[1]-low_before;
    vTaskPrioritySet(NULL,2);
    vTaskDelay(pdMS_TO_TICKS(400));
    starve=0;
    snprintf(b,sizeof b,"STARVE busy_us=200000 low_steps=%lu low_us=%lu idle_us=%lu recovery_steps=%lu\r\n",
        (unsigned long)blocked,(unsigned long)low_dt,(unsigned long)idle_dt,(unsigned long)(low_progress-before));line(b);
    StaticQueue_t ctl;uint8_t data[4*sizeof(uint32_t)];
    QueueHandle_t q=xQueueCreateStatic(4,sizeof(uint32_t),data,&ctl);
    unsigned kept=0,lost=0;
    for (uint32_t i=0;i<100;i++) { if (xQueueSend(q,&i,0)==pdTRUE) kept++;else lost++; }
    uint32_t at=dw_clock_us(),value=100;
    BaseType_t ok=xQueueSend(q,&value,pdMS_TO_TICKS(10));
    snprintf(b,sizeof b,"QUEUE produced=100 kept=%u lost=%u timeout=%u wait_us=%lu\r\n",
        kept,lost,ok!=pdTRUE,(unsigned long)(dw_clock_us()-at));line(b);
    mode=6;
    for (unsigned i=0;i<32;i++) {
        GPIOA->BSRR=GPIO_PIN_7;
        started=dw_clock_us();xTaskNotifyGive(high);ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        snprintf(b,sizeof b,"CONTEXT n=%u us=%lu\r\n",i+1,(unsigned long)latency);line(b);
    }
    mode=7;
    for (unsigned i=0;i<32;i++) {
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        snprintf(b,sizeof b,"ISR_WAKE n=%u us=%lu\r\n",i+1,(unsigned long)latency);line(b);
    }
    mode=0;
    snprintf(b,sizeof b,"TICK hz=%u n=%lu total_us=%lu max_us=%lu\r\n",configTICK_RATE_HZ,
        (unsigned long)dw_tick_count,(unsigned long)dw_tick_total_us,(unsigned long)dw_tick_max_us);line(b);
    line("DIAG done\r\n");vTaskSuspend(NULL);
}
void runtime_start(void)
{
    dw_clock_start();
    char b[160];snprintf(b,sizeof b,"BOOT DewWindow diag=%u tick=%u stack_check=%u id=%s\r\n",
        DW_DIAGNOSTIC,configTICK_RATE_HZ,configCHECK_FOR_STACK_OVERFLOW,DW_BUILD_ID);line(b);
    if (DW_DIAGNOSTIC==5) {
        snprintf(b,sizeof b,"HEAP total=128 free=%u request=1024 object=queue\r\n",(unsigned)xPortGetFreeHeapSize());line(b);
        (void)xQueueCreate(256, sizeof(uint32_t));
        halt("FATAL heap_test_did_not_fail\r\n");
    }
    for (unsigned i=0;i<768;i++) worker_backing[i]=0xa55a1234u;
    mutex=xSemaphoreCreateMutexStatic(&mutex_ctl);
    binary=xSemaphoreCreateBinaryStatic(&binary_ctl);xSemaphoreGive(binary);
    control=xTaskCreateStatic(controller,"control",320,NULL,2,control_stack,&control_tcb);
    low=xTaskCreateStatic(low_task,"low",160,NULL,1,low_stack,&low_tcb);
    medium=xTaskCreateStatic(medium_task,"medium",160,NULL,3,medium_stack,&medium_tcb);
    high=xTaskCreateStatic(high_task,"high",192,NULL,4,high_stack,&high_tcb);
    vTaskStartScheduler();halt("FATAL scheduler\r\n");
}
