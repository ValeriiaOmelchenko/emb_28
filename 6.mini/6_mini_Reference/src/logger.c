#include "logger.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#include "app_config.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "heart.h"
#include "inputs.h"

#define WATCH_MAX ((size_t)4)

typedef enum {
    LOG_MSG_EVENT,
    LOG_MSG_REPORT,
    LOG_MSG_FLUSH
} log_kind_t;

typedef struct {
    log_kind_t    kind;
    bool          saved; /* чи потрапила подія в журнал (mutex не встигли взяти - ні) */
    journal_rec_t rec;
} log_msg_t;

typedef struct {
    TaskHandle_t task;
    const char  *name;
    uint32_t     stack_bytes;
} watch_t;

static StaticQueue_t     s_queue_buf;
static uint8_t           s_queue_storage[LOG_QUEUE_LEN * sizeof(log_msg_t)];
static QueueHandle_t     s_queue;
static StaticSemaphore_t s_flush_buf;
static SemaphoreHandle_t s_flush_done;
static atomic_uint       s_dropped;
static atomic_int        s_state;

/* Нижче - лише задача logger (s_watch для heart і control заповнює app_main до її старту). */
static watch_t         s_watch[WATCH_MAX];
static size_t          s_watch_count;
static journal_store_t s_snap; /* ~300 Б: статичний буфер, а не на стеку логера */
static char            s_line[LOG_LINE_BYTES];

static const char *const s_ev_names[EV_COUNT] = {
    [EV_BOOT]          = "BOOT",
    [EV_WAKE]          = "WAKE",
    [EV_REQ]           = "REQ",
    [EV_PENDING]       = "PENDING",
    [EV_UNLOCK]        = "UNLOCK",
    [EV_AUTOLOCK]      = "AUTOLOCK",
    [EV_DOOR_OPEN]     = "DOOR_OPEN",
    [EV_DOOR_CLOSE]    = "DOOR_CLOSE",
    [EV_LOCK]          = "LOCK",
    [EV_CYCLE_START]   = "CYCLE_START",
    [EV_CYCLE_END]     = "CYCLE_END",
    [EV_WARN]          = "WARN",
    [EV_WARN_CLEAR]    = "WARN_CLEAR",
    [EV_TAMPER]        = "TAMPER",
    [EV_EMERGENCY]     = "EMERGENCY",
    [EV_EMERGENCY_END] = "EMERGENCY_END",
    [EV_ALARM_RESET]   = "ALARM_RESET",
    [EV_RESET_REFUSED] = "RESET_REFUSED",
    [EV_INPUT_FAULT]   = "INPUT_FAULT",
    [EV_INPUT_OK]      = "INPUT_OK",
    [EV_SLEEP]         = "SLEEP",
};

/*
 * Один рядок = один fputs: навіть якщо щось друкує сам ESP-IDF, stdout має свій lock на
 * виклик, і рядок не розірветься. Задовгий рядок обрізаємо з позначкою '~' - контролер
 * дверей не має перезавантажуватися через форматування логу.
 */
static void print_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void print_line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s_line, sizeof(s_line) - 1U, fmt, ap); /* -1: місце під '\n' */
    va_end(ap);

    size_t len = 0U;
    if (n > 0) {
        len = (size_t)n;
        if (len > (sizeof(s_line) - 2U)) {
            len                = sizeof(s_line) - 2U;
            s_line[len - 1U] = '~';
        }
    }
    s_line[len]      = '\n';
    s_line[len + 1U] = '\0';
    fputs(s_line, stdout);
}

static const char *reset_name(uint8_t r)
{
    switch ((esp_reset_reason_t)r) {
    case ESP_RST_POWERON:
        return "POWERON";
    case ESP_RST_EXT:
        return "EXT";
    case ESP_RST_SW:
        return "SW";
    case ESP_RST_PANIC:
        return "PANIC";
    case ESP_RST_INT_WDT:
        return "INT_WDT";
    case ESP_RST_TASK_WDT:
        return "TASK_WDT";
    case ESP_RST_WDT:
        return "WDT";
    case ESP_RST_BROWNOUT:
        return "BROWNOUT";
    case ESP_RST_USB:
        return "USB";
    default:
        return "OTHER";
    }
}

static void format_arg(const journal_rec_t *r, char *buf, size_t len)
{
    buf[0] = '\0';
    switch ((ev_code_t)r->code) {
    case EV_BOOT:
        (void)snprintf(buf, len, "reason=%s", reset_name(r->arg));
        break;
    case EV_WAKE: {
        size_t pos = (size_t)snprintf(buf, len, "by");
        for (size_t i = 0; (i < (size_t)IN_COUNT) && (pos < len); i++) {
            if ((r->arg & (1U << i)) != 0U) {
                pos += (size_t)snprintf(buf + pos, len - pos, " %s", inputs_name((input_id_t)i));
            }
        }
        break;
    }
    case EV_CYCLE_START:
    case EV_CYCLE_END:
    case EV_EMERGENCY:
    case EV_EMERGENCY_END:
    case EV_ALARM_RESET:
    case EV_RESET_REFUSED:
    case EV_SLEEP:
        break;
    default:
        (void)snprintf(buf, len, "%c", (r->arg == (uint8_t)DOOR_A) ? 'A' : 'B');
        break;
    }
}

static void print_record(const journal_rec_t *r, bool saved)
{
    char        arg[40];
    const char *name = (r->code < (uint8_t)EV_COUNT) ? s_ev_names[r->code] : NULL;
    format_arg(r, arg, sizeof(arg));
    print_line("[%6" PRIu32 ".%03u] %-13s %s%s", r->t_s, (unsigned)r->t_ms, (name != NULL) ? name : "?", arg,
               saved ? "" : "  (!) not in journal");
}

static void print_report(void)
{
    if (!journal_snapshot(&s_snap, pdMS_TO_TICKS(REPORT_LOCK_TIMEOUT_MS))) {
        print_line("REPORT: journal busy, try again");
        return;
    }
    const journal_counters_t *c = &s_snap.cnt;
    print_line("===== REPORT  state=%s =====", air_state_name((air_state_t)atomic_load(&s_state)));
    print_line("counters: cycles=%" PRIu32 " alarms=%" PRIu32 " warnings=%" PRIu32 " sleeps=%" PRIu32
               " wakes=%" PRIu32 " boots=%" PRIu32,
               c->cycles, c->alarms, c->warnings, c->sleeps, c->wakes, c->boots);
    print_line("journal: %" PRIu32 " of %" PRIu32 " records, %" PRIu32 " events total (oldest first)", s_snap.count,
               JOURNAL_LEN, s_snap.total);
    for (uint32_t i = 0U; i < s_snap.count; i++) {
        const uint32_t idx = (s_snap.head + JOURNAL_LEN - s_snap.count + i) % JOURNAL_LEN;
        print_record(&s_snap.rec[idx], true);
    }
    print_line("heap: free=%" PRIu32 " B  min_since_boot=%" PRIu32 " B", (uint32_t)esp_get_free_heap_size(),
               (uint32_t)esp_get_minimum_free_heap_size());
    for (size_t i = 0; i < s_watch_count; i++) {
        /* У ESP-IDF high water mark - у байтах (не в словах, як у ванільному FreeRTOS). */
        const uint32_t free_min = (uint32_t)uxTaskGetStackHighWaterMark(s_watch[i].task);
        print_line("stack %-8s size=%5" PRIu32 "  used_peak=%5" PRIu32 "  free_min=%5" PRIu32, s_watch[i].name,
                   s_watch[i].stack_bytes, s_watch[i].stack_bytes - free_min, free_min);
    }
    heart_stats_t h;
    heart_get_stats(&h);
    print_line("heart: flashes=%" PRIu32 "  drift=%" PRId64 " us  max_late=%" PRId64 " us  (uptime %" PRId64 " s)",
               h.flashes, h.drift_us, h.max_late_us, esp_timer_get_time() / INT64_C(1000000));
    print_line("console: dropped_lines=%u  journal_lock_timeouts=%" PRIu32, atomic_load(&s_dropped),
               journal_lock_timeouts());
    print_line("===== END =====");
}

void logger_init(void)
{
    s_queue      = xQueueCreateStatic(LOG_QUEUE_LEN, sizeof(log_msg_t), s_queue_storage, &s_queue_buf);
    s_flush_done = xSemaphoreCreateBinaryStatic(&s_flush_buf);
}

void logger_watch(TaskHandle_t task, const char *name, uint32_t stack_bytes)
{
    if (s_watch_count < WATCH_MAX) {
        s_watch[s_watch_count] = (watch_t){.task = task, .name = name, .stack_bytes = stack_bytes};
        s_watch_count++;
    }
}

static void post(const log_msg_t *m)
{
    /* Таймаут 0: control ніколи не чекає на консоль. Переповнення - лічильник у звіті,
     * а сама подія вже в журналі (джерело правди - журнал, а не консоль). */
    if (xQueueSend(s_queue, m, 0) != pdTRUE) {
        atomic_fetch_add(&s_dropped, 1U);
    }
}

void logger_post_event(const journal_rec_t *rec, bool saved)
{
    const log_msg_t m = {.kind = LOG_MSG_EVENT, .saved = saved, .rec = *rec};
    post(&m);
}

void logger_request_report(void)
{
    const log_msg_t m = {.kind = LOG_MSG_REPORT};
    post(&m);
}

bool logger_flush(TickType_t timeout)
{
    (void)xSemaphoreTake(s_flush_done, 0); /* прибрати можливий старий "give" */
    const log_msg_t m = {.kind = LOG_MSG_FLUSH};
    if (xQueueSend(s_queue, &m, timeout) != pdTRUE) {
        return false;
    }
    return xSemaphoreTake(s_flush_done, timeout) == pdTRUE;
}

void logger_set_state(air_state_t st)
{
    atomic_store(&s_state, (int)st);
}

void logger_task(void *arg)
{
    (void)arg;
    logger_watch(xTaskGetCurrentTaskHandle(), "logger", LOGGER_STACK_BYTES);
    print_line("airlock: journal %s, sleep %s", journal_was_cleared() ? "cleared (power on / invalid)" : "restored",
               AIRLOCK_SLEEP_ENABLE ? "on" : "off");
    log_msg_t m;
    for (;;) {
        /* Логер - чистий споживач: без даних йому нічого робити, тож чекає без таймауту. */
        if (xQueueReceive(s_queue, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.kind) {
        case LOG_MSG_EVENT:
            print_record(&m.rec, m.saved);
            break;
        case LOG_MSG_REPORT:
            print_report();
            break;
        case LOG_MSG_FLUSH:
            fflush(stdout);
            fsync(fileno(stdout)); /* дочекатися, поки UART фізично передасть усе */
            xSemaphoreGive(s_flush_done);
            break;
        }
    }
}
