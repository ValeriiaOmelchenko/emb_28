/*
 * app_buttons.c - кнопки на EXTI, debounce, лічильник деталей (6.5).
 *
 * Debounce через вимкнення переривання:
 *   1. Перший же фронт -> ISR робить корисну роботу і ВИМИКАЄ своє переривання (NVIC).
 *      Брязкіт далі просто не доходить до процесора.
 *   2. Задача button_task опитує пін і чекає, поки кнопка буде стабільно «відпущена»
 *      DEBOUNCE_STABLE_MS поспіль.
 *   3. Лише тоді чистимо прапорці EXTI/NVIC і вмикаємо переривання назад.
 * В ISR немає ні вікон часу, ні рахування брязкоту.
 *
 * Відмінність від ESP32: на STM32 лінія EXTI одна на НОМЕР піна для всіх портів
 * (PA0, PB0, PC0 ділять EXTI0). Тому кнопки на PA0 і PB1, а не на PA0 і PB0:
 * кожна має власний IRQ, і HAL_NVIC_DisableIRQ вимикає рівно одну кнопку.
 * На ESP32 gpio_intr_disable() працює на конкретному GPIO.
 */
#include <stdatomic.h>

#include "app.h"

#include "main.h"

typedef struct {
    GPIO_TypeDef *port;
    uint16_t pin;
    IRQn_Type irq;
} button_t;

/* Таблиця в флеші: static const */
static const button_t k_buttons[] = {
    { BTN_A_GPIO_Port, BTN_A_Pin, BTN_A_EXTI_IRQn }, /* A: датчик деталей / тригер логера */
    { BTN_B_GPIO_Port, BTN_B_Pin, BTN_B_EXTI_IRQn }, /* B: аварійна зупинка */
};
#define BUTTON_A     UINT32_C(0)
#define BUTTON_B     UINT32_C(1)
#define BUTTON_COUNT (sizeof(k_buttons) / sizeof(k_buttons[0]))

static_assert(BUTTON_COUNT <= 32U, "one notification bit per button");

static StackType_t s_button_stack[STACK_BUTTON_WORDS];
static StaticTask_t s_button_tcb;
static TaskHandle_t s_button_task;

/* Спільні з ISR дані.
 * Cortex-M4 - одне ядро, 32-бітний load/store атомарний, але «прочитати й обнулити»
 * (read-modify-write) - вже ні: ISR може влізти між читанням і записом.
 * stdatomic на M4 компілюється в LDREX/STREX - без вимкнення переривань.
 * На ESP32-S3 (два ядра) той самий код теж коректний; альтернатива там - spinlock portMUX. */
static atomic_uint s_parts;         /* деталі з моменту останнього app_parts_take() */
static atomic_bool s_conveyor_on;   /* FSM дозволяє рахувати лише в STATE_RUN */

void app_conveyor_enable(bool on)
{
    atomic_store(&s_conveyor_on, on);
}

uint32_t app_parts_take(void)
{
    return atomic_exchange(&s_parts, 0U);
}

/* ---------- ISR (HAL викликає з EXTIx_IRQHandler, пріоритет 6) ---------- */
void HAL_GPIO_EXTI_Callback(uint16_t pin)
{
    if (s_button_task == NULL) {
        return; /* натиснули під час старту, до app_init() */
    }
    BaseType_t woken = pdFALSE;

    if (pin == BTN_A_Pin) {
        HAL_NVIC_DisableIRQ(BTN_A_EXTI_IRQn);
        if (atomic_load(&s_conveyor_on)) {
            atomic_fetch_add(&s_parts, 1U);           /* 6.5: лічильник +1 прямо в ISR */
        } else {
            app_post_event_from_isr(EV_BTN_A, &woken); /* у LOGGER це тригер (6.6) */
        }
        (void)xTaskNotifyFromISR(s_button_task, UINT32_C(1) << BUTTON_A, eSetBits, &woken);
    } else if (pin == BTN_B_Pin) {
        HAL_NVIC_DisableIRQ(BTN_B_EXTI_IRQn);
        app_alarm_trigger_from_isr(&woken);            /* будимо найпріоритетнішу задачу */
        (void)xTaskNotifyFromISR(s_button_task, UINT32_C(1) << BUTTON_B, eSetBits, &woken);
    } else {
        /* інших EXTI немає */
    }
    /* Якщо розбудили задачу з пріоритетом вище за перервану - перемкнутись одразу після ISR */
    portYIELD_FROM_ISR(woken);
}

/* ---------- Debounce-задача ---------- */
static bool is_released(const button_t *b)
{
    return HAL_GPIO_ReadPin(b->port, b->pin) == GPIO_PIN_SET; /* pull-up: відпущена = 1 */
}

static void rearm(const button_t *b)
{
    __HAL_GPIO_EXTI_CLEAR_IT(b->pin);  /* фронти брязкоту, що встигли записатись у EXTI->PR */
    HAL_NVIC_ClearPendingIRQ(b->irq);
    HAL_NVIC_EnableIRQ(b->irq);
}

static void button_task(void *arg)
{
    (void)arg;
    uint32_t pending = 0U;                  /* кнопки, що чекають відпускання */
    uint32_t stable_ms[BUTTON_COUNT] = { 0U };

    for (;;) {
        uint32_t bits = 0U;
        /* Немає чого чекати - спимо до наступного натискання. Інакше опитуємо раз на 5 мс. */
        TickType_t wait = (pending == 0U) ? portMAX_DELAY : pdMS_TO_TICKS(DEBOUNCE_POLL_MS);
        if (xTaskNotifyWait(0U, UINT32_MAX, &bits, wait) == pdTRUE) {
            pending |= bits;
            for (uint32_t i = 0U; i < BUTTON_COUNT; i++) {
                if ((bits & (UINT32_C(1) << i)) != 0U) {
                    stable_ms[i] = 0U;
                }
            }
            continue;
        }

        for (uint32_t i = 0U; i < BUTTON_COUNT; i++) {
            if ((pending & (UINT32_C(1) << i)) == 0U) {
                continue;
            }
            if (is_released(&k_buttons[i])) {
                stable_ms[i] += DEBOUNCE_POLL_MS;
            } else {
                stable_ms[i] = 0U; /* ще тримають або брязкіт при відпусканні */
            }
            if (stable_ms[i] >= DEBOUNCE_STABLE_MS) {
                pending &= ~(UINT32_C(1) << i);
                rearm(&k_buttons[i]);
            }
        }
    }
}

void app_buttons_init(void)
{
    s_button_task = xTaskCreateStatic(button_task, "button", STACK_BUTTON_WORDS, NULL, PRIO_BUTTON,
                                      s_button_stack, &s_button_tcb);
    configASSERT(s_button_task != NULL);
}
