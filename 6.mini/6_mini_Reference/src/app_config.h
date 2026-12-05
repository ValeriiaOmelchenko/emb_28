#pragma once
/*
 * Уся конфігурація в одному місці: піни, таймінги, задачі.
 * Константи - з типом і одиницями в назві (стиль курсу).
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

/* ---- Входи: кнопка/датчик на GND, підтяжка до 3V3, активний рівень LOW ----
 * Тільки RTC GPIO 0-21 (потрібні для пробудження ext1), не strapping 0/3/45/46, не USB 19/20. */
#define PIN_REQ_A   GPIO_NUM_4
#define PIN_REQ_B   GPIO_NUM_5
#define PIN_DOOR_A  GPIO_NUM_6
#define PIN_DOOR_B  GPIO_NUM_7
#define PIN_SERVICE GPIO_NUM_8

/* ---- Світлодіоди: GPIO - резистор - LED - GND, світить = HIGH ---- */
#define PIN_LOCK_A GPIO_NUM_9  /* світить = замкнено */
#define PIN_LOCK_B GPIO_NUM_10
#define PIN_CYCLE  GPIO_NUM_11 /* жовтий */
#define PIN_ALARM  GPIO_NUM_12 /* червоний */
#define PIN_HEART  GPIO_NUM_13 /* зелений */

#define LED_ON  UINT32_C(1)
#define LED_OFF UINT32_C(0)

/* ---- Кнопки і датчики ---- */
#define DEBOUNCE_MS        UINT32_C(20)   /* стабільний рівень стільки часу = брязкіт скінчився */
#define DEBOUNCE_SAMPLE_MS UINT32_C(5)    /* крок опитування, лише поки вхід "неспокійний" */
#define DOOR_FAULT_MS      UINT32_C(500)  /* датчик дверей не стабілізувався - несправний */
#define SERVICE_HOLD_MS    UINT32_C(3000) /* скидання тривоги / аварійного режиму */
#define EMERGENCY_HOLD_MS  UINT32_C(2000) /* REQ_A + REQ_B разом */

/* ---- Індикація ---- */
#define HEART_PERIOD_MS      UINT32_C(1000)
#define HEART_ON_MS          UINT32_C(100)
#define CYCLE_BLINK_HALF_MS  UINT32_C(250) /* 2 Гц */
#define WARN_BLINK_HALF_MS   UINT32_C(500) /* 1 Гц */
#define TAMPER_BLINK_HALF_MS UINT32_C(100) /* 5 Гц */

/* ---- Енергія ---- */
#define IDLE_SLEEP_MS UINT32_C(60000)
#ifndef AIRLOCK_SLEEP_ENABLE
#define AIRLOCK_SLEEP_ENABLE 1 /* прапорець для #if: без касту (env:no_sleep ставить 0) */
#endif

/* ---- Задачі ----
 * HEART найвищий: робота в ньому - мікросекунди, а відставати він не має права.
 * CONTROL нижче, але вище за все, що друкує: реакція кнопка -> LED не залежить від консолі.
 * LOGGER найнижчий: друк повільний (UART 115200 = ~87 мкс на символ), йому можна чекати. */
#define HEART_PRIO   ((UBaseType_t)6)
#define CONTROL_PRIO ((UBaseType_t)5)
#define LOGGER_PRIO  ((UBaseType_t)2)

/* Розміри стеків у байтах (у ESP-IDF стек задачі задається в байтах).
 * Правило: виміряний пік (звіт SERVICE, поле used_peak після 10 хв і всіх сценаріїв) x 1,5,
 * округлити вгору до 512. Таблиця вимірів і розрахунок - у README, розділ "Ресурси". */
#define HEART_STACK_BYTES   UINT32_C(2048)
#define CONTROL_STACK_BYTES UINT32_C(3072)
#define LOGGER_STACK_BYTES  UINT32_C(3584)

/* ---- Консоль і журнал ---- */
#define LOG_QUEUE_LEN           ((UBaseType_t)32) /* стільки подій витримує сплеск, поки логер друкує звіт */
#define LOG_LINE_BYTES          ((size_t)120)
#define LOG_FLUSH_TIMEOUT_MS    UINT32_C(500)
#define JOURNAL_LOCK_TIMEOUT_MS UINT32_C(10)  /* логер тримає mutex лише на memcpy ~300 Б */
#define REPORT_LOCK_TIMEOUT_MS  UINT32_C(100)

static_assert(HEART_ON_MS < HEART_PERIOD_MS, "HEART: спалах коротший за період");
static_assert(DEBOUNCE_SAMPLE_MS < DEBOUNCE_MS, "за вікно debounce має бути кілька семплів");
static_assert(DEBOUNCE_MS < DOOR_FAULT_MS, "FAULT лише після кількох вікон debounce");
static_assert((HEART_PRIO > CONTROL_PRIO) && (CONTROL_PRIO > LOGGER_PRIO), "порядок пріоритетів");
static_assert(LOG_LINE_BYTES >= (size_t)64, "рядок звіту не влізе");

/* Час у мс від старту (esp_timer, 64 біти мкс). uint32_t переповнюється за 49,7 доби,
 * тому всюди порівнюємо лише беззнакову різницю (now - start) >= timeout. */
static inline uint32_t app_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / INT64_C(1000));
}
