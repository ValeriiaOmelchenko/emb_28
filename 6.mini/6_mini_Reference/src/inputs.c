#include "inputs.h"

#include <stddef.h>

#include "app_config.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_err.h"

typedef enum {
    DEB_ARMED,        /* переривання увімкнене, вхід спокійний */
    DEB_WAIT_RELEASE, /* кнопка: натиснута, чекаємо стабільного "відпущено" */
    DEB_CONFIRM       /* двері (і старт): чекаємо стабільного рівня */
} deb_mode_t;

typedef struct {
    gpio_num_t  pin;
    const char *name;
    bool        is_door;
} input_desc_t;

typedef struct {
    deb_mode_t mode;
    bool       active;     /* віддебаунсений стан: натиснуто / відчинено */
    bool       run_level;  /* рівень поточної серії однакових семплів */
    bool       fault;
    uint32_t   t_run_ms;   /* початок серії */
    uint32_t   t_edge_ms;  /* перший фронт (двері: відлік до FAULT) */
    uint32_t   t_press_ms; /* кнопка: коли натиснули (для утримань) */
} input_state_t;

static const input_desc_t s_desc[IN_COUNT] = {
    [IN_REQ_A]   = {.pin = PIN_REQ_A, .name = "REQ_A", .is_door = false},
    [IN_REQ_B]   = {.pin = PIN_REQ_B, .name = "REQ_B", .is_door = false},
    [IN_DOOR_A]  = {.pin = PIN_DOOR_A, .name = "DOOR_A", .is_door = true},
    [IN_DOOR_B]  = {.pin = PIN_DOOR_B, .name = "DOOR_B", .is_door = true},
    [IN_SERVICE] = {.pin = PIN_SERVICE, .name = "SERVICE", .is_door = false},
};

static input_state_t s_in[IN_COUNT]; /* лише задача control */
static TaskHandle_t  s_owner;        /* записується до увімкнення переривань */

static bool read_active(input_id_t id)
{
    return gpio_get_level(s_desc[id].pin) == 0; /* активний рівень LOW */
}

/*
 * Один ISR на всі входи, пін - в аргументі. Лише дві дії: вимкнути своє переривання
 * (брязкіт далі не будить CPU - на кожен контакт рівно одне переривання) і поставити біт
 * у нотифікацію задачі. Ні логів, ні часу, ні рішень.
 * IRAM_ATTR - за правилом для ISR на ESP32. Сервіс встановлено без ESP_INTR_FLAG_IRAM,
 * тож під час запису у флеш цей ISR просто відкладається і виклик gpio_intr_disable (код у
 * флеші) безпечний.
 */
static void IRAM_ATTR input_isr(void *arg)
{
    const gpio_num_t pin   = (gpio_num_t)(uintptr_t)arg;
    BaseType_t       woken = pdFALSE;
    gpio_intr_disable(pin);
    xTaskNotifyFromISR(s_owner, (uint32_t)1U << (uint32_t)pin, eSetBits, &woken);
    portYIELD_FROM_ISR(woken);
}

static void start_press(input_id_t id, uint32_t now_ms, input_cb_t cb)
{
    input_state_t *st = &s_in[id];
    st->mode          = DEB_WAIT_RELEASE;
    st->active        = true;
    st->run_level     = true;
    st->t_run_ms      = now_ms;
    st->t_press_ms    = now_ms;
    cb(INPUT_EV_PRESS, id, now_ms);
}

static void start_confirm(input_id_t id, uint32_t now_ms)
{
    input_state_t *st = &s_in[id];
    st->mode          = DEB_CONFIRM;
    st->run_level     = read_active(id);
    st->t_run_ms      = now_ms;
    st->t_edge_ms     = now_ms;
}

static void rearm(input_id_t id, uint32_t now_ms, input_cb_t cb)
{
    input_state_t *st = &s_in[id];
    st->mode          = DEB_ARMED;
    /* gpio_intr_enable спершу скидає статус переривання, тож "застряглий" фронт брязкоту
     * не спрацює одразу після увімкнення. */
    ESP_ERROR_CHECK(gpio_intr_enable(s_desc[id].pin));
    /* Рівень міг змінитися між останнім семплом і enable - тоді фронт був ДО enable і
     * переривання про нього не знає. Перечитуємо і обробляємо самі. */
    const bool level = read_active(id);
    if (level == st->active) {
        return;
    }
    gpio_intr_disable(s_desc[id].pin);
    if (s_desc[id].is_door) {
        start_confirm(id, now_ms);
    } else {
        start_press(id, now_ms, cb);
    }
}

void inputs_init(TaskHandle_t owner)
{
    s_owner       = owner;
    uint64_t mask = 0U;
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        mask |= BIT64(s_desc[i].pin);
        /* Після глибокого сну піни ext1 лишаються в RTC-режимі - повертаємо їх у цифрові. */
        ESP_ERROR_CHECK(rtc_gpio_deinit(s_desc[i].pin));
    }
    const gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE, /* плюс зовнішні 10 кОм, див. README */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE, /* увімкнемо після початкового опитування */
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        /* Кнопка: цікавить лише натискання (спад). Двері: обидва фронти. */
        const gpio_int_type_t type = s_desc[i].is_door ? GPIO_INTR_ANYEDGE : GPIO_INTR_NEGEDGE;
        ESP_ERROR_CHECK(gpio_set_intr_type(s_desc[i].pin, type));
        ESP_ERROR_CHECK(gpio_isr_handler_add(s_desc[i].pin, input_isr, (void *)(uintptr_t)s_desc[i].pin));
        gpio_intr_disable(s_desc[i].pin);
    }
}

/*
 * Початкове опитування: кожен вхід підтверджуємо тим самим автоматом, що й у роботі.
 * Двері, відчинені на старті, дають OPEN (а замки на старті замкнені - отже, тривога);
 * затиснута кнопка дає PRESS. Чекаємо не довше за DOOR_FAULT_MS + DEBOUNCE_MS: шумний вхід
 * далі обробить звичайний цикл.
 */
void inputs_start(input_cb_t cb)
{
    const uint32_t t0 = app_now_ms();
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        s_in[i] = (input_state_t){0};
        start_confirm((input_id_t)i, t0);
    }
    while (inputs_ms_to_poll() != INPUTS_NO_DEADLINE) {
        bool confirming = false;
        for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
            confirming = confirming || (s_in[i].mode == DEB_CONFIRM);
        }
        if (!confirming || ((uint32_t)(app_now_ms() - t0) > (DOOR_FAULT_MS + DEBOUNCE_MS))) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_SAMPLE_MS));
        inputs_poll(app_now_ms(), cb);
    }
}

void inputs_on_notify(uint32_t bits, uint32_t now_ms, input_cb_t cb)
{
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        const input_id_t id = (input_id_t)i;
        if ((bits & ((uint32_t)1U << (uint32_t)s_desc[i].pin)) == 0U) {
            continue;
        }
        if (s_in[i].mode != DEB_ARMED) {
            continue; /* вхід уже обробляємо (сповіщення від фронту одразу після rearm) */
        }
        if (s_desc[i].is_door) {
            start_confirm(id, now_ms);
        } else {
            start_press(id, now_ms, cb);
        }
    }
}

void inputs_poll(uint32_t now_ms, input_cb_t cb)
{
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        const input_id_t id = (input_id_t)i;
        input_state_t   *st = &s_in[i];
        if (st->mode == DEB_ARMED) {
            continue;
        }
        const bool level = read_active(id);
        if (level != st->run_level) {
            st->run_level = level; /* будь-яка зміна починає серію заново */
            st->t_run_ms  = now_ms;
        }
        const bool stable = (uint32_t)(now_ms - st->t_run_ms) >= DEBOUNCE_MS;

        if (st->mode == DEB_WAIT_RELEASE) {
            if (stable && !level) {
                st->active = false;
                cb(INPUT_EV_RELEASE, id, now_ms);
                rearm(id, now_ms, cb);
            }
            continue;
        }

        /* DEB_CONFIRM */
        if (stable) {
            if (s_desc[i].is_door) {
                if (level != st->active) {
                    st->active = level;
                    cb(level ? INPUT_EV_OPEN : INPUT_EV_CLOSE, id, now_ms);
                }
                if (st->fault) {
                    st->fault = false;
                    cb(INPUT_EV_FAULT_CLEAR, id, now_ms);
                }
                rearm(id, now_ms, cb);
            } else if (level) {
                start_press(id, now_ms, cb); /* лише на старті: кнопка вже затиснута */
            } else {
                rearm(id, now_ms, cb);
            }
        } else if (s_desc[i].is_door && !st->fault && ((uint32_t)(now_ms - st->t_edge_ms) >= DOOR_FAULT_MS)) {
            /* Trust No Pin: поганий контакт геркона або наведення на довгому кабелі не дає рівню
             * стабілізуватися ніколи. Без цієї гілки відчинення (і злам) не помітили б ніколи. */
            st->fault = true;
            cb(INPUT_EV_FAULT, id, now_ms);
            if (!st->active) {
                st->active = true; /* fail-safe: несправний датчик = двері відчинені */
                cb(INPUT_EV_OPEN, id, now_ms);
            }
        }
    }
}

uint32_t inputs_ms_to_poll(void)
{
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        if (s_in[i].mode != DEB_ARMED) {
            return DEBOUNCE_SAMPLE_MS;
        }
    }
    return INPUTS_NO_DEADLINE; /* усі спокійні - задачу будить лише переривання */
}

bool inputs_is_active(input_id_t id)
{
    return s_in[id].active;
}

uint32_t inputs_held_ms(input_id_t id, uint32_t now_ms)
{
    const input_state_t *st = &s_in[id];
    return (st->active && (st->mode == DEB_WAIT_RELEASE)) ? (uint32_t)(now_ms - st->t_press_ms) : 0U;
}

bool inputs_busy(void)
{
    for (size_t i = 0; i < (size_t)IN_COUNT; i++) {
        if ((s_in[i].mode != DEB_ARMED) || s_in[i].active) {
            return true;
        }
    }
    return false;
}

gpio_num_t inputs_pin(input_id_t id)
{
    return s_desc[id].pin;
}

const char *inputs_name(input_id_t id)
{
    return ((unsigned)id < (unsigned)IN_COUNT) ? s_desc[id].name : "?";
}

uint64_t inputs_wake_pin_mask(void)
{
    /* Будять REQ і датчики дверей (злам під час сну). SERVICE - ні: за умовою не потрібно. */
    return BIT64(PIN_REQ_A) | BIT64(PIN_REQ_B) | BIT64(PIN_DOOR_A) | BIT64(PIN_DOOR_B);
}
