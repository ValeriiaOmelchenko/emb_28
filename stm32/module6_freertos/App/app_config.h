/*
 * app_config.h - усі числові налаштування застосунку в одному місці.
 *
 * C17: константи - #define з типом (UINT32_C, (UBaseType_t)), у дужках.
 * const-змінна в C не є константним виразом, тож для розміру масиву не годиться.
 */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#include <stdint.h>
#include <assert.h>

#include "FreeRTOS.h"

/* ---------- Пріоритети задач (0 = Idle) ----------
 * configMAX_PRIORITIES тут 56 (так налаштовує CMSIS-RTOS v2), в ESP-IDF - 25.
 * Більше число = важливіша задача, як і на ESP32. */
#define PRIO_LOG          ((UBaseType_t)1)   /* gatekeeper UART: друк ніколи не важливіший за логіку */
#define PRIO_HEARTBEAT    ((UBaseType_t)1)
#define PRIO_SENSOR       ((UBaseType_t)2)   /* producers (6.3) */
#define PRIO_HUB          ((UBaseType_t)2)   /* consumer (6.3) */
#define PRIO_REPORT       ((UBaseType_t)2)
#define PRIO_CONTROL      ((UBaseType_t)3)   /* кінцевий автомат (6.4) */
#define PRIO_BUTTON       ((UBaseType_t)4)   /* debounce: повертає переривання кнопок */
#define PRIO_ALARM        ((UBaseType_t)5)   /* аварійна зупинка (6.5) - найвища */

/* ---------- Стеки задач - у СЛОВАХ (StackType_t = 4 байти) ----------
 * На ESP-IDF xTaskCreate(..., 2048, ...) - це 2048 БАЙТІВ.
 * Тут xTaskCreateStatic(..., 256, ...) - це 256 слів = 1024 байти.
 * Реальний запас видно командою 's' (колонка "stack free"). */
#define STACK_LOG_WORDS        UINT32_C(192)
#define STACK_HEARTBEAT_WORDS  UINT32_C(128)
#define STACK_SENSOR_WORDS     UINT32_C(128)
#define STACK_HUB_WORDS        UINT32_C(160)
#define STACK_REPORT_WORDS     UINT32_C(320)
#define STACK_CONTROL_WORDS    UINT32_C(448)
#define STACK_BUTTON_WORDS     UINT32_C(128)
#define STACK_ALARM_WORDS      UINT32_C(320)

/* ---------- Черги ---------- */
#define LOG_QUEUE_LEN          ((UBaseType_t)10)
#define LOG_LINE_LEN           UINT32_C(128)   /* байтів; кирилиця в UTF-8 - 2 байти на літеру */
#define EVENT_QUEUE_LEN        ((UBaseType_t)8)
#define SENSOR_QUEUE_LEN       ((UBaseType_t)6)

/* ---------- Таймінги ---------- */
#define HEARTBEAT_STEP_MS        UINT32_C(100)
#define REPORT_PERIOD_MS         UINT32_C(1000)
#define DEBOUNCE_STABLE_MS       UINT32_C(30)   /* кнопка має бути «відпущена» стільки часу поспіль */
#define DEBOUNCE_POLL_MS         UINT32_C(5)
#define LOG_ENQUEUE_TIMEOUT_MS   UINT32_C(50)
#define LOG_TX_TIMEOUT_MS        UINT32_C(100)  /* 128 байтів на 115200 - ~11 мс */
#define LOG_FLUSH_TIMEOUT_MS     UINT32_C(1000)
#define LOGGER_WAKE_PERIOD_S     UINT32_C(10)   /* 6.6: планова перевірка раз на 10 с */
#define LOGGER_EVENT_WAIT_MS     UINT32_C(50)   /* скільки чекати подію після пробудження */
#define TRANSFER_WAIT_MS         UINT32_C(4000) /* 6.6: чекаємо відповідь рівно 4 с */

/* ---------- Логер (6.6) ---------- */
#define LOGGER_SAMPLES_MAX       UINT32_C(16)   /* скільки останніх вимірювань зберігаємо для передачі */

/* ---------- Статистика runtime (6.2) ---------- */
#define RUNTIME_STATS_HZ         UINT32_C(100000) /* одиниця лічильника - 10 мкс */
#define STATS_TASKS_MAX          UINT32_C(16)

static_assert(LOGGER_WAKE_PERIOD_S >= UINT32_C(1) && LOGGER_WAKE_PERIOD_S <= UINT32_C(65536),
              "RTC wakeup counter is 16-bit (ck_spre = 1 Hz)");
static_assert(DEBOUNCE_STABLE_MS >= DEBOUNCE_POLL_MS, "debounce window must cover at least one poll");
static_assert(LOG_LINE_LEN >= UINT32_C(32), "log line too short");

#endif /* APP_CONFIG_H */
