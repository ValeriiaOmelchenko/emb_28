#pragma once
/*
 * Журнал 32 останніх подій і лічильники в RTC-пам'яті.
 * Переживає глибокий сон і програмний reset (panic, watchdog), губиться лише при вимкненні
 * живлення або brownout. Пише задача control, читає (для звіту) logger - тому mutex.
 */
#include <stdbool.h>
#include <stdint.h>

#include "esp_system.h"
#include "events.h"
#include "freertos/FreeRTOS.h"

#define JOURNAL_LEN UINT32_C(32)

typedef struct {
    uint32_t t_s;  /* час від увімкнення живлення (RTC іде і в глибокому сні) */
    uint16_t t_ms;
    uint8_t  code; /* ev_code_t */
    uint8_t  arg;
} journal_rec_t;

typedef struct {
    uint32_t cycles;
    uint32_t alarms; /* злами + аварійні відкриття */
    uint32_t warnings;
    uint32_t sleeps;
    uint32_t wakes;
    uint32_t boots;
} journal_counters_t;

typedef struct {
    uint32_t           magic;
    uint32_t           head;  /* куди писати наступний запис */
    uint32_t           count; /* скільки валідних записів, <= JOURNAL_LEN */
    uint32_t           total; /* скільки подій за весь час */
    journal_counters_t cnt;
    journal_rec_t      rec[JOURNAL_LEN];
    uint32_t           crc; /* CRC32 усього, що вище; останнє поле */
} journal_store_t;

void     journal_init(esp_reset_reason_t reason, uint8_t wake_inputs);
bool     journal_add(ev_code_t code, uint8_t arg, journal_rec_t *out);
bool     journal_snapshot(journal_store_t *dst, TickType_t timeout);
void     journal_last(journal_rec_t *out);
bool     journal_was_cleared(void);
uint32_t journal_lock_timeouts(void);
