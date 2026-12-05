#pragma once
/*
 * Єдиний власник консолі. Інші задачі не друкують нічого: кладуть у чергу запис фіксованого
 * розміру (без форматування) з таймаутом 0 і йдуть далі. Тому:
 *   - рядки ніколи не перемішуються (друкує одна задача, кожен рядок - один fputs);
 *   - реакція control не залежить від того, що зараз друкується (звіт - сотні мілісекунд).
 */
#include <stdbool.h>
#include <stdint.h>

#include "airlock.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "journal.h"

void logger_init(void);
void logger_task(void *arg);
void logger_watch(TaskHandle_t task, const char *name, uint32_t stack_bytes);
void logger_post_event(const journal_rec_t *rec, bool saved);
void logger_request_report(void);
bool logger_flush(TickType_t timeout);
void logger_set_state(air_state_t st);
