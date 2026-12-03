/*
 * app_stats.c - що відбувається всередині RTOS (6.2, 6.7).
 *
 * Команда 's' друкує для кожної задачі: стан, пріоритет, вільний стек (мінімум за весь час)
 * і частку процесорного часу.
 *
 * На ESP32 у 6.2 ми дивились SystemView. На STM32 з китайським ST-Link SystemView/RTT
 * недоступні (потрібен J-Link), зате є:
 *   - ця таблиця в UART;
 *   - у дебагері CubeIDE: Window -> Show View -> FreeRTOS -> Task List / Queues / Timers.
 *
 * vTaskList()/vTaskGetRunTimeStats() у FreeRTOS 10.3.1 пишуть через sprintf без
 * контролю довжини буфера, тому беремо сирі дані uxTaskGetSystemState() і друкуємо самі.
 */
#include <stdio.h>

#include "app.h"

#include "main.h"

/* ---------- Лічильник для runtime stats: DWT CYCCNT ----------
 * Окремий апаратний таймер не потрібен: у Cortex-M4 є лічильник тактів ядра.
 * Але 32 біти на 96 МГц переповнюються за ~44 с, а FreeRTOS рахує частки від
 * загального часу. Тому переводимо такти в одиниці по 10 мкс і накопичуємо
 * (переповнення - через ~11,9 год).
 * Викликається ядром при кожному перемиканні контексту (PendSV) і в
 * uxTaskGetSystemState() під зупиненим планувальником - одночасно двох викликів немає. */
static uint32_t s_last_cycles;
static uint32_t s_rest_cycles;
static uint32_t s_runtime_units;

void configureTimerForRunTimeStats(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_last_cycles = 0U;
    s_rest_cycles = 0U;
    s_runtime_units = 0U;
}

unsigned long getRunTimeCounterValue(void)
{
    uint32_t now = DWT->CYCCNT;
    s_rest_cycles += now - s_last_cycles; /* беззнакова різниця переживає переповнення */
    s_last_cycles = now;

    uint32_t cycles_per_unit = SystemCoreClock / RUNTIME_STATS_HZ;
    s_runtime_units += s_rest_cycles / cycles_per_unit;
    s_rest_cycles %= cycles_per_unit;
    return s_runtime_units;
}

/* ---------- Друк ---------- */
static TaskStatus_t s_status[STATS_TASKS_MAX]; /* ~0,6 КБ: static, щоб не з'їсти стек задачі */

static char state_char(eTaskState s)
{
    switch (s) {
    case eRunning:   return 'X';
    case eReady:     return 'R';
    case eBlocked:   return 'B';
    case eSuspended: return 'S';
    case eDeleted:   return 'D';
    case eInvalid:
    default:         return '?';
    }
}

void app_stats_print(void)
{
    uint32_t total_runtime = 0U;
    UBaseType_t n = uxTaskGetSystemState(s_status, STATS_TASKS_MAX, &total_runtime);
    if (n == 0U) {
        app_log("[stats] more than %lu tasks, increase STATS_TASKS_MAX", (unsigned long)STATS_TASKS_MAX);
        return;
    }

    app_log("[stats] state=%s uptime=%lu ms", app_state_name(app_state()),
            (unsigned long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
    /* usStackHighWaterMark - у СЛОВАХ (на ESP-IDF uxTaskGetStackHighWaterMark - у байтах) */
    app_log("%-10s st prio  stack free  cpu", "task");
    uint32_t total_pct_base = total_runtime / UINT32_C(100);
    for (UBaseType_t i = 0U; i < n; i++) {
        const TaskStatus_t *t = &s_status[i];
        uint32_t pct = (total_pct_base > 0U) ? (t->ulRunTimeCounter / total_pct_base) : 0U;
        app_log("%-10s %c  %2lu   %4u w (%5u B) %3lu%%", t->pcTaskName, state_char(t->eCurrentState),
                (unsigned long)t->uxCurrentPriority, (unsigned)t->usStackHighWaterMark,
                (unsigned)(t->usStackHighWaterMark * sizeof(StackType_t)), (unsigned long)pct);
    }

    /* newlib-nano не вміє %llu - друкуємо молодші 32 біти (4 млрд деталей нам вистачить) */
    uint64_t parts = app_parts_total();
    app_log("heap free=%u B (min ever %u B); parts total=%lu",
            (unsigned)xPortGetFreeHeapSize(), (unsigned)xPortGetMinimumEverFreeHeapSize(),
            (unsigned long)parts);
    app_log("dropped: log=%lu events=%lu sensors=%lu; uart errors=%lu", (unsigned long)app_log_dropped(),
            (unsigned long)app_events_dropped(), (unsigned long)app_sensor_dropped(),
            (unsigned long)app_log_uart_errors());
}
