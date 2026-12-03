/*
 * app.h - публічний інтерфейс модулів застосунку module6_freertos.
 *
 * Модулі (кожен - свій .c, усе статичне, без malloc):
 *   app_main.c    - app_init(), heartbeat LED (6.1), app_fatal()
 *   app_log.c     - UART: gatekeeper-задача на вивід, прийом команд у перериванні
 *   app_buttons.c - EXTI кнопок, debounce через вимкнення переривання, лічильник деталей (6.5)
 *   app_sensors.c - симульовані датчики: producers -> черга -> consumer (6.3)
 *   app_report.c  - спільний звіт під mutex, аварійна задача (6.5)
 *   app_fsm.c     - кінцевий автомат системи (6.4), логер і передача даних (6.6)
 *   app_power.c   - STOP + RTC wakeup, tickless idle (6.6)
 *   app_stats.c   - runtime stats і запас стека задач (6.2, 6.7)
 */
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "app_config.h"

/* ---------- Стани системи (FSM, 6.4) ---------- */
typedef enum {
    STATE_RUN = 0,   /* конвеєр працює: кнопка A рахує деталі, звіт раз на секунду */
    STATE_HALTED,    /* аварійна зупинка: LED горить, лічба заблокована */
    STATE_LOGGER,    /* «ліс»: STOP-режим, пробудження від RTC раз на 10 с */
    STATE_TRANSFER,  /* після тригера: чекаємо відповідь 4 с і передаємо дані */
    STATE_COUNT
} app_state_t;

/* ---------- Події для FSM ---------- */
typedef enum {
    EV_BTN_A = 0,        /* кнопка A, коли конвеєр не рахує (у LOGGER це тригер) */
    EV_RTC_WAKE,         /* RTC розбудив МК із STOP */
    EV_EMERGENCY,        /* аварійна кнопка B (вже оброблена задачею alarm) */
    EV_TRANSFER_TIMEOUT, /* 4 с очікування минули (програмний таймер) */
    EV_CMD_RESET,        /* UART 'r' */
    EV_CMD_LOGGER,       /* UART 'p' */
    EV_CMD_ACK,          /* UART 'a' - «пристрій на тому боці слухає» */
    EV_CMD_STATS,        /* UART 's' */
    EV_CMD_HELP,         /* UART 'h' */
    EV_COUNT
} app_event_t;

/* app_main.c */
void app_init(void);
void app_led_set(bool on);
void app_fatal(const char *what, const char *detail);

/* app_log.c */
void app_log_init(void);
void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void app_log_flush(void);
uint32_t app_log_dropped(void);
uint32_t app_log_uart_errors(void);

/* app_fsm.c */
void app_fsm_init(void);
app_state_t app_state(void);
const char *app_state_name(app_state_t state);
void app_post_event(app_event_t ev);
void app_post_event_urgent(app_event_t ev);
void app_post_event_from_isr(app_event_t ev, BaseType_t *woken);
uint32_t app_events_dropped(void);

/* app_buttons.c */
void app_buttons_init(void);
void app_conveyor_enable(bool on);
uint32_t app_parts_take(void);

/* app_report.c */
void app_report_init(void);
void app_report_set_sensor(uint8_t sensor_id, int16_t value);
void app_report_clear_halt(void);
uint64_t app_parts_total(void);
void app_alarm_trigger_from_isr(BaseType_t *woken);

/* app_sensors.c */
#define SENSOR_TEMP  UINT8_C(0)   /* температура, 0,1 °C */
#define SENSOR_HUM   UINT8_C(1)   /* вологість, 0,1 % */
#define SENSOR_COUNT UINT8_C(2)

void app_sensors_init(void);
int16_t app_sensor_simulate(uint8_t sensor_id, uint32_t step, uint32_t *rng_state);
uint32_t app_sensor_dropped(void);

/* app_power.c */
void app_power_init(void);
void app_power_stop_until_wakeup(uint32_t wake_period_s);

/* app_stats.c */
void app_stats_print(void);

#endif /* APP_H */
