#include "journal.h"

#include <assert.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <sys/time.h>

#include "app_config.h"
#include "esp_attr.h"
#include "esp_rom_crc.h"
#include "freertos/semphr.h"

#define JOURNAL_MAGIC UINT32_C(0x41524C31) /* "ARL1": змінити, якщо зміниться формат */

static_assert(sizeof(journal_rec_t) == 8U, "запис без padding");
static_assert(offsetof(journal_store_t, crc) == (sizeof(journal_store_t) - sizeof(uint32_t)),
              "crc - останнє поле, без padding перед ним");

/*
 * RTC_NOINIT_ATTR, а не RTC_DATA_ATTR: RTC_DATA_ATTR бутлоадер ініціалізує заново при кожному
 * старті, крім пробудження з глибокого сну, - panic або watchdog стерли б журнал саме тоді,
 * коли він найпотрібніший. RTC_NOINIT не чіпає ніхто, тож після холодного старту там сміття:
 * цілісність перевіряємо самі (magic + межі індексів + CRC).
 */
static RTC_NOINIT_ATTR journal_store_t s_store;

static StaticSemaphore_t s_mutex_buf;
static SemaphoreHandle_t s_mutex;
static atomic_uint       s_lock_timeouts;
static bool              s_cleared;

static uint32_t store_crc(const journal_store_t *s)
{
    return esp_rom_crc32_le(0U, (const uint8_t *)s, (uint32_t)offsetof(journal_store_t, crc));
}

static bool store_valid(void)
{
    return (s_store.magic == JOURNAL_MAGIC) && (s_store.head < JOURNAL_LEN) && (s_store.count <= JOURNAL_LEN) &&
           (s_store.crc == store_crc(&s_store));
}

static void stamp(journal_rec_t *r, ev_code_t code, uint8_t arg)
{
    struct timeval tv;
    gettimeofday(&tv, NULL); /* системний час ESP-IDF іде від RTC: переживає сон і reset */
    r->t_s  = (uint32_t)tv.tv_sec;
    r->t_ms = (uint16_t)(tv.tv_usec / 1000);
    r->code = (uint8_t)code;
    r->arg  = arg;
}

static void count_event(ev_code_t code)
{
    journal_counters_t *c = &s_store.cnt;
    switch (code) {
    case EV_CYCLE_END:
        c->cycles++;
        break;
    case EV_TAMPER:
    case EV_EMERGENCY:
        c->alarms++;
        break;
    case EV_WARN:
        c->warnings++;
        break;
    case EV_SLEEP:
        c->sleeps++;
        break;
    case EV_WAKE:
        c->wakes++;
        break;
    case EV_BOOT:
        c->boots++;
        break;
    default:
        break;
    }
}

/* Викликати лише під mutex (або до старту задач). */
static void append(const journal_rec_t *r)
{
    s_store.rec[s_store.head] = *r;
    s_store.head              = (s_store.head + 1U) % JOURNAL_LEN;
    if (s_store.count < JOURNAL_LEN) {
        s_store.count++;
    }
    s_store.total++;
    count_event((ev_code_t)r->code);
    s_store.crc = store_crc(&s_store); /* останнім кроком: reset посеред запису = невалідний CRC */
}

void journal_init(esp_reset_reason_t reason, uint8_t wake_inputs)
{
    s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);

    /* Скидаємо лише тоді, коли RTC-пам'ять справді не могла вижити (живлення, brownout) або
     * зіпсована. Panic / watchdog / програмний reset журнал зберігають. */
    const bool power_lost = (reason == ESP_RST_POWERON) || (reason == ESP_RST_BROWNOUT);
    s_cleared             = power_lost || !store_valid();
    if (s_cleared) {
        memset(&s_store, 0, sizeof(s_store));
        s_store.magic = JOURNAL_MAGIC;
    }

    /* Перший запис після старту - причина: пробудження (і хто розбудив) або reset. */
    journal_rec_t r;
    if (reason == ESP_RST_DEEPSLEEP) {
        stamp(&r, EV_WAKE, wake_inputs);
    } else {
        stamp(&r, EV_BOOT, (uint8_t)reason);
    }
    append(&r); /* задачі ще не створені - mutex не потрібен */
}

bool journal_add(ev_code_t code, uint8_t arg, journal_rec_t *out)
{
    stamp(out, code, arg);
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(JOURNAL_LOCK_TIMEOUT_MS)) != pdTRUE) {
        atomic_fetch_add(&s_lock_timeouts, 1U); /* видно у звіті; у консоль подія все одно піде */
        return false;
    }
    append(out);
    xSemaphoreGive(s_mutex);
    return true;
}

bool journal_snapshot(journal_store_t *dst, TickType_t timeout)
{
    if (xSemaphoreTake(s_mutex, timeout) != pdTRUE) {
        return false;
    }
    *dst = s_store; /* лише копія під mutex; форматування і друк - поза ним */
    xSemaphoreGive(s_mutex);
    return true;
}

void journal_last(journal_rec_t *out)
{
    (void)xSemaphoreTake(s_mutex, portMAX_DELAY); /* лише з app_main до старту задач: чекати нема на кого */
    *out = s_store.rec[(s_store.head + JOURNAL_LEN - 1U) % JOURNAL_LEN];
    xSemaphoreGive(s_mutex);
}

bool journal_was_cleared(void)
{
    return s_cleared;
}

uint32_t journal_lock_timeouts(void)
{
    return atomic_load(&s_lock_timeouts);
}
