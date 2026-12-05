#pragma once
/*
 * HEART: рівно раз на секунду, 100 мс світить. xTaskDelayUntil рахує від абсолютної
 * точки відліку, тож час роботи тіла циклу не накопичується.
 * Задача сама міряє, чи не відстає: на кожному спалаху порівнює esp_timer з ідеальним
 * графіком "перший спалах + N x 1 с". Результат - у звіті SERVICE.
 */
#include <stdint.h>

typedef struct {
    uint32_t flashes;     /* скільки спалахів від старту */
    int64_t  drift_us;    /* останній спалах відносно ідеального графіка (+ = відстає) */
    int64_t  max_late_us; /* найбільше запізнення за весь час */
} heart_stats_t;

void heart_task(void *arg);
void heart_stop(void);
void heart_get_stats(heart_stats_t *out);
