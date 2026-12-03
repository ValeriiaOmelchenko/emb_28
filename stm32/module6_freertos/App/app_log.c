/*
 * app_log.c - UART1 (PA9 TX / PA10 RX, 115200 8N1).
 *
 * Вивід: патерн «gatekeeper». UART торкається лише одна задача (log_task), решта кладуть
 * готові рядки в чергу. Mutex на printf не потрібен, і задача з високим пріоритетом не
 * чекає, поки повільний UART допише чужий рядок.
 *   На ESP-IDF ESP_LOGI сам бере lock на UART і друкує в контексті задачі, що логує;
 *   на STM32 HAL цього за нас ніхто не робить.
 *
 * Передача: HAL_UART_Transmit_IT + повідомлення задачі (task notification) з колбека.
 * Прийом: по 1 байту в перериванні, байт -> подія FSM.
 */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "app.h"

#include "main.h"
#include "queue.h"

extern UART_HandleTypeDef huart1;

typedef struct {
    char text[LOG_LINE_LEN];
    TaskHandle_t flush_waiter; /* != NULL: це не рядок, а маркер «повідом мене, коли все надіслано» */
} log_line_t;

static StaticQueue_t s_log_queue_cb;
static uint8_t s_log_queue_storage[LOG_QUEUE_LEN * sizeof(log_line_t)];
static QueueHandle_t s_log_queue;

static StackType_t s_log_stack[STACK_LOG_WORDS];
static StaticTask_t s_log_tcb;
static TaskHandle_t s_log_task;

static uint8_t s_rx_byte;
static atomic_uint s_dropped;      /* рядки, що не влізли в чергу */
static atomic_uint s_uart_errors;  /* ORE/FE/NE: «Trust No Pin» стосується й UART */

/* ---------- Публічний API (лише з задач, НЕ з ISR) ---------- */
void app_log(const char *fmt, ...)
{
    log_line_t line = { .flush_waiter = NULL };
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(line.text, sizeof(line.text) - 2U, fmt, args); /* -2: місце під \r\n */
    va_end(args);
    if (n < 0) {
        return;
    }
    size_t len = strlen(line.text);
    line.text[len] = '\r';
    line.text[len + 1U] = '\n';
    line.text[len + 2U] = '\0';

    if (xQueueSend(s_log_queue, &line, pdMS_TO_TICKS(LOG_ENQUEUE_TIMEOUT_MS)) != pdPASS) {
        atomic_fetch_add(&s_dropped, 1U);
    }
}

/* Блокує, доки всі рядки, поставлені в чергу ДО виклику, не вийдуть з UART.
 * Потрібно перед STOP: у STOP USART без тактування, недописаний рядок обірветься. */
void app_log_flush(void)
{
    log_line_t marker = { .text = "", .flush_waiter = xTaskGetCurrentTaskHandle() };
    (void)ulTaskNotifyTake(pdTRUE, 0); /* скинути старе повідомлення, якщо було */
    if (xQueueSend(s_log_queue, &marker, pdMS_TO_TICKS(LOG_FLUSH_TIMEOUT_MS)) == pdPASS) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LOG_FLUSH_TIMEOUT_MS));
    }
}

uint32_t app_log_dropped(void)
{
    return atomic_load(&s_dropped);
}

uint32_t app_log_uart_errors(void)
{
    return atomic_load(&s_uart_errors);
}

/* ---------- Задача-gatekeeper ---------- */
static void log_task(void *arg)
{
    (void)arg;
    log_line_t line;

    /* Прийом запускаємо тут, а не в main(): колбек шле події в чергу FSM,
     * яка на цей момент гарантовано створена. */
    if (HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1U) != HAL_OK) {
        app_fatal("uart", "rx start");
    }

    for (;;) {
        (void)xQueueReceive(s_log_queue, &line, portMAX_DELAY);

        if (line.flush_waiter != NULL) {
            /* Усе, що було в черзі перед маркером, уже надіслано (черга - FIFO) */
            xTaskNotifyGive(line.flush_waiter);
            continue;
        }

        uint16_t len = (uint16_t)strlen(line.text);
        (void)ulTaskNotifyTake(pdTRUE, 0);
        if (HAL_UART_Transmit_IT(&huart1, (uint8_t *)line.text, len) != HAL_OK) {
            atomic_fetch_add(&s_uart_errors, 1U);
            continue;
        }
        /* Чекаємо HAL_UART_TxCpltCallback. Буфер line живе в стеку цієї задачі,
         * тому виходити з циклу до кінця передачі не можна. */
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LOG_TX_TIMEOUT_MS)) == 0U) {
            (void)HAL_UART_AbortTransmit(&huart1);
            atomic_fetch_add(&s_uart_errors, 1U);
        }
    }
}

void app_log_init(void)
{
    s_log_queue = xQueueCreateStatic(LOG_QUEUE_LEN, sizeof(log_line_t), s_log_queue_storage, &s_log_queue_cb);
    configASSERT(s_log_queue != NULL);
    vQueueAddToRegistry(s_log_queue, "log_q"); /* ім'я видно у вікні FreeRTOS Queues у CubeIDE */

    s_log_task = xTaskCreateStatic(log_task, "log", STACK_LOG_WORDS, NULL, PRIO_LOG, s_log_stack, &s_log_tcb);
    configASSERT(s_log_task != NULL);
}

/* ---------- Колбеки HAL (контекст ISR USART1, пріоритет 6) ---------- */
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    if ((huart->Instance != USART1) || (s_log_task == NULL)) {
        return;
    }
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_log_task, &woken);
    portYIELD_FROM_ISR(woken);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance != USART1) {
        return;
    }
    BaseType_t woken = pdFALSE;
    switch (s_rx_byte) {
    case 'r': app_post_event_from_isr(EV_CMD_RESET, &woken);  break;
    case 'p': app_post_event_from_isr(EV_CMD_LOGGER, &woken); break;
    case 'a': app_post_event_from_isr(EV_CMD_ACK, &woken);    break;
    case 's': app_post_event_from_isr(EV_CMD_STATS, &woken);  break;
    case 'h':
    case '?': app_post_event_from_isr(EV_CMD_HELP, &woken);   break;
    default:  break; /* \r, \n та інше ігноруємо */
    }
    (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1U); /* наступний байт */
    portYIELD_FROM_ISR(woken);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance != USART1) {
        return;
    }
    /* Overrun / шум / помилка кадру: HAL зупиняє прийом. Без перезапуску команди
     * з терміналу більше не прийдуть - класичний «UART мовчить після першого збою». */
    atomic_fetch_add(&s_uart_errors, 1U);
    (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1U);
}
