#include "airlock.h"

#include <assert.h>
#include <stddef.h>

#define PENDING_BIT(d) ((uint8_t)(1U << (unsigned)(d)))

static const char *const s_state_names[AIR_ST_COUNT] = {
    [AIR_ST_IDLE]      = "IDLE",
    [AIR_ST_UNLOCKED]  = "UNLOCKED",
    [AIR_ST_OPEN]      = "OPEN",
    [AIR_ST_CYCLE]     = "CYCLE",
    [AIR_ST_ALARM]     = "ALARM",
    [AIR_ST_EMERGENCY] = "EMERGENCY",
};

static door_t other(door_t d)
{
    return (d == DOOR_A) ? DOOR_B : DOOR_A;
}

static void enter(airlock_t *a, air_state_t s, uint32_t now_ms)
{
    a->state      = s;
    a->t_state_ms = now_ms;
}

/* Скільки пройшло з входу в стан. Беззнакова різниця правильна і після переповнення
 * лічильника мілісекунд (49,7 доби): контролер висить на стіні роками. */
static uint32_t in_state_ms(const airlock_t *a, uint32_t now_ms)
{
    return (uint32_t)(now_ms - a->t_state_ms);
}

static void clear_warn(airlock_t *a)
{
    if (a->warn) {
        a->warn = false;
        a->emit(EV_WARN_CLEAR, (uint8_t)a->door);
    }
}

/* Відмикаємо двері d. Інваріант шлюзу: лише коли інші двері зачинені.
 * Єдине місце в коді, яке переводить двері у "відімкнено". */
static void grant(airlock_t *a, door_t d, uint32_t now_ms)
{
    if (a->door_open[other(d)]) {
        return; /* сюди не дійти (відчинені при замкненому замку = ALARM), але перевірка нічого не коштує */
    }
    a->door = d;
    enter(a, AIR_ST_UNLOCKED, now_ms);
    a->emit(EV_UNLOCK, (uint8_t)d);
}

/* Повторні натискання тієї самої кнопки не створюють нових запитів: це біт, а не лічильник. */
static void add_pending(airlock_t *a, door_t d)
{
    if ((a->pending_mask & PENDING_BIT(d)) != 0U) {
        return;
    }
    if (a->pending_mask == 0U) {
        a->pending_first = d;
    }
    a->pending_mask |= PENDING_BIT(d);
    a->emit(EV_PENDING, (uint8_t)d);
}

/* Кінець проходу або циклу: виконуємо відкладений запит (перший за часом), інакше спокій. */
static void serve_pending_or_idle(airlock_t *a, uint32_t now_ms)
{
    enter(a, AIR_ST_IDLE, now_ms);
    if (a->pending_mask == 0U) {
        return;
    }
    const door_t d = ((a->pending_mask & PENDING_BIT(a->pending_first)) != 0U) ? a->pending_first
                                                                                : other(a->pending_first);
    a->pending_mask &= (uint8_t)~PENDING_BIT(d);
    a->pending_first = other(d); /* якщо лишився другий запит, він тепер перший */
    grant(a, d, now_ms);
}

static void start_cycle(airlock_t *a, uint32_t now_ms)
{
    enter(a, AIR_ST_CYCLE, now_ms);
    a->emit(EV_CYCLE_START, 0U);
}

static void tamper(airlock_t *a, door_t d, uint32_t now_ms)
{
    a->pending_mask = 0U; /* після зламу старі запити вже нічого не значать */
    clear_warn(a);
    enter(a, AIR_ST_ALARM, now_ms);
    a->emit(EV_TAMPER, (uint8_t)d);
}

void air_init(airlock_t *a, air_emit_fn emit, uint32_t now_ms)
{
    *a = (airlock_t){
        .state         = AIR_ST_IDLE,
        .door          = DOOR_A,
        .pending_first = DOOR_A,
        .t_state_ms    = now_ms,
        .emit          = emit,
    };
}

void air_input(airlock_t *a, air_input_t in, door_t door, uint32_t now_ms)
{
    switch (in) {
    case AIR_IN_REQ:
        switch (a->state) {
        case AIR_ST_IDLE:
            grant(a, door, now_ms);
            break;
        case AIR_ST_UNLOCKED:
        case AIR_ST_OPEN:
            if (door != a->door) {
                add_pending(a, door); /* ці двері ще не пройдені - інші почекають */
            }
            break;
        case AIR_ST_CYCLE:
            add_pending(a, door);
            break;
        default:
            break; /* ALARM / EMERGENCY: запит лише в журналі */
        }
        break;

    case AIR_IN_DOOR_OPEN:
        a->door_open[door] = true;
        if ((a->state == AIR_ST_ALARM) || (a->state == AIR_ST_EMERGENCY)) {
            break;
        }
        if ((a->state == AIR_ST_UNLOCKED) && (door == a->door)) {
            a->warn = false;
            enter(a, AIR_ST_OPEN, now_ms);
            break;
        }
        if ((a->state == AIR_ST_OPEN) && (door == a->door)) {
            break;
        }
        tamper(a, door, now_ms); /* відчинили двері із замкненим замком */
        break;

    case AIR_IN_DOOR_CLOSE:
        a->door_open[door] = false;
        if ((a->state == AIR_ST_OPEN) && (door == a->door)) {
            clear_warn(a);
            a->emit(EV_LOCK, (uint8_t)door); /* замикаємо, щойно зачинили */
            start_cycle(a, now_ms);
        }
        break; /* в ALARM зачинення тривогу не знімає: лише SERVICE 3 с */

    case AIR_IN_EMERGENCY:
        if (a->state != AIR_ST_EMERGENCY) {
            a->pending_mask = 0U;
            clear_warn(a);
            enter(a, AIR_ST_EMERGENCY, now_ms);
            a->emit(EV_EMERGENCY, 0U);
        }
        break;

    case AIR_IN_SERVICE_HOLD:
        if ((a->state != AIR_ST_ALARM) && (a->state != AIR_ST_EMERGENCY)) {
            break;
        }
        if (a->door_open[DOOR_A] || a->door_open[DOOR_B]) {
            /* Скинути з відчиненими дверима = одразу знову злам (замки замкнуться). Відмовляємо явно. */
            a->emit(EV_RESET_REFUSED, 0U);
            break;
        }
        a->emit((a->state == AIR_ST_ALARM) ? EV_ALARM_RESET : EV_EMERGENCY_END, 0U);
        start_cycle(a, now_ms); /* камера могла бути відкрита в обидва боки - знезаражуємо */
        break;
    }
}

void air_tick(airlock_t *a, uint32_t now_ms)
{
    switch (a->state) {
    case AIR_ST_UNLOCKED:
        if (in_state_ms(a, now_ms) >= AIR_UNLOCK_TIMEOUT_MS) {
            a->emit(EV_AUTOLOCK, (uint8_t)a->door);
            serve_pending_or_idle(a, now_ms); /* камеру не відчиняли - цикл не потрібен */
        }
        break;
    case AIR_ST_OPEN:
        if (!a->warn && (in_state_ms(a, now_ms) >= AIR_DOOR_WARN_MS)) {
            a->warn = true;
            a->emit(EV_WARN, (uint8_t)a->door);
        }
        break;
    case AIR_ST_CYCLE:
        if (in_state_ms(a, now_ms) >= AIR_CYCLE_MS) {
            a->emit(EV_CYCLE_END, 0U);
            serve_pending_or_idle(a, now_ms);
        }
        break;
    default:
        break;
    }
}

static uint32_t remaining(const airlock_t *a, uint32_t now_ms, uint32_t timeout_ms)
{
    const uint32_t passed = in_state_ms(a, now_ms);
    return (passed >= timeout_ms) ? 0U : (timeout_ms - passed);
}

uint32_t air_ms_to_deadline(const airlock_t *a, uint32_t now_ms)
{
    switch (a->state) {
    case AIR_ST_UNLOCKED:
        return remaining(a, now_ms, AIR_UNLOCK_TIMEOUT_MS);
    case AIR_ST_OPEN:
        return a->warn ? AIR_NO_DEADLINE : remaining(a, now_ms, AIR_DOOR_WARN_MS);
    case AIR_ST_CYCLE:
        return remaining(a, now_ms, AIR_CYCLE_MS);
    default:
        return AIR_NO_DEADLINE; /* нового переходу без події не буде */
    }
}

air_outputs_t air_outputs(const airlock_t *a)
{
    air_outputs_t o = {.cycle_blink = (a->state == AIR_ST_CYCLE)};
    for (size_t d = 0; d < (size_t)DOOR_COUNT; d++) {
        const bool this_door_open = ((a->state == AIR_ST_UNLOCKED) || (a->state == AIR_ST_OPEN)) &&
                                    (a->door == (door_t)d);
        o.locked[d] = !(this_door_open || (a->state == AIR_ST_EMERGENCY));
    }
    if (a->state == AIR_ST_EMERGENCY) {
        o.alarm = AIR_ALARM_LED_STEADY;
    } else if (a->state == AIR_ST_ALARM) {
        o.alarm = AIR_ALARM_LED_TAMPER;
    } else if (a->warn) {
        o.alarm = AIR_ALARM_LED_WARN;
    } else {
        o.alarm = AIR_ALARM_LED_OFF;
    }
    return o;
}

bool air_is_quiet(const airlock_t *a)
{
    return (a->state == AIR_ST_IDLE) && (a->pending_mask == 0U) && !a->door_open[DOOR_A] &&
           !a->door_open[DOOR_B];
}

const char *air_state_name(air_state_t s)
{
    return ((unsigned)s < (unsigned)AIR_ST_COUNT) ? s_state_names[s] : "?";
}
