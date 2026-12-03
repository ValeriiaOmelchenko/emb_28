/*
 * app_sensors.c - черги (6.3): кілька producers -> одна черга -> один consumer.
 *
 * АЦП у проєкті не використовуємо, тож датчики симульовані: трикутна хвиля + шум.
 * Обидва producers - ОДНА функція задачі, різниця лише в static const конфігу,
 * переданому через pvParameters.
 *
 * Черга копіює повідомлення за значенням (sizeof(sensor_msg_t) байтів), тож producer
 * може одразу перезаписати свою локальну змінну. Так само, як на ESP32.
 */
#include <stdatomic.h>

#include "app.h"

#include "queue.h"

typedef struct {
    uint8_t sensor_id;
    int16_t value;       /* 0,1 одиниці */
    TickType_t tick;     /* коли виміряно */
} sensor_msg_t;

typedef struct {
    const char *name;
    uint8_t sensor_id;
    uint32_t period_ms;
    int16_t base;        /* середнє значення, 0,1 одиниці */
    int16_t amplitude;   /* розмах хвилі, 0,1 одиниці */
    uint32_t wave_steps; /* кроків на півперіод хвилі */
} sensor_cfg_t;

static const sensor_cfg_t k_sensors[SENSOR_COUNT] = {
    [SENSOR_TEMP] = { .name = "temp", .sensor_id = SENSOR_TEMP, .period_ms = UINT32_C(500),
                      .base = INT16_C(215), .amplitude = INT16_C(40), .wave_steps = UINT32_C(20) },
    [SENSOR_HUM]  = { .name = "hum",  .sensor_id = SENSOR_HUM,  .period_ms = UINT32_C(700),
                      .base = INT16_C(450), .amplitude = INT16_C(100), .wave_steps = UINT32_C(15) },
};

static StaticQueue_t s_sensor_queue_cb;
static uint8_t s_sensor_queue_storage[SENSOR_QUEUE_LEN * sizeof(sensor_msg_t)];
static QueueHandle_t s_sensor_queue;

static StackType_t s_sensor_stack[SENSOR_COUNT][STACK_SENSOR_WORDS];
static StaticTask_t s_sensor_tcb[SENSOR_COUNT];
static StackType_t s_hub_stack[STACK_HUB_WORDS];
static StaticTask_t s_hub_tcb;

static atomic_uint s_sensor_dropped;

/* ---------- Симуляція (чиста функція: стан шуму передає той, хто викликає) ---------- */
int16_t app_sensor_simulate(uint8_t sensor_id, uint32_t step, uint32_t *rng_state)
{
    if (sensor_id >= SENSOR_COUNT) {
        return INT16_C(0);
    }
    const sensor_cfg_t *cfg = &k_sensors[sensor_id];

    uint32_t phase = step % (UINT32_C(2) * cfg->wave_steps);
    uint32_t tri = (phase < cfg->wave_steps) ? phase : (UINT32_C(2) * cfg->wave_steps - phase);
    int32_t value = (int32_t)cfg->base - (int32_t)cfg->amplitude / 2
                    + ((int32_t)cfg->amplitude * (int32_t)tri) / (int32_t)cfg->wave_steps;

    /* LCG (Numerical Recipes): шум -2..+2 */
    *rng_state = (*rng_state * UINT32_C(1664525)) + UINT32_C(1013904223);
    value += (int32_t)((*rng_state >> 24) % UINT32_C(5)) - 2;

    return (int16_t)value;
}

uint32_t app_sensor_dropped(void)
{
    return atomic_load(&s_sensor_dropped);
}

/* ---------- Producer ---------- */
static void sensor_task(void *arg)
{
    const sensor_cfg_t *cfg = arg; /* void * -> вказівник неявно, cast у C не потрібен */
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t step = 0U;
    uint32_t rng = UINT32_C(12345) + cfg->sensor_id;

    for (;;) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(cfg->period_ms));
        sensor_msg_t msg = {
            .sensor_id = cfg->sensor_id,
            .value = app_sensor_simulate(cfg->sensor_id, step++, &rng),
            .tick = xTaskGetTickCount(),
        };
        /* Таймаут 0: свіже вимірювання важливіше за старе, датчик не має блокуватись */
        if (xQueueSend(s_sensor_queue, &msg, 0) != pdPASS) {
            atomic_fetch_add(&s_sensor_dropped, 1U);
        }
    }
}

/* ---------- Consumer ---------- */
static void hub_task(void *arg)
{
    (void)arg;
    sensor_msg_t msg;
    for (;;) {
        /* portMAX_DELAY: consumer без даних не має чого робити - чекає, не їсть CPU */
        (void)xQueueReceive(s_sensor_queue, &msg, portMAX_DELAY);
        app_report_set_sensor(msg.sensor_id, msg.value);
    }
}

void app_sensors_init(void)
{
    s_sensor_queue = xQueueCreateStatic(SENSOR_QUEUE_LEN, sizeof(sensor_msg_t), s_sensor_queue_storage,
                                        &s_sensor_queue_cb);
    configASSERT(s_sensor_queue != NULL);
    vQueueAddToRegistry(s_sensor_queue, "sensor_q");

    TaskHandle_t h = xTaskCreateStatic(hub_task, "hub", STACK_HUB_WORDS, NULL, PRIO_HUB, s_hub_stack, &s_hub_tcb);
    configASSERT(h != NULL);

    for (uint8_t i = 0U; i < SENSOR_COUNT; i++) {
        /* xTaskCreateStatic приймає void *, тому const доводиться зняти саме тут;
         * у задачі конфіг знову читаємо через const-вказівник */
        h = xTaskCreateStatic(sensor_task, k_sensors[i].name, STACK_SENSOR_WORDS, (void *)&k_sensors[i],
                              PRIO_SENSOR, s_sensor_stack[i], &s_sensor_tcb[i]);
        configASSERT(h != NULL);
    }
}
