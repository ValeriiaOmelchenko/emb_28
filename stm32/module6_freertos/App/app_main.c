/*
 * app_main.c - старт застосунку, heartbeat LED (6.1), аварійний вихід.
 */
#include "app.h"

#include "main.h"

/* ---------- LED на PC13: світиться НИЗЬКИМ рівнем (катод на піні) ---------- */
void app_led_set(bool on)
{
    HAL_GPIO_WritePin(LED_GPIO_Port, LED_Pin, on ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

/* ---------- Heartbeat (6.1): строго періодична задача на vTaskDelayUntil ----------
 * LED показує стан FSM:
 *   RUN      - короткий спалах раз на секунду
 *   HALTED   - горить постійно
 *   LOGGER   - вимкнений (економимо енергію)
 *   TRANSFER - швидке блимання 5 Гц
 * FreeRTOS 10.3.1 у CubeF4 ще не має xTaskDelayUntil() (з'явився у 10.4.3, ESP-IDF 5 його має),
 * тому тут vTaskDelayUntil(). */
static StackType_t s_heartbeat_stack[STACK_HEARTBEAT_WORDS];
static StaticTask_t s_heartbeat_tcb;

static void heartbeat_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t step = 0U;

    for (;;) {
        bool on = false;
        switch (app_state()) {
        case STATE_RUN:      on = (step % UINT32_C(10)) == 0U; break;
        case STATE_HALTED:   on = true;                        break;
        case STATE_TRANSFER: on = (step % UINT32_C(2)) == 0U;  break;
        case STATE_LOGGER:
        default:             on = false;                       break;
        }
        app_led_set(on);
        step++;
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(HEARTBEAT_STEP_MS));
    }
}

/* ---------- Перевірка пріоритетів NVIC ----------
 * Головна пастка FreeRTOS на Cortex-M: ISR, що викликає ...FromISR, має пріоритет
 * ЧИСЛОВО >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY (5). 0..4 - «вище за ядро»,
 * ядро їх не маскує, і виклик API звідти тихо ламає списки задач.
 * На ESP32 такої межі для звичайних переривань немає. */
static void check_irq_priority(IRQn_Type irq)
{
    configASSERT(NVIC_GetPriority(irq) >= (uint32_t)configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY);
}

void app_init(void)
{
    check_irq_priority(EXTI0_IRQn);
    check_irq_priority(EXTI1_IRQn);
    check_irq_priority(USART1_IRQn);
    check_irq_priority(RTC_WKUP_IRQn);

    /* Порядок: спершу черги/mutex, яких торкаються ISR і інші задачі.
     * Після першого виклику API FreeRTOS до старту планувальника переривання
     * з пріоритетом >= 5 замасковані (BASEPRI), тож ISR не побачать «напівготову» систему. */
    app_log_init();
    app_fsm_init();
    app_report_init();
    app_sensors_init();
    app_buttons_init();
    app_power_init();

    TaskHandle_t h = xTaskCreateStatic(heartbeat_task, "heartbeat", STACK_HEARTBEAT_WORDS, NULL,
                                       PRIO_HEARTBEAT, s_heartbeat_stack, &s_heartbeat_tcb);
    configASSERT(h != NULL);
}

/* ---------- Аварійний вихід (stack overflow, malloc failed, помилка HAL) ----------
 * Система вже в невідомому стані: ні черг, ні HAL з таймаутами (тік може стояти).
 * Пишемо в UART напряму регістрами, вмикаємо LED і зупиняємось.
 * Причину видно і в дебагері: змінні g_fatal_what / g_fatal_detail. */
const char *volatile g_fatal_what;
const char *volatile g_fatal_detail;

static void fatal_puts(const char *s)
{
    while ((s != NULL) && (*s != '\0')) {
        while ((USART1->SR & USART_SR_TXE) == 0U) {
        }
        USART1->DR = (uint8_t)*s++;
    }
}

void app_fatal(const char *what, const char *detail)
{
    taskDISABLE_INTERRUPTS();
    g_fatal_what = what;
    g_fatal_detail = detail;
    app_led_set(true);
    fatal_puts("\r\n*** FATAL: ");
    fatal_puts(what);
    fatal_puts(" ");
    fatal_puts(detail);
    fatal_puts("\r\n");
    for (;;) {
    }
}
