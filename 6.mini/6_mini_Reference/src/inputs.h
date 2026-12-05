#pragma once
/*
 * П'ять цифрових входів: debounce через вимкнення переривання.
 *
 * Кнопки (REQ_A, REQ_B, SERVICE): ISR на першому фронті вимикає своє переривання і будить
 * задачу; подія PRESS - одразу (реакція < 1 мс, а не "вікно debounce"). Переривання
 * вмикається назад лише після стабільного "відпущено" протягом DEBOUNCE_MS.
 *
 * Датчики дверей (DOOR_A, DOOR_B): ISR так само вимикає переривання, а задача підтверджує
 * новий рівень (стабільний DEBOUNCE_MS) - хибна "відчинено" від завади означала б хибну
 * тривогу. Якщо рівень не стабілізувався за DOOR_FAULT_MS - FAULT, і двері вважаються
 * відчиненими (fail-safe: несправний датчик не має мовчки вимикати захист).
 */
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef enum {
    IN_REQ_A,
    IN_REQ_B,
    IN_DOOR_A,
    IN_DOOR_B,
    IN_SERVICE,
    IN_COUNT
} input_id_t;

typedef enum {
    INPUT_EV_PRESS,      /* кнопка: натиснули (перший фронт) */
    INPUT_EV_RELEASE,    /* кнопка: стабільно відпущена */
    INPUT_EV_OPEN,       /* двері: стабільно "відчинено" (або FAULT) */
    INPUT_EV_CLOSE,      /* двері: стабільно "зачинено" */
    INPUT_EV_FAULT,      /* двері: не стабілізувався за DOOR_FAULT_MS */
    INPUT_EV_FAULT_CLEAR /* двері: знову стабільний */
} input_event_t;

typedef void (*input_cb_t)(input_event_t ev, input_id_t id, uint32_t now_ms);

#define INPUTS_NO_DEADLINE UINT32_MAX

void        inputs_init(TaskHandle_t owner);
void        inputs_start(input_cb_t cb);
void        inputs_on_notify(uint32_t bits, uint32_t now_ms, input_cb_t cb);
void        inputs_poll(uint32_t now_ms, input_cb_t cb);
uint32_t    inputs_ms_to_poll(void);
bool        inputs_is_active(input_id_t id);
uint32_t    inputs_held_ms(input_id_t id, uint32_t now_ms);
bool        inputs_busy(void);
gpio_num_t  inputs_pin(input_id_t id);
const char *inputs_name(input_id_t id);
uint64_t    inputs_wake_pin_mask(void);
