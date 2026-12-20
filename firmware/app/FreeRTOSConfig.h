#ifndef TRIPOLE_FREERTOS_CONFIG_H
#define TRIPOLE_FREERTOS_CONFIG_H

#include "board.h"

#define configCPU_CLOCK_HZ                       BOARD_CLOCK_HZ
#define configTICK_RATE_HZ                       1000u
#define configTICK_TYPE_WIDTH_IN_BITS            TICK_TYPE_WIDTH_32_BITS
#define configUSE_PREEMPTION                     1
#define configUSE_TIME_SLICING                   1
#define configMAX_PRIORITIES                     6
#define configMINIMAL_STACK_SIZE                 128u
#define configMAX_TASK_NAME_LEN                  16

#define configSUPPORT_STATIC_ALLOCATION          1
#define configSUPPORT_DYNAMIC_ALLOCATION         0
#define configKERNEL_PROVIDED_STATIC_MEMORY      1
#define configCHECK_FOR_STACK_OVERFLOW           2
#define configUSE_IDLE_HOOK                      1
#define configUSE_TICK_HOOK                      0
#define configUSE_TASK_NOTIFICATIONS             1
#define configUSE_TIMERS                         1
#define configTIMER_QUEUE_LENGTH                 4u
#define configTIMER_TASK_PRIORITY                5u
#define configTIMER_TASK_STACK_DEPTH             256u

#define INCLUDE_uxTaskGetStackHighWaterMark      1
#define INCLUDE_uxTaskPriorityGet                1
#define INCLUDE_vTaskSuspend                     1
#define INCLUDE_xTaskDelayUntil                  1

/* Cortex-M3 LM3S6965. Реализованы три старших бита приоритета. */
#define configKERNEL_INTERRUPT_PRIORITY          (7u << 5)
#define configMAX_SYSCALL_INTERRUPT_PRIORITY     (5u << 5)
#define configASSERT(test)                       do { if (!(test)) board_panic(); } while (0)
#define configCHECK_HANDLER_INSTALLATION         1
#define vPortSVCHandler                          SVC_Handler
#define xPortPendSVHandler                       PendSV_Handler
#define xPortSysTickHandler                      SysTick_Handler

#endif
