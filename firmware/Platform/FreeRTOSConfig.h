#ifndef DEWWINDOW_FREERTOS_CONFIG_H
#define DEWWINDOW_FREERTOS_CONFIG_H
#include <stdint.h>
extern uint32_t SystemCoreClock;
void dw_assert(const char *, unsigned);
void dw_trace_in(void *);
void dw_trace_out(void *);
void dw_queue_peak(void *,unsigned);
#define configUSE_PREEMPTION 1
#define configENABLE_MPU 0
#define configUSE_TIME_SLICING 1
#define configCPU_CLOCK_HZ SystemCoreClock
#ifndef DW_TICK_HZ
#define DW_TICK_HZ 1000
#endif
#define configTICK_RATE_HZ DW_TICK_HZ
#define configMAX_PRIORITIES 6
#define configMINIMAL_STACK_SIZE 80
#define configMAX_TASK_NAME_LEN 10
#define configUSE_16_BIT_TICKS 0
#define configIDLE_SHOULD_YIELD 1
#define configSUPPORT_STATIC_ALLOCATION 1
#ifndef DW_DIAGNOSTIC
#define DW_DIAGNOSTIC 0
#endif
#if DW_DIAGNOSTIC == 5
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configTOTAL_HEAP_SIZE 128
#define configUSE_MALLOC_FAILED_HOOK 1
#else
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#define configUSE_MALLOC_FAILED_HOOK 0
#endif
#define configUSE_MUTEXES 0
#define configUSE_RECURSIVE_MUTEXES 0
#define configUSE_COUNTING_SEMAPHORES 0
#define configUSE_TASK_NOTIFICATIONS 0
#define configUSE_TIMERS 0
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 1
#ifndef DW_STACK_CHECK
#define DW_STACK_CHECK 2
#endif
#define configCHECK_FOR_STACK_OVERFLOW DW_STACK_CHECK
#define configUSE_TRACE_FACILITY 1
#define configGENERATE_RUN_TIME_STATS 0
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#define INCLUDE_vTaskDelay 1
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_vTaskSuspend 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1
#define INCLUDE_xTaskGetSchedulerState 1
#define INCLUDE_xTaskGetIdleTaskHandle 1
#define INCLUDE_xTaskGetCurrentTaskHandle 1
#define INCLUDE_uxTaskPriorityGet 1
#define INCLUDE_vTaskPrioritySet 1
#define configASSERT(x) do { if (!(x)) dw_assert(__FILE__, __LINE__); } while (0)
#define vPortSVCHandler SVC_Handler
#define xPortPendSVHandler PendSV_Handler
#define traceTASK_SWITCHED_IN() dw_trace_in((void *)pxCurrentTCB)
#define traceTASK_SWITCHED_OUT() dw_trace_out((void *)pxCurrentTCB)
#define traceQUEUE_SEND(q) dw_queue_peak((void *)(q),(unsigned)((q)->uxMessagesWaiting+1U))
#define traceQUEUE_SEND_FROM_ISR(q) traceQUEUE_SEND(q)
#endif
