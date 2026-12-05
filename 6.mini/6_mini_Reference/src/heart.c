#include "heart.h"

#include "app_config.h"
#include "freertos/task.h"

#define HEART_PERIOD_US ((int64_t)HEART_PERIOD_MS * INT64_C(1000))

/* 64-бітні значення пишемо на одному ядрі, читаємо (звіт) на іншому. На 32-бітному Xtensa
 * запис int64_t - дві інструкції, тож без критичної секції можна прочитати "половинку". */
static portMUX_TYPE  s_lock = portMUX_INITIALIZER_UNLOCKED;
static heart_stats_t s_stats;
static int64_t       s_first_us;
static TaskHandle_t  s_self;

void heart_task(void *arg)
{
    (void)arg;
    s_self             = xTaskGetCurrentTaskHandle();
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        gpio_set_level(PIN_HEART, LED_ON);
        const int64_t now_us = esp_timer_get_time();

        taskENTER_CRITICAL(&s_lock);
        if (s_stats.flashes == 0U) {
            s_first_us = now_us;
        }
        s_stats.drift_us = now_us - (s_first_us + ((int64_t)s_stats.flashes * HEART_PERIOD_US));
        if (s_stats.drift_us > s_stats.max_late_us) {
            s_stats.max_late_us = s_stats.drift_us;
        }
        s_stats.flashes++;
        taskEXIT_CRITICAL(&s_lock);

        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(HEART_ON_MS));
        gpio_set_level(PIN_HEART, LED_OFF);
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(HEART_PERIOD_MS - HEART_ON_MS));
    }
}

void heart_stop(void)
{
    if (s_self != NULL) {
        vTaskSuspend(s_self);
    }
    gpio_set_level(PIN_HEART, LED_OFF);
}

void heart_get_stats(heart_stats_t *out)
{
    taskENTER_CRITICAL(&s_lock);
    *out = s_stats;
    taskEXIT_CRITICAL(&s_lock);
}
