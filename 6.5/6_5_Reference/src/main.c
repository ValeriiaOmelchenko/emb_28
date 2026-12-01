// Еталон 6.5 - спільні ресурси на двох ядрах: лічильник деталей, звіт, аварійна зупинка.
// ESP32-S3-DevKitC-1, ESP-IDF, чистий C17.
//
//   кнопка 1 (датчик деталей) --ISR--> atomic s_part_count --> [Task 1 report, ядро 0]
//                                  \-> нотифікація --> [part_rearm] (debounce: вмикає ISR назад)
//   [Task 1] --пише рядок--> s_report (під s_report_mutex) --нотифікація--> [Task 2 adc, ядро 1]
//   [Task 2] --АЦП--> дописує в s_report (під тим самим mutex) --> лог з копії
//   кнопка BOOT (аварія) --ISR--> atomic s_halted + нотифікація --> [Task 3 estop, найвищий пріоритет]
//   [Task 3] --> LED, датчик вимкнено, "SYSTEM HALTED!" у s_report (під mutex)
//
// Кожен спільний ресурс має рівно один примітив, і він обраний під те, ХТО до ресурсу ходить:
//   - лічильник деталей: пише ISR, читає задача на іншому ядрі     -> <stdatomic.h>
//   - прапорець зупинки: пише ISR, читають задачі й ISR             -> <stdatomic.h>
//   - буфер звіту: кілька задач, довше за одну інструкцію            -> mutex (з успадкуванням пріоритету)
//   - "кнопку натиснуто" ISR -> задача, "звіт готовий" Task 1 -> Task 2 -> task notification
// Аналогія: лічильник - механічний турнікет (клацнув і все), буфер - примірочна з ключем
// (зайшов один, решта чекає), нотифікація - дзвінок на особистий мобільний.

#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_FREERTOS_UNICORE
#error "Task 1 і Task 2 мають працювати на різних ядрах: вимкни CONFIG_FREERTOS_UNICORE"
#endif

static const char *TAG = "conveyor";

// ================================ Залізо ================================
// Кнопка 1 (імітує оптичний датчик): GPIO4 - кнопка - GND, внутрішня підтяжка ~45 кОм.
// Справжній датчик на довгому дроті - ще зовнішні 4,7-10 кОм до 3V3 (Trust No Pin).
#define PART_PIN           GPIO_NUM_4
// Аварійна кнопка - BOOT на платі (GPIO0 - кнопка - GND, зовнішній pull-up на платі).
// GPIO0 - strapping-пін: його рівень читається ЛИШЕ в момент скидання (затиснута BOOT при
// reset = режим прошивки). Після старту це звичайний вхід, тому для навчального стенду
// аварійка на BOOT допустима. У реальному пристрої - окремий GPIO і грибок з NC-контактом.
#define ESTOP_PIN          GPIO_NUM_0
#define BUTTON_PRESSED     0 // обидві кнопки замикають на GND: натиснуто = 0
// LED тривоги: GPIO5 -> 220 Ом -> LED -> GND. (3,3 - 2,0) В / 220 Ом ≈ 6 мА.
#define ALARM_LED_PIN      GPIO_NUM_5
// Потенціометр 10 кОм: крайні виводи на 3V3 і GND, повзунок на GPIO1 = ADC1_CH0.
// ADC1 (GPIO 1-10) працює разом з Wi-Fi, ADC2 (GPIO 11-20) - ні.
#define POT_ADC_UNIT       ADC_UNIT_1
#define POT_ADC_CHANNEL    ADC_CHANNEL_0
#define POT_ADC_ATTEN      ADC_ATTEN_DB_12 // до ~3,1 В, далі насичення
#define POT_SAMPLES        UINT8_C(16)     // середнє з 16: шум менший приблизно в 4 рази

// ================================ Час ================================
#define REPORT_PERIOD_MS        UINT32_C(1000) // Task 1: строго раз на секунду
#define RATE_WINDOW_PERIODS     UINT8_C(60)    // швидкість - за останні 60 періодів = хвилину
#define MS_PER_MINUTE           UINT32_C(60000)
// Робочі задачі чекають буфер не довше за це. Під mutex - лише копіювання (мікросекунди),
// тож таймаут означає баг, і його видно в лозі, а не "тихе зависання".
#define REPORT_MUTEX_TIMEOUT_MS UINT32_C(100)
// Аварійна задача НЕ здається: після кожного такого таймауту - лог і нова спроба.
#define ESTOP_RETRY_MS          UINT32_C(100)
// Task 2 не має власного таймера. Якщо Task 1 мовчить 2 періоди - попередження.
#define ADC_WAIT_MS             (2 * REPORT_PERIOD_MS)
// Debounce через вимкнення переривання: увімкнути назад, коли "відпущено" стабільне 30 мс.
#define DEBOUNCE_MS             UINT32_C(30)
#define DEBOUNCE_POLL_MS        UINT32_C(5)

static_assert(REPORT_MUTEX_TIMEOUT_MS < REPORT_PERIOD_MS, "mutex wait must fit into the period");
static_assert(DEBOUNCE_MS >= 2 * DEBOUNCE_POLL_MS, "debounce must span at least 2 polls");
static_assert(DEBOUNCE_POLL_MS * configTICK_RATE_HZ >= 1000, "poll period shorter than one tick");

// ================================ Задачі ================================
// Ядра: Task 1 - 0, Task 2 - 1 (вимога умови). Сервіс переривань GPIO встановлюється з
// app_main (ядро 0), тож ISR кнопок виконуються на ядрі 0. Task 3 і part_rearm - теж на
// ядрі 0: portYIELD_FROM_ISR перемикає саме те ядро, де вони чекають (практика, крок 4).
#define CORE_0 ((BaseType_t)0)
#define CORE_1 ((BaseType_t)1)

#define PRIO_REPORT ((UBaseType_t)3) // Task 1
#define PRIO_ADC    ((UBaseType_t)3) // Task 2 (на іншому ядрі, з Task 1 за CPU не змагається)
#define PRIO_REARM  ((UBaseType_t)4) // debounce датчика: мало роботи, але вчасно
#define PRIO_ESTOP  ((UBaseType_t)10) // Task 3: вище за всі задачі застосунку
static_assert(PRIO_ESTOP > PRIO_REPORT && PRIO_ESTOP > PRIO_ADC && PRIO_ESTOP > PRIO_REARM,
              "emergency task must have the highest priority");

// Стек в ESP-IDF - у БАЙТАХ. ESP_LOGx з форматуванням зʼїдає 1,5-2 КБ.
#define STACK_LOG_BYTES   UINT32_C(4096)
#define STACK_REARM_BYTES UINT32_C(2048) // без логів і printf

// ================================ Спільні дані ================================

// Лічильник деталей. Пише ISR (ядро 0), читає Task 1 - на тому ж ядрі, але ISR може
// перервати її посеред читання, а в майбутньому читач може переїхати на ядро 1.
// Чому atomic, а не mutex: mutex не можна брати в ISR (у переривання немає власника, і
// чекати воно не може). Чому atomic, а не volatile: volatile не робить "++" неподільним
// (практика, крок 1). atomic_fetch_add на ESP32-S3 - апаратна інструкція (S32C1I): без
// замка, без вимкнення переривань, однаково безпечно з ISR і з будь-якого ядра.
// Спінлок portENTER_CRITICAL_ISR теж правильний, але він потрібен, коли треба змінити
// КІЛЬКА змінних узгоджено. Тут змінна одна.
static atomic_uint_least32_t s_part_count = 0;

// Аварійна зупинка. Ставить ISR аварійної кнопки - у ту ж мікросекунду, ще до того, як
// прокинеться Task 3. Знімається лише перезавантаженням (як справжній грибок з фіксацією).
// Читають: ISR датчика, part_rearm і - ВИРІШАЛЬНО - Task 1/2 під mutex буфера.
static atomic_bool s_halted = false;

// ISR не може чекати замок, тому атомарні операції тут мусять бути апаратними.
static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "atomic_bool must be lock-free for ISR use");
static_assert(ATOMIC_INT_LOCK_FREE == 2 || ATOMIC_LONG_LOCK_FREE == 2,
              "32-bit atomics must be lock-free for ISR use");

// Буфер звіту і його стан. Усе, що нижче, читається і пишеться ЛИШЕ під s_report_mutex.
// Mutex, а не бінарний семафор: у mutex є власник, тому коли Task 3 (пріоритет 10) чекає
// буфер, який тримає Task 1/2 (пріоритет 3), FreeRTOS тимчасово піднімає власника до 10
// і він швидше віддає ключ (priority inheritance, практика, крок 6).
#define REPORT_LEN ((size_t)64)
// Найдовший можливий звіт мусить влізти разом з '\0' (компілятор перевіряє за нас).
static_assert(sizeof("parts=4294967295 rate=4294967295/min | adc=-2147483648 mV") <= REPORT_LEN,
              "report buffer too small for the longest report");
static char s_report[REPORT_LEN];
// Task 1 скидає в false, коли пише новий рядок; Task 2 дописує АЦП, лише якщо false.
// Так "два АЦП в одному звіті" неможливі за побудовою, навіть якщо задачі колись розійдуться.
static bool s_report_has_adc = false;
static SemaphoreHandle_t s_report_mutex;
static StaticSemaphore_t s_report_mutex_buf; // статичний: без heap, не може "не створитися"

// Час натискання аварійної кнопки для заміру затримки ISR -> Task 3. 64 біти на 32-бітному
// ядрі - два записи, і atomic тут не lock-free. Безпечно інакше: ISR пише значення один раз
// ДО нотифікації і вимикає своє переривання, Task 3 читає лише ПІСЛЯ нотифікації.
static int64_t s_estop_time_us;

// Handle задач, яким надсилаються нотифікації. Записуються в app_main до реєстрації ISR
// і до створення Task 1, далі лише читаються.
static TaskHandle_t s_estop_task;
static TaskHandle_t s_adc_task;
static TaskHandle_t s_rearm_task;

// АЦП - лише Task 2, тому без захисту (один власник).
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_adc_cali;

// Статичні стеки і TCB задач: уся памʼять видна у звіті RAM при збірці.
static StackType_t s_report_stack[STACK_LOG_BYTES];
static StackType_t s_adc_stack[STACK_LOG_BYTES];
static StackType_t s_estop_stack[STACK_LOG_BYTES];
static StackType_t s_rearm_stack[STACK_REARM_BYTES];
static StaticTask_t s_report_tcb;
static StaticTask_t s_adc_tcb;
static StaticTask_t s_estop_tcb;
static StaticTask_t s_rearm_tcb;

// Конвеєр зупинено, задача більше нічого не робить. Не vTaskDelete: стек статичний, видалення
// нічого б не звільнило, а на задачу ще можуть прийти нотифікації за її handle (Task 1 ->
// Task 2). Нотифікація призупиненій задачі безпечна, видаленій - ні.
static void park_forever(void)
{
    for (;;) {
        vTaskSuspend(NULL);
    }
}

// ================================ ISR ================================
// Обидва ISR роблять лише неподільні дії і будять задачу. Без логів, без mutex, без очікувань.
// Сервіс переривань встановлено без ESP_INTR_FLAG_IRAM, тому виклик gpio_intr_disable
// (не в IRAM) з обробника допустимий.

// Датчик деталей. Debounce: на першому ж фронті ISR вимикає СВОЄ переривання - решта фронтів
// брязкоту (і натискання, і відпускання) до процесора просто не доходить. Увімкне назад
// part_rearm, коли кнопка стабільно відпущена. Без вікон часу і без gpio_get_level() в ISR.
static void IRAM_ATTR part_isr(void *arg)
{
    (void)arg;
    gpio_intr_disable(PART_PIN);
    // Після аварії деталі не рахуємо. Це не check-then-act у небезпечному сенсі: навіть якщо
    // аварія станеться між load і fetch_add, зайва одиниця ніде не зʼявиться - звіти вже
    // заблоковані під mutex.
    if (!atomic_load(&s_halted)) {
        atomic_fetch_add(&s_part_count, 1);
    }
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_rearm_task, &woken);
    portYIELD_FROM_ISR(woken);
}

// Аварійна кнопка. Зупинка фіксується до перезавантаження, тому переривання вимикається
// назавжди: брязкіт і повторні натискання вже нічого не змінять.
static void IRAM_ATTR estop_isr(void *arg)
{
    (void)arg;
    gpio_intr_disable(ESTOP_PIN);
    atomic_store(&s_halted, true); // конвеєр стоїть з цієї мікросекунди
    s_estop_time_us = esp_timer_get_time();
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_estop_task, &woken);
    portYIELD_FROM_ISR(woken); // Task 3 (найвищий пріоритет) - одразу після виходу з ISR
}

// ================================ Debounce датчика ================================

static void part_rearm_task(void *arg)
{
    (void)arg;
    for (;;) {
        // portMAX_DELAY доречний: це очікування ПОДІЇ (натискання), а не ресурсу.
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // Чекаємо, поки "відпущено" протримається DEBOUNCE_MS поспіль. Будь-який стрибок
        // контакту скидає відлік. Задача між опитуваннями спить, CPU вільний.
        uint32_t stable_ms = 0;
        while (stable_ms < DEBOUNCE_MS) {
            vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_POLL_MS));
            stable_ms = (gpio_get_level(PART_PIN) != BUTTON_PRESSED) ? (stable_ms + DEBOUNCE_POLL_MS) : 0;
        }

        // Після аварії датчик не вмикаємо. Якщо аварія станеться одразу після цієї перевірки,
        // наступний фронт дасть один ISR, який нічого не порахує і знову вимкне переривання.
        // gpio_intr_enable спершу скидає фронти, що "налипли" в регістрі статусу за час брязкоту.
        if (!atomic_load(&s_halted)) {
            gpio_intr_enable(PART_PIN);
        }
    }
}

// ================================ Task 1: звіт (ядро 0) ================================

typedef enum {
    REPORT_WRITTEN = 0,
    REPORT_SKIPPED, // нічого дописувати (буфер уже з АЦП) - лише для Task 2
    REPORT_BUSY,    // mutex не взяли за таймаут
    REPORT_HALTED,  // конвеєр зупинено, писати не можна
} report_result_t;

// Записати новий рядок звіту. Під mutex - лише перевірка прапорця і memcpy: рядок
// відформатовано заздалегідь, лог буде після Give.
static report_result_t report_write_line(const char line[REPORT_LEN])
{
    if (xSemaphoreTake(s_report_mutex, pdMS_TO_TICKS(REPORT_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        return REPORT_BUSY;
    }
    report_result_t result = REPORT_HALTED;
    // Перевірка прапорця ПІД тим самим mutex, що й запис (а не перед Take). Інакше: Task 1
    // перевірила "не зупинено", Task 3 на іншому ядрі записала "SYSTEM HALTED!", Task 1 бере
    // вільний mutex і затирає аварійний рядок звичайним звітом (check-then-act).
    if (!atomic_load(&s_halted)) {
        memcpy(s_report, line, REPORT_LEN);
        s_report_has_adc = false;
        result = REPORT_WRITTEN;
    }
    xSemaphoreGive(s_report_mutex);
    return result;
}

static void report_task(void *arg)
{
    (void)arg;
    // Ковзне вікно: скільки деталей прийшло за кожен з останніх 60 періодів. Сума = деталей
    // за останню хвилину. "Дельта за секунду x 60" дає лише 0, 60, 120... і стрибає.
    uint16_t window[RATE_WINDOW_PERIODS] = {0};
    uint32_t window_sum = 0;
    uint8_t window_pos = 0;
    uint8_t window_filled = 0;
    uint32_t prev_count = atomic_load(&s_part_count);

    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        // vTaskDelayUntil, а не vTaskDelay: період рівно 1 с, не "1 с + час роботи".
        // Інакше швидкість рахується за довший інтервал, і період пливе.
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(REPORT_PERIOD_MS));

        const uint32_t count = atomic_load(&s_part_count);
        uint32_t delta = count - prev_count; // беззнакова різниця переживає переповнення
        prev_count = count;
        if (delta > UINT16_MAX) {
            delta = UINT16_MAX;
        }

        window_sum -= window[window_pos];
        window[window_pos] = (uint16_t)delta;
        window_sum += delta;
        window_pos = (uint8_t)((window_pos + 1U) % RATE_WINDOW_PERIODS);
        if (window_filled < RATE_WINDOW_PERIODS) {
            window_filled++; // першу хвилину екстраполюємо з того, що вже є
        }
        const uint32_t rate_per_min =
            (uint32_t)(((uint64_t)window_sum * MS_PER_MINUTE) / ((uint64_t)window_filled * REPORT_PERIOD_MS));

        // Форматуємо ДО mutex: snprintf - найдовша частина роботи, у критичну секцію не несемо.
        char line[REPORT_LEN];
        snprintf(line, sizeof(line), "parts=%" PRIu32 " rate=%" PRIu32 "/min", count, rate_per_min);

        const report_result_t result = report_write_line(line);
        if (result == REPORT_HALTED) {
            break;
        }
        if (result == REPORT_BUSY) {
            ESP_LOGW(TAG, "report: buffer busy > %" PRIu32 " ms, line skipped", REPORT_MUTEX_TIMEOUT_MS);
            continue; // Task 2 не будимо: дописувати нема до чого
        }
        // "Твоя черга дописувати". Порядок Task 1 -> Task 2 задано подією, а не зсувом фаз
        // двох незалежних таймерів, які з часом розійдуться.
        xTaskNotifyGive(s_adc_task);
    }
    park_forever();
}

// ================================ Task 2: АЦП (ядро 1) ================================

static bool adc_read_mv(int *out_mv)
{
    int32_t sum = 0;
    for (uint8_t i = 0; i < POT_SAMPLES; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, POT_ADC_CHANNEL, &raw) != ESP_OK) {
            return false;
        }
        sum += raw;
    }
    // Калібрування з eFuse конкретного чипа: АЦП ESP32-S3 нелінійний, "raw * 3300 / 4095"
    // на краях помиляється на сотні мВ.
    return adc_cali_raw_to_voltage(s_adc_cali, (int)(sum / POT_SAMPLES), out_mv) == ESP_OK;
}

// Дописати хвіст АЦП до рядка Task 1 і забрати копію для логу.
static report_result_t report_append_adc(const char *tail, char snapshot[REPORT_LEN])
{
    if (xSemaphoreTake(s_report_mutex, pdMS_TO_TICKS(REPORT_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        return REPORT_BUSY;
    }
    report_result_t result = REPORT_HALTED;
    if (!atomic_load(&s_halted)) { // та сама перевірка під mutex, що й у Task 1
        result = REPORT_SKIPPED;
        if (!s_report_has_adc && s_report[0] != '\0') {
            const size_t len = strnlen(s_report, REPORT_LEN);
            const size_t tail_len = strnlen(tail, REPORT_LEN);
            const size_t copy_len = (tail_len < REPORT_LEN - 1 - len) ? tail_len : (REPORT_LEN - 1 - len);
            memcpy(&s_report[len], tail, copy_len);
            s_report[len + copy_len] = '\0';
            s_report_has_adc = true;
            memcpy(snapshot, s_report, REPORT_LEN);
            result = REPORT_WRITTEN;
        }
    }
    xSemaphoreGive(s_report_mutex);
    return result;
}

static void adc_task(void *arg)
{
    (void)arg;
    for (;;) {
        // Власного таймера немає: прокидаємось, коли Task 1 записала свіжий рядок.
        // Таймаут - щоб помітити, що Task 1 замовкла (а не чекати мовчки вічно).
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ADC_WAIT_MS)) == 0) {
            if (atomic_load(&s_halted)) {
                break;
            }
            ESP_LOGW(TAG, "adc: no report from Task 1 for %" PRIu32 " ms", ADC_WAIT_MS);
            continue;
        }

        // АЦП читаємо ДО mutex: 16 вимірювань - це сотні мікросекунд, буфер у цей час вільний.
        char tail[24];
        int mv = 0;
        if (adc_read_mv(&mv)) {
            snprintf(tail, sizeof(tail), " | adc=%d mV", mv);
        } else {
            snprintf(tail, sizeof(tail), " | adc=ERR"); // один збій АЦП не перезавантажує конвеєр
        }

        char snapshot[REPORT_LEN];
        const report_result_t result = report_append_adc(tail, snapshot);
        if (result == REPORT_HALTED) {
            break;
        }
        if (result == REPORT_BUSY) {
            ESP_LOGW(TAG, "adc: buffer busy > %" PRIu32 " ms, adc skipped", REPORT_MUTEX_TIMEOUT_MS);
        } else if (result == REPORT_WRITTEN) {
            // Лог - з локальної копії ПІСЛЯ Give. Рядок 50 байт на 115200 бод - це ~4 мс,
            // і весь цей час Task 3 чекала б на mutex, якби ми друкували під ним.
            ESP_LOGI(TAG, "%s", snapshot);
        }
    }
    park_forever();
}

// ================================ Task 3: аварія ================================

static void estop_task(void *arg)
{
    (void)arg;
    // "Спить, не споживаючи CPU": задача Blocked на нотифікації, планувальник її не запускає.
    // portMAX_DELAY - очікування події, тут він доречний.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    const int64_t latency_us = esp_timer_get_time() - s_estop_time_us;

    // 1. Спершу те, що не залежить ні від кого: LED і вимкнений датчик.
    gpio_set_level(ALARM_LED_PIN, 1);
    gpio_intr_disable(PART_PIN);
    atomic_store(&s_halted, true); // ISR уже поставив; повтор робить задачу самодостатньою

    // 2. Запис у буфер - під тим самим mutex, що й звіти. Таймаут лише для діагностики:
    // аварійна задача НЕ здається і не йде знову спати без запису. Конвеєр уже стоїть
    // (прапорець), тож повтор нічого не гальмує. Писати в обхід mutex не можна - це
    // гонка даних і суміш двох рядків у буфері.
    while (xSemaphoreTake(s_report_mutex, pdMS_TO_TICKS(ESTOP_RETRY_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "estop: report buffer busy, retrying");
    }
    // Хто взяв mutex після встановлення прапорця - нічого не запише. Хто встиг раніше -
    // допише, і лише потім mutex дістанеться нам. Тому цей рядок - гарантовано останній.
    snprintf(s_report, REPORT_LEN, "SYSTEM HALTED!");
    char snapshot[REPORT_LEN];
    memcpy(snapshot, s_report, REPORT_LEN);
    xSemaphoreGive(s_report_mutex);

    // 3. Лог - поза mutex. Аварія - рівень E.
    ESP_LOGE(TAG, "%s parts=%" PRIu32 ", button -> Task 3: %" PRId64 " us",
             snapshot, (uint32_t)atomic_load(&s_part_count), latency_us);
    park_forever();
}

// ================================ Старт ================================

static void adc_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = POT_ADC_UNIT};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc));
    const adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = POT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, POT_ADC_CHANNEL, &chan_cfg));
    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = POT_ADC_UNIT,
        .chan = POT_ADC_CHANNEL,
        .atten = POT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_adc_cali));
}

static void gpio_init(void)
{
    // LED: спершу рівень 0, потім вихід - тривога не блимає при старті.
    ESP_ERROR_CHECK(gpio_set_level(ALARM_LED_PIN, 0));
    const gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << ALARM_LED_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_cfg));

    // Обидві кнопки: вхід з підтяжкою (без неї пін "плаває" і ловить наведення),
    // переривання на натискання (1 -> 0). Обробники додаються пізніше, в кінці app_main.
    const gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << PART_PIN) | (1ULL << ESTOP_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, // на BOOT є і зовнішній pull-up, внутрішній - страховка
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));
}

static TaskHandle_t start_task(TaskFunction_t fn, const char *name, uint32_t stack_bytes,
                               StackType_t *stack, StaticTask_t *tcb, UBaseType_t prio, BaseType_t core)
{
    TaskHandle_t handle = xTaskCreateStaticPinnedToCore(fn, name, stack_bytes, NULL, prio, stack, tcb, core);
    if (handle == NULL) {
        // Конвеєр з аварійною кнопкою, що "тихо не працює", гірший за конвеєр, що не стартував.
        ESP_LOGE(TAG, "task %s not created", name);
        abort();
    }
    return handle;
}

void app_main(void)
{
    // Порядок: усе, чим користуються ISR і задачі, -> задачі -> переривання останніми.
    // ISR, зареєстрований раніше, при натисканні під час старту викликав би
    // vTaskNotifyGiveFromISR(NULL) - і плата впала б.
    s_report_mutex = xSemaphoreCreateMutexStatic(&s_report_mutex_buf);
    adc_init();
    gpio_init();

    // Отримувачі нотифікацій - раніше за тих, хто їх надсилає: Task 2 до Task 1.
    s_estop_task = start_task(estop_task, "estop", STACK_LOG_BYTES, s_estop_stack, &s_estop_tcb,
                              PRIO_ESTOP, CORE_0);
    s_rearm_task = start_task(part_rearm_task, "part_rearm", STACK_REARM_BYTES, s_rearm_stack,
                              &s_rearm_tcb, PRIO_REARM, CORE_0);
    s_adc_task = start_task(adc_task, "adc", STACK_LOG_BYTES, s_adc_stack, &s_adc_tcb, PRIO_ADC, CORE_1);
    (void)start_task(report_task, "report", STACK_LOG_BYTES, s_report_stack, &s_report_tcb,
                     PRIO_REPORT, CORE_0);

    // Тепер можна вмикати переривання. Сервіс встановлюється з ядра 0 -> ISR на ядрі 0.
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PART_PIN, part_isr, NULL));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ESTOP_PIN, estop_isr, NULL));

    // Fail-safe: аварійна кнопка, затиснута під час старту, не дає фронту, і ISR не спрацює.
    // "Натиснуто при старті" має означати "стартуємо зупиненими", а не "працюємо".
    if (gpio_get_level(ESTOP_PIN) == BUTTON_PRESSED) {
        gpio_intr_disable(ESTOP_PIN);
        atomic_store(&s_halted, true);
        s_estop_time_us = esp_timer_get_time();
        xTaskNotifyGive(s_estop_task);
    }

    ESP_LOGI(TAG, "ready: parts button GPIO%d, E-stop BOOT (GPIO%d), pot GPIO1, alarm LED GPIO%d",
             (int)PART_PIN, (int)ESTOP_PIN, (int)ALARM_LED_PIN);
}
