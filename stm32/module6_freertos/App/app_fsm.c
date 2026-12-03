/*
 * app_fsm.c - кінцевий автомат системи (6.4) + логер «у лісі» (6.6).
 *
 * Усі зовнішні події (ISR кнопок, RTC, UART, програмний таймер, аварійна задача)
 * приходять в ОДНУ чергу подій. Стан змінює лише control_task - тому сам стан
 * не потребує mutex: у нього один «письменник».
 *
 *              'p'                     кнопка A
 *     RUN ------------> LOGGER ---------------------> TRANSFER
 *      ^                 |   ^  RTC: планова перевірка   |
 *      |                 |   +---------------------------+  'a' або 4 с
 *      | 'r'             | кнопка B
 *      +---- HALTED <----+------ (з будь-якого стану)
 *
 * Обробник кожного стану - окрема функція. Таблиця обробників - static const (флеш).
 */
#include <stdatomic.h>

#include "app.h"

#include "queue.h"
#include "timers.h"

static _Atomic app_state_t s_state = STATE_RUN;

static StaticQueue_t s_event_queue_cb;
static uint8_t s_event_queue_storage[EVENT_QUEUE_LEN * sizeof(app_event_t)];
static QueueHandle_t s_event_queue;
static atomic_uint s_events_dropped;

static StaticTimer_t s_transfer_timer_cb;
static TimerHandle_t s_transfer_timer;

static StackType_t s_control_stack[STACK_CONTROL_WORDS];
static StaticTask_t s_control_tcb;

/* ---------- Дані логера (6.6) ----------
 * STOP зберігає RAM, тому лічильник - звичайна static-змінна.
 * На ESP32 після deep sleep RAM втрачено, там потрібен RTC_DATA_ATTR.
 * (Аналог deep sleep на STM32 - Standby: там RAM теж губиться, рятують backup-регістри RTC.) */
static uint32_t s_routine_checks;
static int16_t s_samples[LOGGER_SAMPLES_MAX];
static uint32_t s_samples_count;
static uint32_t s_rng = UINT32_C(777);

/* ---------- Події ---------- */
void app_post_event(app_event_t ev)
{
    if (xQueueSend(s_event_queue, &ev, 0) != pdPASS) {
        atomic_fetch_add(&s_events_dropped, 1U);
    }
}

void app_post_event_urgent(app_event_t ev)
{
    if (xQueueSendToFront(s_event_queue, &ev, 0) != pdPASS) {
        atomic_fetch_add(&s_events_dropped, 1U);
    }
}

void app_post_event_from_isr(app_event_t ev, BaseType_t *woken)
{
    if (s_event_queue == NULL) {
        return;
    }
    if (xQueueSendFromISR(s_event_queue, &ev, woken) != pdPASS) {
        atomic_fetch_add(&s_events_dropped, 1U);
    }
}

app_state_t app_state(void)
{
    return atomic_load(&s_state);
}

const char *app_state_name(app_state_t state)
{
    static const char *const k_names[STATE_COUNT] = {
        [STATE_RUN] = "RUN",
        [STATE_HALTED] = "HALTED",
        [STATE_LOGGER] = "LOGGER",
        [STATE_TRANSFER] = "TRANSFER",
    };
    return (state < STATE_COUNT) ? k_names[state] : "?";
}

/* ---------- Таймер 4 с (6.6) ----------
 * Програмний таймер FreeRTOS: колбек виконується в задачі Tmr Svc, не в ISR,
 * тому тут звичайний (не FromISR) API. Блокуватись у колбеку не можна. */
static void transfer_timer_cb(TimerHandle_t t)
{
    (void)t;
    app_post_event(EV_TRANSFER_TIMEOUT);
}

/* ---------- Допоміжне ---------- */
static void print_help(void)
{
    app_log("Commands: s - stats, p - logger mode, a - ack (in TRANSFER), r - restart after halt, h - help");
    app_log("Buttons: A (PA0, KEY) - part sensor / tamper, B (PB1) - emergency stop");
}

static void logger_routine_check(void)
{
    s_routine_checks++;
    int16_t t = app_sensor_simulate(SENSOR_TEMP, s_routine_checks, &s_rng);
    s_samples[s_samples_count % LOGGER_SAMPLES_MAX] = t;
    s_samples_count++;
    app_log("[logger] routine check #%lu, T=%d (0.1 C)", (unsigned long)s_routine_checks, (int)t);
}

static void logger_send_data(bool acked)
{
    app_log(acked ? "[transfer] ack received" : "[transfer] no answer in 4 s, sending anyway");
    uint32_t n = (s_samples_count < LOGGER_SAMPLES_MAX) ? s_samples_count : LOGGER_SAMPLES_MAX;
    app_log("[transfer] samples: %lu (last %lu, 0.1 C):", (unsigned long)s_samples_count, (unsigned long)n);
    uint32_t first = s_samples_count - n;
    for (uint32_t i = 0U; i < n; i++) {
        app_log("  #%lu: %d", (unsigned long)(first + i + 1U), (int)s_samples[(first + i) % LOGGER_SAMPLES_MAX]);
    }
    app_log("Дані успішно відправлені!");
    s_samples_count = 0U;
}

/* ---------- Вхід у стан (entry actions) ---------- */
static void enter_state(app_state_t next)
{
    app_state_t prev = atomic_load(&s_state);
    atomic_store(&s_state, next);
    if (prev != next) {
        app_log("[fsm] %s -> %s", app_state_name(prev), app_state_name(next));
    } else {
        app_log("[fsm] start in %s", app_state_name(next));
    }

    switch (next) {
    case STATE_RUN:
        app_report_clear_halt();
        (void)app_parts_take(); /* натискання під час аварії не рахуємо */
        app_conveyor_enable(true);
        break;

    case STATE_HALTED:
        app_conveyor_enable(false); /* alarm_task уже зробив це; повтор - не шкодить */
        (void)xTimerStop(s_transfer_timer, 0);
        break;

    case STATE_LOGGER:
        app_conveyor_enable(false);
        app_log("[logger] STOP mode, RTC wakeup every %lu s; button A = tamper",
                (unsigned long)LOGGER_WAKE_PERIOD_S);
        break;

    case STATE_TRANSFER:
        app_log("Увага, тригер! До цього моменту система пройшла %lu планових перевірок",
                (unsigned long)s_routine_checks);
        s_routine_checks = 0U;
        app_log("Встановлення з'єднання... (send 'a' within 4 s)");
        /* Далі control_task блокується на черзі подій. Idle -> tickless -> Sleep (WFI):
         * ядро стоїть, UART і таймери працюють, тож 'a' з терміналу розбудить МК.
         * Це аналог light sleep: після паузи код іде з наступного рядка тієї ж задачі. */
        (void)xTimerStart(s_transfer_timer, 0);
        break;

    case STATE_COUNT:
    default:
        break;
    }
}

/* ---------- Обробники станів: повертають наступний стан ---------- */
static app_state_t on_run(app_event_t ev)
{
    switch (ev) {
    case EV_CMD_LOGGER: return STATE_LOGGER;
    default:            return STATE_RUN;
    }
}

static app_state_t on_halted(app_event_t ev)
{
    switch (ev) {
    case EV_CMD_RESET: return STATE_RUN;
    default:           return STATE_HALTED;
    }
}

static app_state_t on_logger(app_event_t ev)
{
    switch (ev) {
    case EV_RTC_WAKE:
        logger_routine_check();
        return STATE_LOGGER;
    case EV_BTN_A:
        return STATE_TRANSFER;
    default:
        return STATE_LOGGER;
    }
}

static app_state_t on_transfer(app_event_t ev)
{
    switch (ev) {
    case EV_CMD_ACK:
        (void)xTimerStop(s_transfer_timer, 0);
        logger_send_data(true);
        return STATE_LOGGER;
    case EV_TRANSFER_TIMEOUT:
        logger_send_data(false);
        return STATE_LOGGER;
    default:
        return STATE_TRANSFER;
    }
}

typedef app_state_t (*state_handler_t)(app_event_t ev);

static const state_handler_t k_handlers[STATE_COUNT] = {
    [STATE_RUN] = on_run,
    [STATE_HALTED] = on_halted,
    [STATE_LOGGER] = on_logger,
    [STATE_TRANSFER] = on_transfer,
};

static void dispatch(app_event_t ev)
{
    /* Події, однакові для всіх станів */
    switch (ev) {
    case EV_CMD_STATS:
        app_stats_print();
        return;
    case EV_CMD_HELP:
        print_help();
        return;
    case EV_EMERGENCY:
        if (app_state() != STATE_HALTED) {
            enter_state(STATE_HALTED);
        }
        return;
    default:
        break;
    }

    app_state_t cur = app_state();
    app_state_t next = k_handlers[cur](ev);
    if (next != cur) {
        enter_state(next);
    }
}

/* ---------- Задача автомата ---------- */
static void control_task(void *arg)
{
    (void)arg;
    app_log("%s", ""); /* порожній рядок-відступ після сміття бутлоадера в терміналі */
    app_log("=== module6_freertos: STM32F411 BlackPill + FreeRTOS %s ===", tskKERNEL_VERSION_NUMBER);
    print_help();
    enter_state(STATE_RUN);

    for (;;) {
        TickType_t wait = portMAX_DELAY;

        if ((app_state() == STATE_LOGGER) && (uxQueueMessagesWaiting(s_event_queue) == 0U)) {
            /* Засинаємо прямо тут. Повернемось з цієї ж функції з тим самим стеком -
             * ISR (RTC або кнопка) на той момент уже поклав подію в чергу. */
            app_power_stop_until_wakeup(LOGGER_WAKE_PERIOD_S);
            wait = pdMS_TO_TICKS(LOGGER_EVENT_WAIT_MS); /* прокинулись «ні від чого» - знову спати */
        }

        app_event_t ev;
        if (xQueueReceive(s_event_queue, &ev, wait) == pdPASS) {
            dispatch(ev);
        }
    }
}

void app_fsm_init(void)
{
    s_event_queue = xQueueCreateStatic(EVENT_QUEUE_LEN, sizeof(app_event_t), s_event_queue_storage,
                                       &s_event_queue_cb);
    configASSERT(s_event_queue != NULL);
    vQueueAddToRegistry(s_event_queue, "event_q");

    s_transfer_timer = xTimerCreateStatic("transfer", pdMS_TO_TICKS(TRANSFER_WAIT_MS), pdFALSE, NULL,
                                          transfer_timer_cb, &s_transfer_timer_cb);
    configASSERT(s_transfer_timer != NULL);

    TaskHandle_t h = xTaskCreateStatic(control_task, "control", STACK_CONTROL_WORDS, NULL, PRIO_CONTROL,
                                       s_control_stack, &s_control_tcb);
    configASSERT(h != NULL);
}

uint32_t app_events_dropped(void)
{
    return atomic_load(&s_events_dropped);
}
