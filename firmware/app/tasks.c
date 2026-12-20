#include "board.h"
#include "wire.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "timers.h"

#include <stdbool.h>

/* Порядок задач и очередей совпадает с порядком полей пакета состояния. */
enum TaskId { ACQUIRE, FILTER, ENCODE, UART, DIAGNOSTICS, TASKS };
enum QueueId { RAW, FILTERED, TX, COMMANDS, REPORT, QUEUES };
enum { SAMPLE_MS = 250, REPORT_MS = 500, POLL_MS = 25, STALL_MS = 1300 };
_Static_assert(configTICK_RATE_HZ == 1000u, "Telemetry uses 1 ms ticks");
_Static_assert(FW_STATS_WORDS == 18 + 5 * TASKS + 3 * QUEUES, "Telemetry layout");

typedef struct {
    uint32_t runs;
    TickType_t last;
} Progress;

typedef struct {
    QueueHandle_t handle;
    StaticQueue_t state;
    volatile uint32_t peak;
    volatile uint32_t drops;
} Pipe;

static volatile Progress progress[TASKS];
static volatile uint32_t faults, watchdogs;
static volatile uint32_t generated, transmitted, noise, blocked_readings;
static volatile uint32_t scenario = 2;
static volatile bool hold_filter, corrupt_once, truncate_once;
static uint32_t commands, bad_commands, discarded;
static Pipe pipes[QUEUES];
static TaskHandle_t handles[TASKS];
static StaticTask_t controls[TASKS];
static StaticTimer_t timer_storage;
static SemaphoreHandle_t resume_filter;
static StaticSemaphore_t resume_storage;

static StackType_t acquire_stack[256], filter_stack[320], encode_stack[384],
                   uart_stack[320], diagnostics_stack[512];
static Reading raw_queue[4], filtered_queue[4];
static Frame tx_queue[4], report_queue[1];
static uint8_t command_queue[16];

#define LENGTH(items) (sizeof(items) / sizeof((items)[0]))
#define BUFFER(items) { (uint8_t *)(items), LENGTH(items), sizeof((items)[0]) }
static const struct {
    uint8_t *data;
    UBaseType_t count, width;
} storage[QUEUES] = {
    BUFFER(raw_queue), BUFFER(filtered_queue), BUFFER(tx_queue),
    BUFFER(command_queue), BUFFER(report_queue)
};

static void heartbeat(enum TaskId id)
{
    taskENTER_CRITICAL();
    progress[id].last = xTaskGetTickCount();
    ++progress[id].runs;
    taskEXIT_CRITICAL();
}

static uint32_t advance(uint32_t seq)
{
    return seq == UINT32_MAX ? 1u : seq + 1u;
}

/* У каждой очереди ровно один производитель. Никакого ожидания свободного
 * места в тракте измерений. Пропуск виден и по счётчику, и по номеру. */
static bool send_reading(enum QueueId id, const void *item)
{
    Pipe *q = &pipes[id];
    if (xQueueSend(q->handle, item, 0) != pdPASS) {
        ++q->drops;
        return false;
    }
    const UBaseType_t depth = uxQueueMessagesWaiting(q->handle);
    if (depth > q->peak) q->peak = depth;
    return true;
}

void fw_rx_isr(uint8_t byte)
{
    Pipe *q = &pipes[COMMANDS];
    BaseType_t wake = pdFALSE;
    if (xQueueSendFromISR(q->handle, &byte, &wake) == pdPASS) {
        const UBaseType_t depth = uxQueueMessagesWaitingFromISR(q->handle);
        if (depth > q->peak) q->peak = depth;
    } else {
        ++q->drops;
    }
    portYIELD_FROM_ISR(wake);
}

void vApplicationIdleHook(void)
{
    board_idle();
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    (void)name;
    board_panic();
}

static void sample_timer(TimerHandle_t timer)
{
    (void)timer;
    xTaskNotifyGive(handles[ACQUIRE]);
}

static void acquire_task(void *arg)
{
    (void)arg;
    uint32_t seq = 0;
    for (;;) {
        /* pdFALSE вычитает единицу, сохраняя все запросы в серии b. */
        ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
        Reading raw;
        seq = advance(seq);
        acquire(&raw, seq, (uint8_t)scenario);
        ++generated;
        send_reading(RAW, &raw);
        heartbeat(ACQUIRE);
    }
}

static void filter_task(void *arg)
{
    (void)arg;
    for (;;) {
        while (hold_filter) xSemaphoreTake(resume_filter, portMAX_DELAY);
        Reading raw, clean;
        if (xQueueReceive(pipes[RAW].handle, &raw, pdMS_TO_TICKS(350)) == pdPASS) {
            if (hold_filter) {
                /* Команда h могла прийти во время ожидания очереди. */
                ++blocked_readings;
                continue;
            }
            noise += filter(&raw, &clean);
            send_reading(FILTERED, &clean);
        }
        if (!hold_filter) heartbeat(FILTER);
    }
}

static void encode_task(void *arg)
{
    (void)arg;
    for (;;) {
        Reading clean;
        if (xQueueReceive(pipes[FILTERED].handle, &clean, pdMS_TO_TICKS(350)) == pdPASS) {
            Frame frame;
            if (!encode(&clean, &frame)) board_panic();
            if (send_reading(TX, &frame)) xTaskNotifyGive(handles[UART]);
        }
        /* Живой кодировщик без входных данных отличим от зависшей задачи. */
        heartbeat(ENCODE);
    }
}

static void uart_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(350));
        Frame frame;
        if (xQueueReceive(pipes[REPORT].handle, &frame, 0) == pdPASS)
            board_write(frame.data, frame.size);
        while (xQueueReceive(pipes[TX].handle, &frame, 0) == pdPASS) {
            taskENTER_CRITICAL();
            if (corrupt_once) {
                frame.data[12] ^= 1u;
                corrupt_once = false;
            } else if (truncate_once) {
                frame.size = 22;
                truncate_once = false;
            }
            taskEXIT_CRITICAL();
            board_write(frame.data, frame.size);
            ++transmitted;
        }
        heartbeat(UART);
    }
}

static void command(uint8_t key)
{
    switch (key) {
        case '1': case '2': case '3': case '4':
            scenario = key - '0';
            break;
        case 'c': corrupt_once = true; break;
        case 't': truncate_once = true; break;
        case 'b':
            /* Диагностика выше по приоритету, чем источник и фильтр.
             * Очередь заполняется настоящими результатами acquire(). */
            for (unsigned i = 0; i < 12; ++i) xTaskNotifyGive(handles[ACQUIRE]);
            break;
        case 'h': hold_filter = true; break;
        case 'r':
            corrupt_once = false;
            truncate_once = false;
            if (hold_filter) {
                /* После восстановления не передаём старые измерения. */
                discarded += uxQueueMessagesWaiting(pipes[RAW].handle);
                xQueueReset(pipes[RAW].handle);
                hold_filter = false;
                xSemaphoreGive(resume_filter);
            }
            break;
        default: ++bad_commands; return;
    }
    ++commands;
}

/* Точка останова GDB. Дельты TickType_t остаются корректны при переносе. */
static __attribute__((noinline)) void monitor_tasks(uint32_t *stats)
{
    uint32_t mask = 0;
    uint32_t minimum = UINT32_MAX;
    const TickType_t now = xTaskGetTickCount();
    for (unsigned i = 0; i < TASKS; ++i) {
        uint32_t *t = stats + 18 + 5 * i;
        t[0] = uxTaskPriorityGet(handles[i]);
        t[2] = uxTaskGetStackHighWaterMark(handles[i]) * sizeof(StackType_t);
        t[3] = progress[i].runs;
        t[4] = now - progress[i].last;
        if (t[2] < minimum) minimum = t[2];
        if (t[4] >= STALL_MS) mask |= 1u << i;
    }
    if (mask & ~faults) ++watchdogs;
    faults = mask;
    stats[1] = now;
    stats[8] = watchdogs;
    stats[9] = faults;
    stats[17] = minimum;
}

static void publish(uint32_t seq);

static void diagnostics_task(void *arg)
{
    (void)arg;
    TickType_t wake = xTaskGetTickCount();
    uint32_t seq = 0;
    unsigned polls = 0;
    for (;;) {
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(POLL_MS));
        uint8_t key;
        /* Лимит на один вызов не даёт непрерывному RX захватить процессор. */
        for (unsigned i = 0; i < LENGTH(command_queue); ++i) {
            if (xQueueReceive(pipes[COMMANDS].handle, &key, 0) != pdPASS) break;
            command(key);
        }
        heartbeat(DIAGNOSTICS);
        if (++polls == REPORT_MS / POLL_MS) {
            polls = 0;
            seq = advance(seq);
            publish(seq);
        }
    }
}

#define WORKER(name, priority) { #name, name##_task, name##_stack, LENGTH(name##_stack), priority }
static const struct {
    const char *name;
    TaskFunction_t entry;
    StackType_t *stack;
    configSTACK_DEPTH_TYPE words;
    UBaseType_t priority;
} workers[TASKS] = {
    WORKER(acquire, 3), WORKER(filter, 2), WORKER(encode, 2),
    WORKER(uart, 1), WORKER(diagnostics, 4)
};

static void publish(uint32_t seq)
{
    uint32_t stats[FW_STATS_WORDS] = {0};
    stats[0] = 0x00000400;
    stats[2] = configTICK_RATE_HZ;
    stats[3] = board_flash_used();
    stats[4] = board_ram_used();
    stats[5] = 256u * 1024u;
    stats[6] = 64u * 1024u;
    /* Счётчик каждой причины имеет единственного писателя. */
    stats[7] = discarded + blocked_readings;
    stats[10] = noise;
    stats[11] = uart_rx_irqs;
    stats[12] = bad_commands;
    stats[13] = scenario;
    stats[14] = generated;
    stats[15] = transmitted;
    stats[16] = commands;
    for (unsigned i = 0; i < TASKS; ++i)
        stats[19 + i * 5] = workers[i].words * sizeof(StackType_t);
    monitor_tasks(stats);
    for (unsigned i = 0; i < QUEUES; ++i) {
        uint32_t *q = stats + 43 + i * 3;
        q[0] = uxQueueMessagesWaiting(pipes[i].handle);
        q[1] = storage[i].count;
        q[2] = pipes[i].peak;
        if (q[2] < q[0]) q[2] = q[0];
        stats[7] += pipes[i].drops;
    }
    Frame frame;
    diagnostic(stats, seq, &frame);
    Pipe *report = &pipes[REPORT];
    if (uxQueueMessagesWaiting(report->handle)) ++report->drops;
    xQueueOverwrite(report->handle, &frame);
    report->peak = 1;
    xTaskNotifyGive(handles[UART]);
}

int main(void)
{
    taskDISABLE_INTERRUPTS();
    for (unsigned i = 0; i < QUEUES; ++i) {
        pipes[i].handle = xQueueCreateStatic(storage[i].count, storage[i].width,
                                             storage[i].data, &pipes[i].state);
        configASSERT(pipes[i].handle != NULL);
    }
    resume_filter = xSemaphoreCreateBinaryStatic(&resume_storage);
    configASSERT(resume_filter != NULL);
    for (unsigned i = 0; i < TASKS; ++i) {
        handles[i] = xTaskCreateStatic(workers[i].entry, workers[i].name,
                                       workers[i].words, NULL, workers[i].priority,
                                       workers[i].stack, &controls[i]);
        configASSERT(handles[i] != NULL);
    }
    TimerHandle_t timer = xTimerCreateStatic("sample", pdMS_TO_TICKS(SAMPLE_MS),
                                             pdTRUE, NULL, sample_timer, &timer_storage);
    configASSERT(timer != NULL);
    if (xTimerStart(timer, 0) != pdPASS) board_panic();
    board_init();
    vTaskStartScheduler();
    board_panic();
}
