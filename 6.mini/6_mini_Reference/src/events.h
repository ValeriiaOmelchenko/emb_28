#pragma once
/*
 * Коди подій журналу і номери дверей.
 * Чистий C без ESP-IDF: їх використовує і автомат шлюзу (airlock.c), і журнал, і логер.
 */

typedef enum {
    DOOR_A = 0, /* з коридору */
    DOOR_B,     /* у лабораторію */
    DOOR_COUNT
} door_t;

typedef enum {
    EV_BOOT,          /* arg: esp_reset_reason_t - чому стартували (не з глибокого сну) */
    EV_WAKE,          /* arg: маска входів, що розбудили (біт = input_id_t) */
    EV_REQ,           /* arg: двері. Натиснули REQ */
    EV_PENDING,       /* arg: двері. Запит відкладено до кінця проходу / циклу */
    EV_UNLOCK,        /* arg: двері */
    EV_AUTOLOCK,      /* arg: двері. Не відчинили за 10 с - замкнули */
    EV_DOOR_OPEN,     /* arg: двері */
    EV_DOOR_CLOSE,    /* arg: двері */
    EV_LOCK,          /* arg: двері. Зачинили - замкнули */
    EV_CYCLE_START,
    EV_CYCLE_END,
    EV_WARN,          /* arg: двері. Відчинені довше 20 с */
    EV_WARN_CLEAR,    /* arg: двері */
    EV_TAMPER,        /* arg: двері. Відчинені при замкненому замку - тривога */
    EV_EMERGENCY,
    EV_EMERGENCY_END,
    EV_ALARM_RESET,
    EV_RESET_REFUSED, /* SERVICE 3 с, але якісь двері відчинені */
    EV_INPUT_FAULT,   /* arg: двері. Датчик не стабілізувався за 500 мс */
    EV_INPUT_OK,      /* arg: двері. Датчик знову стабільний */
    EV_SLEEP,
    EV_COUNT
} ev_code_t;
