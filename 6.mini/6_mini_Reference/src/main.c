/*
 * Еталон 6.mini - контролер шлюзу біолабораторії.
 *
 *   ISR входів --нотифікація (біт піна)--> control (пр. 5): debounce, автомат шлюзу, замки, LED,
 *                                            журнал (mutex), рішення про сон
 *                                              |  черга записів (таймаут 0)
 *                                              v
 *                                           logger (пр. 2): єдиний власник консолі, звіт
 *   heart (пр. 6): xTaskDelayUntil, сам міряє своє відставання
 *
 * Стан шлюзу має одного власника - задачу control. Тому гонки "запит A і запит B одночасно"
 * немає звідки взятися, і mutex на стан не потрібен. Спільне між задачами лише: журнал
 * (control пише, logger читає - mutex), статистика HEART (spinlock), черга логера.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "airlock.h"
#include "app_config.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_err.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "heart.h"
#include "inputs.h"
#include "journal.h"
#include "logger.h"

#define NO_DEADLINE UINT32_MAX

static const gpio_num_t s_led_pins[] = {PIN_LOCK_A, PIN_LOCK_B, PIN_CYCLE, PIN_ALARM, PIN_HEART};
static const gpio_num_t s_lock_pins[DOOR_COUNT] = {[DOOR_A] = PIN_LOCK_A, [DOOR_B] = PIN_LOCK_B};
#define LED_COUNT (sizeof(s_led_pins) / sizeof(s_led_pins[0]))

/* Задачі і всі їхні буфери - статичні: після старту програма не виділяє пам'ять. */
static StackType_t  s_control_stack[CONTROL_STACK_BYTES];
static StaticTask_t s_control_tcb;
static StackType_t  s_heart_stack[HEART_STACK_BYTES];
static StaticTask_t s_heart_tcb;
static StackType_t  s_logger_stack[LOGGER_STACK_BYTES];
static StaticTask_t s_logger_tcb;

/* ---- Стан задачі control (більше ніхто це не читає) ---- */
static airlock_t     s_air;
static uint8_t       s_wake_inputs;      /* хто розбудив (біт = input_id_t), з app_main */
static uint32_t      s_last_activity_ms; /* остання подія - для сну через 60 с */
static bool          s_service_hold_done;
static bool          s_emergency_done;
static air_outputs_t s_out;
static uint32_t      s_blink_t0_ms; /* початок фази блимання поточного режиму */

/* ------------------------------------------------------------------------------------------ */

/* Усі події журналу проходять тут: журнал (джерело правди) + консоль (якщо встигне). */
static void emit(ev_code_t code, uint8_t arg)
{
    journal_rec_t rec;
    const bool    saved = journal_add(code, arg, &rec);
    logger_post_event(&rec, saved);
    s_last_activity_ms = app_now_ms();
}

static door_t door_of(input_id_t id)
{
    return ((id == IN_REQ_A) || (id == IN_DOOR_A)) ? DOOR_A : DOOR_B;
}

static void on_input(input_event_t ev, input_id_t id, uint32_t now_ms)
{
    s_last_activity_ms = now_ms;
    switch (ev) {
    case INPUT_EV_PRESS:
        if ((id == IN_REQ_A) || (id == IN_REQ_B)) {
            emit(EV_REQ, (uint8_t)door_of(id));
            air_input(&s_air, AIR_IN_REQ, door_of(id), now_ms);
        }
        break; /* SERVICE: коротке чи довге - вирішуємо на відпусканні або на 3-й секунді */
    case INPUT_EV_RELEASE:
        if (id == IN_SERVICE) {
            if (!s_service_hold_done) {
                logger_request_report(); /* коротке натискання */
            }
            s_service_hold_done = false;
        } else {
            s_emergency_done = false;
        }
        break;
    case INPUT_EV_OPEN:
        emit(EV_DOOR_OPEN, (uint8_t)door_of(id));
        air_input(&s_air, AIR_IN_DOOR_OPEN, door_of(id), now_ms);
        break;
    case INPUT_EV_CLOSE:
        emit(EV_DOOR_CLOSE, (uint8_t)door_of(id));
        air_input(&s_air, AIR_IN_DOOR_CLOSE, door_of(id), now_ms);
        break;
    case INPUT_EV_FAULT:
        emit(EV_INPUT_FAULT, (uint8_t)door_of(id));
        break;
    case INPUT_EV_FAULT_CLEAR:
        emit(EV_INPUT_OK, (uint8_t)door_of(id));
        break;
    }
}

/* Утримання спрацьовують на порозі, поки кнопку ще тримають, а не на відпусканні:
 * людина бачить реакцію на 3-й секунді і не мусить вгадувати, коли відпустити. */
static void check_holds(uint32_t now_ms)
{
    if (!s_service_hold_done && (inputs_held_ms(IN_SERVICE, now_ms) >= SERVICE_HOLD_MS)) {
        s_service_hold_done = true;
        air_input(&s_air, AIR_IN_SERVICE_HOLD, DOOR_A, now_ms);
    }
    if (!s_emergency_done && (inputs_held_ms(IN_REQ_A, now_ms) >= EMERGENCY_HOLD_MS) &&
        (inputs_held_ms(IN_REQ_B, now_ms) >= EMERGENCY_HOLD_MS)) {
        s_emergency_done = true;
        air_input(&s_air, AIR_IN_EMERGENCY, DOOR_A, now_ms);
    }
}

/* Після пробудження: подія, яка розбудила, вже могла закінчитися, поки чип стартував
 * (~200 мс). Відтворюємо її, щоб людині не треба було тиснути двічі, а злам під час сну
 * не загубився. Якщо вхід досі активний, inputs_start уже видав подію сам. */
static void replay_wake(uint32_t now_ms)
{
    for (uint32_t i = 0U; i < (uint32_t)IN_COUNT; i++) {
        const input_id_t id = (input_id_t)i;
        if (((s_wake_inputs & (1U << i)) == 0U) || inputs_is_active(id)) {
            continue;
        }
        if ((id == IN_REQ_A) || (id == IN_REQ_B)) {
            on_input(INPUT_EV_PRESS, id, now_ms);
        } else if ((id == IN_DOOR_A) || (id == IN_DOOR_B)) {
            on_input(INPUT_EV_OPEN, id, now_ms); /* відчиняли при замкненому замку = злам */
            on_input(INPUT_EV_CLOSE, id, now_ms);
        }
    }
}

/* ---- Виходи ---- */

static uint32_t blink_half_ms(const air_outputs_t *o)
{
    if (o->cycle_blink) {
        return CYCLE_BLINK_HALF_MS;
    }
    if (o->alarm == AIR_ALARM_LED_TAMPER) {
        return TAMPER_BLINK_HALF_MS;
    }
    if (o->alarm == AIR_ALARM_LED_WARN) {
        return WARN_BLINK_HALF_MS;
    }
    return 0U; /* нічого не блимає */
}

static bool blink_phase_on(uint32_t now_ms, uint32_t half_ms)
{
    return (((uint32_t)(now_ms - s_blink_t0_ms) / half_ms) % 2U) == 0U;
}

static void apply_outputs(uint32_t now_ms)
{
    const air_outputs_t o = air_outputs(&s_air);
    if ((o.cycle_blink != s_out.cycle_blink) || (o.alarm != s_out.alarm)) {
        s_blink_t0_ms = now_ms; /* новий режим - блимання з початку фази "світить" */
    }
    s_out = o;

    /* Break-before-make: спершу замикаємо все, що має бути замкнене, і лише потім відмикаємо.
     * Інакше при переході "A відімкнені -> B відімкнені" був би момент, коли відімкнені обидві. */
    for (size_t d = 0; d < (size_t)DOOR_COUNT; d++) {
        if (o.locked[d]) {
            gpio_set_level(s_lock_pins[d], LED_ON);
        }
    }
    for (size_t d = 0; d < (size_t)DOOR_COUNT; d++) {
        if (!o.locked[d]) {
            gpio_set_level(s_lock_pins[d], LED_OFF);
        }
    }

    gpio_set_level(PIN_CYCLE, (o.cycle_blink && blink_phase_on(now_ms, CYCLE_BLINK_HALF_MS)) ? LED_ON : LED_OFF);

    uint32_t alarm = LED_OFF;
    switch (o.alarm) {
    case AIR_ALARM_LED_OFF:
        break;
    case AIR_ALARM_LED_WARN:
        alarm = blink_phase_on(now_ms, WARN_BLINK_HALF_MS) ? LED_ON : LED_OFF;
        break;
    case AIR_ALARM_LED_TAMPER:
        alarm = blink_phase_on(now_ms, TAMPER_BLINK_HALF_MS) ? LED_ON : LED_OFF;
        break;
    case AIR_ALARM_LED_STEADY:
        alarm = LED_ON;
        break;
    }
    gpio_set_level(PIN_ALARM, alarm);
}

static uint32_t ms_to_blink_edge(uint32_t now_ms)
{
    const uint32_t half = blink_half_ms(&s_out);
    if (half == 0U) {
        return NO_DEADLINE;
    }
    return half - ((uint32_t)(now_ms - s_blink_t0_ms) % half);
}

static void leds_init(void)
{
    uint64_t mask = 0U;
    for (size_t i = 0; i < LED_COUNT; i++) {
        mask |= BIT64(s_led_pins[i]);
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    /* Спершу рівні "замкнено / погашено", і лише потім знімаємо hold, який тримав їх у сні:
     * замки не відмикаються ні на мить під час перезавантаження. */
    gpio_set_level(PIN_LOCK_A, LED_ON);
    gpio_set_level(PIN_LOCK_B, LED_ON);
    gpio_set_level(PIN_CYCLE, LED_OFF);
    gpio_set_level(PIN_ALARM, LED_OFF);
    gpio_set_level(PIN_HEART, LED_OFF);
    for (size_t i = 0; i < LED_COUNT; i++) {
        ESP_ERROR_CHECK(gpio_hold_dis(s_led_pins[i]));
    }
    gpio_deep_sleep_hold_dis();
    s_out = (air_outputs_t){.locked = {true, true}};
}

/* ---- Сон ---- */

static uint32_t ms_to_sleep(uint32_t now_ms)
{
#if AIRLOCK_SLEEP_ENABLE
    /* Спимо лише в спокої: обидві двері зачинені, без тривоги і запитів, жоден вхід не
     * натиснутий і не "брязкає". Засинати з затиснутою кнопкою не можна: ext1 по рівню
     * розбудив би чип одразу, і так по колу. */
    if (!air_is_quiet(&s_air) || inputs_busy()) {
        return NO_DEADLINE;
    }
    const uint32_t quiet = (uint32_t)(now_ms - s_last_activity_ms);
    return (quiet >= IDLE_SLEEP_MS) ? 0U : (IDLE_SLEEP_MS - quiet);
#else
    (void)now_ms;
    return NO_DEADLINE;
#endif
}

static void enter_deep_sleep(void)
{
    emit(EV_SLEEP, 0U);
    (void)logger_flush(pdMS_TO_TICKS(LOG_FLUSH_TIMEOUT_MS)); /* усе надруковане - до сну */

    /* Замки у сні: тримаємо ЗАМКНЕНИМИ (fail-secure). Інакше злам під час сну був би просто
     * "відчинили відімкнені двері". HEART, CYCLE, ALARM гасимо. Стан пінів фіксуємо hold. */
    heart_stop();
    gpio_set_level(PIN_LOCK_A, LED_ON);
    gpio_set_level(PIN_LOCK_B, LED_ON);
    gpio_set_level(PIN_CYCLE, LED_OFF);
    gpio_set_level(PIN_ALARM, LED_OFF);
    for (size_t i = 0; i < LED_COUNT; i++) {
        ESP_ERROR_CHECK(gpio_hold_en(s_led_pins[i]));
    }
    gpio_deep_sleep_hold_en();

    /* Будимося від будь-якого REQ і будь-якого датчика дверей: усі активні LOW -> ANY_LOW.
     * Підтяжки на час сну тримає RTC-домен (плюс зовнішні 10 кОм, див. README). */
    const uint64_t wake_mask = inputs_wake_pin_mask();
    for (uint32_t i = 0U; i < (uint32_t)IN_COUNT; i++) {
        const gpio_num_t pin = inputs_pin((input_id_t)i);
        if ((wake_mask & BIT64(pin)) != 0U) {
            ESP_ERROR_CHECK(rtc_gpio_pullup_en(pin));
            ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(pin));
        }
    }
    ESP_ERROR_CHECK(esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON));
    ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup_io(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW));
    /* Якщо хтось натиснув REQ у ці мілісекунди - ext1 по рівню розбудить одразу, і подія
     * прийде через replay_wake. Нічого не губиться. */
    esp_deep_sleep_start();
}

static uint8_t wake_inputs_from_ext1(void)
{
    const uint64_t pins = esp_sleep_get_ext1_wakeup_status();
    uint8_t        mask = 0U;
    for (uint32_t i = 0U; i < (uint32_t)IN_COUNT; i++) {
        if ((pins & BIT64(inputs_pin((input_id_t)i))) != 0U) {
            mask |= (uint8_t)(1U << i);
        }
    }
    return mask;
}

/* ---- Задача control ---- */

static uint32_t min_u32(uint32_t a, uint32_t b)
{
    return (a < b) ? a : b;
}

static void control_task(void *arg)
{
    (void)arg;
    inputs_init(xTaskGetCurrentTaskHandle());
    s_last_activity_ms = app_now_ms();
    air_init(&s_air, emit, s_last_activity_ms);
    inputs_start(on_input); /* двері, відчинені на старті, - одразу тривога: замки замкнені */
    replay_wake(app_now_ms());

    for (;;) {
        uint32_t now_ms = app_now_ms();
        /* Спимо до найближчої події в часі. Між подіями задача заблокована, CPU у idle. */
        uint32_t wait_ms = air_ms_to_deadline(&s_air, now_ms);
        wait_ms          = min_u32(wait_ms, inputs_ms_to_poll()); /* 5 мс, лише поки щось брязкає/утримують */
        wait_ms          = min_u32(wait_ms, ms_to_blink_edge(now_ms));
        wait_ms          = min_u32(wait_ms, ms_to_sleep(now_ms));

        uint32_t bits = 0U;
        (void)xTaskNotifyWait(0U, UINT32_MAX, &bits, (wait_ms == NO_DEADLINE) ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms));

        now_ms = app_now_ms();
        inputs_on_notify(bits, now_ms, on_input); /* натискання -> автомат -> LED у цьому ж проході */
        inputs_poll(now_ms, on_input);
        check_holds(now_ms);
        air_tick(&s_air, now_ms);
        apply_outputs(now_ms);
        logger_set_state(s_air.state);

        if (ms_to_sleep(now_ms) == 0U) {
            enter_deep_sleep(); /* не повертається: після сну - старт з app_main */
        }
    }
}

void app_main(void)
{
    const esp_reset_reason_t reason = esp_reset_reason();
    s_wake_inputs                   = (reason == ESP_RST_DEEPSLEEP) ? wake_inputs_from_ext1() : 0U;

    leds_init();
    journal_init(reason, s_wake_inputs); /* першим записом - причина старту / пробудження */
    logger_init();

    journal_rec_t first; /* BOOT / WAKE - у консоль першим рядком, до старту задач */
    journal_last(&first);
    logger_post_event(&first, true);

    TaskHandle_t heart = xTaskCreateStatic(heart_task, "heart", HEART_STACK_BYTES, NULL, HEART_PRIO, s_heart_stack,
                                           &s_heart_tcb);
    TaskHandle_t control = xTaskCreateStatic(control_task, "control", CONTROL_STACK_BYTES, NULL, CONTROL_PRIO,
                                             s_control_stack, &s_control_tcb);
    logger_watch(heart, "heart", HEART_STACK_BYTES);
    logger_watch(control, "control", CONTROL_STACK_BYTES);

    /* Логер - останнім: s_watch заповнений до його старту, а події, які control уже поклав
     * у чергу, чекають там. */
    (void)xTaskCreateStatic(logger_task, "logger", LOGGER_STACK_BYTES, NULL, LOGGER_PRIO, s_logger_stack,
                            &s_logger_tcb);
}
