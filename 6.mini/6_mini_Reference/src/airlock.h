#pragma once
/*
 * Автомат шлюзу. Чистий C: не знає ні про GPIO, ні про FreeRTOS.
 * На вхід - події (запит, двері відчинили/зачинили, утримання кнопок) і поточний час у мс,
 * на вихід - стан замків і світлодіодів (air_outputs) і події для журналу (через emit).
 * Тому його можна перевірити на ПК, підставляючи час вручну.
 */
#include <stdbool.h>
#include <stdint.h>

#include "events.h"

#define AIR_UNLOCK_TIMEOUT_MS UINT32_C(10000) /* відімкнені, але не відчинені - замкнути */
#define AIR_DOOR_WARN_MS      UINT32_C(20000) /* відчинені довше - попередження */
#define AIR_CYCLE_MS          UINT32_C(5000)  /* знезараження */
#define AIR_NO_DEADLINE       UINT32_MAX

typedef enum {
    AIR_ST_IDLE,      /* обидві двері замкнені й зачинені */
    AIR_ST_UNLOCKED,  /* одні двері відімкнені, чекаємо, що їх відчинять */
    AIR_ST_OPEN,      /* ці двері відчинені */
    AIR_ST_CYCLE,     /* знезараження, обидві замкнені */
    AIR_ST_ALARM,     /* злам: тримається до SERVICE 3 с */
    AIR_ST_EMERGENCY, /* аварійне відкриття: обидві відімкнені */
    AIR_ST_COUNT
} air_state_t;

typedef enum {
    AIR_IN_REQ,          /* натиснули REQ (door) */
    AIR_IN_DOOR_OPEN,    /* датчик дверей: відчинено (door) */
    AIR_IN_DOOR_CLOSE,   /* датчик дверей: зачинено (door) */
    AIR_IN_EMERGENCY,    /* REQ_A + REQ_B утримують 2 с */
    AIR_IN_SERVICE_HOLD  /* SERVICE утримують 3 с */
} air_input_t;

typedef enum {
    AIR_ALARM_LED_OFF,
    AIR_ALARM_LED_WARN,   /* повільно, 1 Гц */
    AIR_ALARM_LED_TAMPER, /* швидко, 5 Гц */
    AIR_ALARM_LED_STEADY  /* аварійне відкриття */
} air_alarm_led_t;

typedef void (*air_emit_fn)(ev_code_t code, uint8_t arg);

typedef struct {
    air_state_t state;
    door_t      door;                  /* UNLOCKED / OPEN: які двері */
    uint8_t     pending_mask;          /* відкладені запити: біт 0 - A, біт 1 - B */
    door_t      pending_first;         /* який із двох запитів прийшов першим */
    bool        door_open[DOOR_COUNT]; /* віддебаунсений стан датчиків */
    bool        warn;                  /* OPEN довше 20 с */
    uint32_t    t_state_ms;            /* коли увійшли в поточний стан */
    air_emit_fn emit;
} airlock_t;

typedef struct {
    bool            locked[DOOR_COUNT];
    bool            cycle_blink;
    air_alarm_led_t alarm;
} air_outputs_t;

void          air_init(airlock_t *a, air_emit_fn emit, uint32_t now_ms);
void          air_input(airlock_t *a, air_input_t in, door_t door, uint32_t now_ms);
void          air_tick(airlock_t *a, uint32_t now_ms);
uint32_t      air_ms_to_deadline(const airlock_t *a, uint32_t now_ms);
air_outputs_t air_outputs(const airlock_t *a);
bool          air_is_quiet(const airlock_t *a);
const char   *air_state_name(air_state_t s);
