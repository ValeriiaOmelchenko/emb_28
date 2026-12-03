# module6_freertos - FreeRTOS на STM32 (BlackPill F411)

Один проєкт, у якому зібрано всі теми модуля 6. Основна мета - показати, що на STM32
пишеться так само, як на ESP32, а що інакше.

| Урок | Тема | Де в коді |
|---|---|---|
| 6.1 | Задачі, `vTaskDelayUntil` | `App/app_main.c` - heartbeat LED; одна функція задачі для двох датчиків через `pvParameters` (`app_sensors.c`) |
| 6.2 | Планувальник, пріоритети, runtime stats | `App/app_config.h` (пріоритети), `App/app_stats.c` (команда `s`) |
| 6.3 | Черги | `App/app_sensors.c` - 2 producers → `sensor_q` → consumer; `App/app_log.c` - черга рядків для UART |
| 6.4 | Кінцевий автомат | `App/app_fsm.c` - стани RUN / HALTED / LOGGER / TRANSFER, таблиця обробників |
| 6.5 | ISR, спільні ресурси | `App/app_buttons.c` (ISR, atomic, debounce), `App/app_report.c` (mutex, критична секція, аварійна задача) |
| 6.6 | Енергозбереження | `App/app_power.c` - tickless idle + Sleep, STOP + пробудження від RTC / кнопки |
| 6.7 | Надійність | stack overflow hook, malloc failed hook, запас стека в `s`, `configASSERT`, `app_fatal()` |

## Залізо

- WeAct BlackPill STM32F411CEU6 (кварци 25 МГц і 32,768 кГц на платі)
- ST-Link V2 (програмування і дебаг по SWD)
- USB-UART адаптер з логікою 3,3 В (CP2102 / CH340 / FT232)
- 1 тактова кнопка (друга - KEY на самій платі)

АЦП не використовується: «датчики» симульовані програмно.

## Схема підключення

```
            ST-Link V2                       BlackPill STM32F411
          +-------------+                 +------------------------------+
          |      3.3V   o-----------------o 3V3   (роз'єм SWD на торці)  |
          |     SWDIO   o-----------------o DIO   = PA13                 |
          |     SWCLK   o-----------------o SCK   = PA14                 |
          |       GND   o-----------------o GND                          |
          +-------------+                 |                              |
                                          |                              |
         USB-UART 3,3 В                   |                              |
          +-------------+                 |                              |
          |        TX   o-----------------o PA10  (USART1_RX)            |
          |        RX   o-----------------o PA9   (USART1_TX)            |
          |       GND   o-----------------o GND                          |
          |  (VCC не    |                 |                              |
          |  підключати)|                 |                              |
          +-------------+                 |                              |
                                          |  PA0 ---[ KEY ]--- GND       |  кнопка A, на платі
                                          |                              |
                       кнопка B           |                              |
                 GND ----[ S1 ]-----------o PB1                          |
                                          |                              |
                                          |  PC13 --|<|--[R]-- 3V3       |  синій LED, на платі
                                          +------------------------------+
```

| Сигнал | Пін | Налаштування | Примітка |
|---|---|---|---|
| LED | PC13 | вихід, старт у HIGH | LED на платі світиться при LOW (катод на піні) |
| Кнопка A | PA0 | EXTI0, спад, внутрішній pull-up | KEY на платі замикає PA0 на GND |
| Кнопка B | PB1 | EXTI1, спад, внутрішній pull-up | зовнішня кнопка між PB1 і GND |
| UART TX | PA9 | USART1, 115200 8N1 | на RX адаптера |
| UART RX | PA10 | USART1 | на TX адаптера |
| SWD | PA13 / PA14 | Serial Wire | не займати під GPIO |

Важливі моменти (Trust No Pin):
- Земля адаптера і плати має бути спільною, інакше UART показуватиме сміття.
- Живлення лише з одного джерела: USB-C плати або 3,3 В ST-Link. VCC адаптера не підключати,
  а 5 В адаптера на 3V3 - ніколи.
- Кнопки без зовнішніх резисторів: працює внутрішній pull-up (~40 кОм). На довгих дротах
  (>20 см) краще поставити зовнішній 10 кОм на 3V3 і 100 нФ на GND.
- PC13 живиться від backup-домену: максимум 3 мА, працює лише на повільній швидкості.
  Для зовнішнього LED цей пін не годиться, вбудованому вистачає.
- Кнопки на PA0 і PB1, а не на PA0 і PB0: на STM32 EXTI0 спільний для PA0, PB0, PC0...
  Двом кнопкам потрібні різні номери пінів.

## Що налаштовано в CubeMX

- RCC: HSE і LSE - кварц. PLL: 25 МГц / M 25 × N 192 / P 2 = 96 МГц; APB1 48, APB2 96. RTC від LSE.
- SYS: Debug = Serial Wire; Timebase = TIM1. SysTick забирає FreeRTOS.
- NVIC: EXTI0, EXTI1, USART1, RTC wakeup мають пріоритет 6 (числово ≥ 5, див. нижче).
- FreeRTOS (CMSIS_V2): heap_4 24 КБ, tickless idle, stack overflow check 2, malloc failed hook,
  runtime stats, newlib reentrant, static + dynamic allocation.

Що я змінила в згенерованих файлах:
- `module6_freertos.ioc`, `Src/main.c`, `Inc/main.h` - мітки й режими пінів (так, як їх згенерує CubeMX).
- `Src/main.c` у блоках `USER CODE`: `#include "app.h"`, вимкнення WakeUp-таймера після
  `MX_RTC_Init` (CubeMX вмикає його з лічильником 0, тобто переривання кожні 0,5 мс),
  `app_init()` перед `osKernelStart()`, видалення `defaultTask`.
- `Src/freertos.c` у блоках `USER CODE`: тіла stack overflow / malloc failed hook.
- `STM32CubeIDE/.project` - linked folder `Application/App` → `App/`;
  `STM32CubeIDE/.cproject` - include path `../../App`.

Увесь код застосунку лежить у `App/`. CubeMX цю папку не чіпає.

## Збірка і прошивка

1. STM32CubeIDE → File → Import → Existing Projects into Workspace → папка `STM32CubeIDE/`.
2. Project → Build (Debug). Run → Debug, ST-Link (OpenOCD або ST-LINK GDB server).
3. Термінал на COM-порт адаптера: 115200 8N1, кодування UTF-8.

Якщо після регенерації в CubeMX папка `App` зникла з дерева проєкту: правою кнопкою на
`Application` → New → Folder → Advanced → Link to alternate location → `PARENT-1-PROJECT_LOC/App`,
і перевірити include path `../../App` (Properties → C/C++ Build → Settings → MCU GCC Compiler → Include paths).

Код написаний на C17. Компілюється і з gnu11 (стандарт CubeIDE за замовчуванням); C17 можна
поставити в MCU GCC Compiler → General → Language standard. Перевірено з
`-Wall -Wextra -Wshadow -Wconversion`: попереджень немає.

## Як працює

Команди з терміналу: `s` - статистика задач, `p` - режим логера, `a` - відповідь у TRANSFER,
`r` - перезапуск після аварії, `h` - довідка.

```
              'p'                     кнопка A
     RUN ------------> LOGGER ---------------------> TRANSFER
      ^                 |   ^  RTC: планова перевірка   |
      |                 |   +---------------------------+  'a' або 4 с
      | 'r'             | кнопка B
      +---- HALTED <----+------ (з будь-якого стану)
```

- RUN: кнопка A - «оптичний датчик», ISR додає +1 до лічильника деталей. Раз на секунду звіт:
  деталі, швидкість за хвилину, температура і вологість. LED коротко блимає раз на секунду.
- HALTED: кнопка B будить найпріоритетнішу задачу `alarm`. Вона зупиняє лічбу, вмикає LED
  і під mutex пише `SYSTEM HALTED!` у звіт. Вихід зі стану - `r`.
- LOGGER (6.6): МК у STOP. Раз на 10 с його будить RTC, і він робить «планову перевірку».
  Кнопка A - тригер. LED не світиться.
- TRANSFER: «Увага, тригер! ... N планових перевірок», «Встановлення з'єднання...». Потім 4 с
  очікування `a`. Тим часом ядро спить у Sleep, UART при цьому слухає. Далі передача даних
  і повернення в LOGGER.

Приклад виводу:
```
[fsm] start in RUN
[report] parts=<всього> speed=<за хв>/min T=<0,1 °C> C H=<0,1 %> %
[stats] state=RUN uptime=<мс>
task       st prio  stack free  cpu
<ім'я>     <стан X/R/B/S> <пріоритет> <слова> w (<байти> B) <%>
...
```
Реальні числа запасу стека і завантаження CPU залежать від збірки: зніміть їх на платі
і подивіться, чи не завеликі стеки в `app_config.h` (6.7).

## STM32 проти ESP32: що інакше

| Тема | ESP32-S3 (ESP-IDF) | STM32F411 (CubeMX + HAL) |
|---|---|---|
| Хто запускає RTOS | ROM/bootloader, `app_main()` уже задача | `main()`: HAL, такти, периферія, потім `osKernelStart()` |
| Ядра | 2, `xTaskCreatePinnedToCore` | 1, звичайний `xTaskCreate` / `xTaskCreateStatic` |
| Розмір стека в API | байти | слова (×4 байти) |
| `uxTaskGetStackHighWaterMark` | байти | слова |
| Версія FreeRTOS | 10.5 (форк Espressif) | 10.3.1: немає `xTaskDelayUntil`, лише `vTaskDelayUntil` |
| `configMAX_PRIORITIES` | 25 | 56 (так налаштовує CMSIS-RTOS v2) |
| Системний тік | свій таймер, HAL-тіку немає | SysTick - FreeRTOS, HAL-тік на TIM1 |
| Пріоритети переривань | будь-яке переривання може викликати `...FromISR` | лише з пріоритетом числово ≥ 5 (`configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY`). 0..4 вище за ядро, виклик API звідти ламає ядро без жодної помилки (тут перевіряє `configASSERT` в `app_init`) |
| Критична секція | `portENTER_CRITICAL(&spinlock)` - ще й проти другого ядра | `taskENTER_CRITICAL()` - маскує переривання ≥ 5 через BASEPRI |
| Атомарні операції | `stdatomic` (S32C1I) | `stdatomic` (LDREX/STREX) |
| Обробник GPIO | `gpio_isr_handler_add` на конкретний пін | `HAL_GPIO_EXTI_Callback(pin)` - одна функція на всі лінії; лінія EXTI спільна для однакових номерів пінів |
| Debounce | `gpio_intr_disable(pin)` | `HAL_NVIC_DisableIRQ(EXTIx_IRQn)` |
| Вивід логів | `ESP_LOGI` (потокобезпечний) | своя gatekeeper-задача + `HAL_UART_Transmit_IT` |
| Атрибут ISR | `IRAM_ATTR`: під час запису у зовнішній флеш кеш вимикається, ISR має бути в RAM | не потрібен: внутрішній флеш завжди доступний для виконання |
| Light sleep | `esp_light_sleep_start()`, такти й час ОС відновлюються самі | STOP: після пробудження `SystemClock_Config()` вручну, тік ОС стоїть |
| Deep sleep | RAM втрачено, `RTC_DATA_ATTR` | Standby: RAM втрачено, backup-регістри RTC (тут не реалізовано) |
| Автоматичний сон в Idle | `CONFIG_PM_ENABLE` + tickless | `configUSE_TICKLESS_IDLE` + свій `PreSleepProcessing()` (WFI робить він, не порт) |
| Трасування | SystemView через JTAG/UART | SystemView потребує J-Link; з ST-Link - runtime stats і вікна FreeRTOS у CubeIDE |
| Дебаг у сні | USB-JTAG відвалюється | `HAL_DBGMCU_EnableDBGStopMode()` (у Debug-збірці) |

## Пастки

- Пріоритет EXTI 0..4 + `xQueueSendFromISR` = хаотичні збої. Спробуйте поставити 4 у CubeMX і подивіться, як спрацює `configASSERT`.
- SYS → Debug не ввімкнено → після першої прошивки ST-Link «не бачить» плату (лікується BOOT0 + Connect under reset).
- STOP без `SystemClock_Config()` → після пробудження все працює в 6 разів повільніше, UART видає сміття (baud від 16 МГц замість 96).
- `HAL_Delay()` у задачі: busy-wait на HAL-тіку, а в tickless цей тік ще й призупиняється.
- Без перезапуску прийому в `HAL_UART_ErrorCallback` перший же overrun назавжди «вбиває» RX.
- `vTaskList()` у 10.3.1 пише через `sprintf` без меж буфера, тому тут свій друк із `uxTaskGetSystemState()`.

## 🚀 На виріст

- Standby + backup-регістри RTC: справжній аналог deep sleep (струм ~2 мкА; пробудження - пін WKUP PA0 по фронту вгору, тобто кнопка на 3V3, а не на GND).
- Компенсація часу ОС після STOP через `vTaskStepTick()` або власний `portSUPPRESS_TICKS_AND_SLEEP` на LPTIM/RTC.
- UART на DMA замість переривання на кожен байт.
- Зменшити `configTOTAL_HEAP_SIZE`: усе створено статично, heap_4 майже порожній (див. `heap free` у `s`).
- Вимірювання струму: на BlackPill світлодіод живлення й LDO самі споживають кілька мА, тож щоб побачити реальний струм STOP, треба живити МК напряму і випаяти LED живлення.
