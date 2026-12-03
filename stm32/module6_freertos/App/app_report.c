/*
 * app_report.c - системний звіт і аварійна зупинка (6.5).
 *
 * Спільний ресурс - структура звіту з рядком. Її пишуть три задачі:
 *   report_task (раз на секунду) - деталі/хв + останні значення датчиків;
 *   hub_task (app_sensors.c)     - нові значення датчиків;
 *   alarm_task                   - "SYSTEM HALTED!".
 * Без mutex alarm_task (пріоритет 5) може витіснити report_task (2) посеред snprintf
 * і в UART піде половина одного рядка + половина іншого.
 *
 * Mutex FreeRTOS має успадкування пріоритету: поки alarm_task чекає mutex, report_task
 * тимчасово отримує пріоритет 5 і швидко звільняє ресурс (захист від priority inversion).
 * Семафор (xSemaphoreCreateBinary) цього не вміє - для спільних даних беремо mutex.
 */
#include <stdio.h>
#include <string.h>

#include "app.h"

#include "main.h"
#include "semphr.h"

typedef struct {
    char line[LOG_LINE_LEN - 2U]; /* -2: app_log додає \r\n */
    int16_t sensor[SENSOR_COUNT];
    bool sensor_valid[SENSOR_COUNT];
    bool halted;
} report_t;

static report_t s_report;
static StaticSemaphore_t s_report_mutex_cb;
static SemaphoreHandle_t s_report_mutex;

/* 64-бітний лічильник на 32-бітному ядрі: запис - це ДВІ інструкції STR.
 * Читач може побачити нову молодшу половину і стару старшу.
 * Тут достатньо критичної секції: вона коротка (кілька тактів).
 *   STM32:    taskENTER_CRITICAL() - маскує переривання з пріоритетом >= 5 (BASEPRI).
 *   ESP32-S3: portENTER_CRITICAL(&spinlock) - ще й spinlock проти другого ядра. */
static uint64_t s_parts_total;

/* ---------- API ---------- */
static void report_lock(void)
{
    /* Таймаут, а не portMAX_DELAY: якщо хтось «забув» віддати mutex - побачимо це одразу */
    if (xSemaphoreTake(s_report_mutex, pdMS_TO_TICKS(REPORT_PERIOD_MS)) != pdTRUE) {
        app_fatal("report mutex", "timeout");
    }
}

static void report_unlock(void)
{
    (void)xSemaphoreGive(s_report_mutex);
}

void app_report_set_sensor(uint8_t sensor_id, int16_t value)
{
    if (sensor_id >= SENSOR_COUNT) {
        return;
    }
    report_lock();
    s_report.sensor[sensor_id] = value;
    s_report.sensor_valid[sensor_id] = true;
    report_unlock();
}

void app_report_clear_halt(void)
{
    report_lock();
    s_report.halted = false;
    (void)snprintf(s_report.line, sizeof(s_report.line), "conveyor restarted");
    report_unlock();
}

uint64_t app_parts_total(void)
{
    taskENTER_CRITICAL();
    uint64_t total = s_parts_total;
    taskEXIT_CRITICAL();
    return total;
}

/* ---------- Звіт раз на секунду ---------- */
static StackType_t s_report_stack[STACK_REPORT_WORDS];
static StaticTask_t s_report_tcb;

static void format_sensor(char *buf, size_t size, int16_t value, bool valid)
{
    if (!valid) {
        (void)snprintf(buf, size, "--");
        return;
    }
    /* Без float у printf: newlib-nano за замовчуванням його не вміє (-u _printf_float + ~10 КБ флешу) */
    const char *sign = (value < 0) ? "-" : "";
    int32_t abs_v = (value < 0) ? -(int32_t)value : (int32_t)value;
    (void)snprintf(buf, size, "%s%ld.%ld", sign, (long)(abs_v / 10), (long)(abs_v % 10));
}

static void report_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    char out[sizeof(s_report.line)];

    for (;;) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(REPORT_PERIOD_MS));

        /* Атомарно «забрати» деталі за останню секунду (LDREX/STREX, див. app_buttons.c) */
        uint32_t parts = app_parts_take();
        taskENTER_CRITICAL();
        s_parts_total += parts;
        uint64_t total = s_parts_total;
        taskEXIT_CRITICAL();

        app_state_t st = app_state();
        if ((st != STATE_RUN) && (st != STATE_HALTED)) {
            continue; /* у логері звіт не друкуємо */
        }

        report_lock();
        if (!s_report.halted) {
            char t[12];
            char h[12];
            format_sensor(t, sizeof(t), s_report.sensor[SENSOR_TEMP], s_report.sensor_valid[SENSOR_TEMP]);
            format_sensor(h, sizeof(h), s_report.sensor[SENSOR_HUM], s_report.sensor_valid[SENSOR_HUM]);
            (void)snprintf(s_report.line, sizeof(s_report.line),
                           "[report] parts=%lu speed=%lu/min T=%s C H=%s %%",
                           (unsigned long)total, (unsigned long)(parts * UINT32_C(60)), t, h);
        }
        memcpy(out, s_report.line, sizeof(out));
        report_unlock();

        /* Друк - вже ПІСЛЯ unlock: mutex тримаємо мінімально, UART повільний */
        app_log("%s", out);
    }
}

/* ---------- Аварійна зупинка: найвищий пріоритет ----------
 * У нормальному стані задача заблокована на ulTaskNotifyTake і CPU не їсть.
 * ISR кнопки B робить vTaskNotifyGiveFromISR -> portYIELD_FROM_ISR, і alarm_task
 * стартує одразу після виходу з переривання, витісняючи будь-яку іншу задачу. */
static StackType_t s_alarm_stack[STACK_ALARM_WORDS];
static StaticTask_t s_alarm_tcb;
static TaskHandle_t s_alarm_task;

void app_alarm_trigger_from_isr(BaseType_t *woken)
{
    vTaskNotifyGiveFromISR(s_alarm_task, woken);
}

static void alarm_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* 1. Те, що має статись НЕГАЙНО: стоп конвеєра і LED */
        app_conveyor_enable(false);
        app_led_set(true);

        /* 2. Безпечний запис у спільний звіт */
        report_lock();
        s_report.halted = true;
        (void)snprintf(s_report.line, sizeof(s_report.line), "SYSTEM HALTED! (send 'r' to restart)");
        report_unlock();

        /* 3. Решту (зміну стану) робить FSM. Подія - в ГОЛОВУ черги, поперед звичайних. */
        app_post_event_urgent(EV_EMERGENCY);
        app_log("!!! EMERGENCY STOP");
    }
}

void app_report_init(void)
{
    s_report_mutex = xSemaphoreCreateMutexStatic(&s_report_mutex_cb);
    configASSERT(s_report_mutex != NULL);
    vQueueAddToRegistry(s_report_mutex, "report_mtx");
    (void)snprintf(s_report.line, sizeof(s_report.line), "starting...");

    TaskHandle_t h = xTaskCreateStatic(report_task, "report", STACK_REPORT_WORDS, NULL, PRIO_REPORT,
                                       s_report_stack, &s_report_tcb);
    configASSERT(h != NULL);

    s_alarm_task = xTaskCreateStatic(alarm_task, "alarm", STACK_ALARM_WORDS, NULL, PRIO_ALARM,
                                     s_alarm_stack, &s_alarm_tcb);
    configASSERT(s_alarm_task != NULL);
}
