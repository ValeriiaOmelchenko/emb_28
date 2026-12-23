# Embedded - група 28: практика та еталони

Код з уроків і еталонні рішення домашніх завдань. Плата курсу - ESP32-S3-DevKitC-1, середовище - VS Code + PlatformIO.

## Як користуватися

1. Клонуйте репозиторій у шлях латиницею без пробілів, наприклад `C:\esp\emb_28`. ESP-IDF не збирається, якщо в шляху є кирилиця або пробіли.
2. Нові матеріали з'являються після уроків: `git pull`.
3. Кожен проєкт (`M_L_Practice`, `M_L_Reference`) відкривайте у VS Code окремим вікном: File → Open Folder → папка з `platformio.ini`.
4. Експериментуйте в копії проєкту, щоб `git pull` не конфліктував з вашими змінами.

## Зміст

| Урок | Тема | Умова | Практика | Еталон |
|---|---|---|---|---|
| 1.2 | Світлодіоди, резистори, закон Ома | [Task](1.2/Task.md) | - | - |
| 1.3 | Знайомство з ESP32, Blink | [Task](1.3/Task.md) | - | [1_3_Reference](1.3/1_3_Reference/) |
| 1.4 | Кнопки, INPUT_PULLUP, BOOT | [Task](1.4/Task.md) | - | [1_4_Reference](1.4/1_4_Reference/) |
| 1.5 | Брязкіт контактів, переривання | [Task](1.5/Task.md) | - | - |
| 1.6 | АЦП і фоторезистор | [Task](1.6/Task.md) | [1_6_Practice](1.6/1_6_Practice/) | [1_6_Reference](1.6/1_6_Reference/) |
| 1.mini | Мініпроєкт: сутінковий вимикач | [Task](1.mini/Task.md) | - | [1_mini_Reference](1.mini/1_mini_Reference/) |
| 2.1 | Embedded C++ на ESP32 | [Task](2.1/Task.md) | [2_1_Practice](2.1/2_1_Practice/) | [2_1_Reference](2.1/2_1_Reference/) |
| 2.2 | Як підключити потужне навантаження: транзистор, MOSFET, реле | [Task](2.2/Task.md) | [2_2_Presentation](2.2/2_2_Presentation.html) | - |
| 2.3 | Superloop та незалежні задачі | [Task](2.3/Task.md) | [2_3_Practice](2.3/2_3_Practice/) | [2_3_Reference](2.3/2_3_Reference/) |
| 2.4 | Апаратні переривання та debounce | [Task](2.4/Task.md) | [2_4_Presentation](2.4/2_4_Presentation.html), [stm32/2_4](stm32/2_4/) | - |
| 2.5 | Таймери, лічильники та дільники | [Task](2.5/Task.md) | [2_5_Presentation](2.5/2_5_Presentation.html) | - |
| 2.6 | Транзисторні схеми навколо MCU | - | [2_6_Presentation](2.6/2_6_Presentation.html) | - |
| 2.mini | Мініпроєкт: поліцейська блималка на двох NE555 | - | [2_mini_Presentation](2.mini/2_mini_Presentation.html) | - |
| 6.1 | RTOS introduction | [Task](6.1/Task.md) | [6_1_Practice](6.1/6_1_Practice/) | [6_1_Reference](6.1/6_1_Reference/) |
| 6.2 | FreeRTOS: задачі та планувальник | [Task](6.2/Task.md) | [6_2_Practice](6.2/6_2_Practice/), [6_2_SystemView](6.2/6_2_SystemView/) | [6_2_Reference](6.2/6_2_Reference/) |
| 6.3 | FreeRTOS: черги | [Task](6.3/Task.md) | [6_3_Practice](6.3/6_3_Practice/), [6_3_Practice_Simple](6.3/6_3_Practice_Simple/) | [6_3_Reference](6.3/6_3_Reference/) |
| 6.4 | Кінцевий автомат: електронний сейф | [Task](6.4/Task.md) | [6_4_Practice](6.4/6_4_Practice/) | [6_4_Reference](6.4/6_4_Reference/) |
| 6.5 | Mutex, семафори, deadlock | [Task](6.5/Task.md) | [6_5_Practice](6.5/6_5_Practice/) | [6_5_Reference](6.5/6_5_Reference/) |
| 6.6 | Енергозбереження: light sleep і deep sleep | [Task](6.6/Task.md) | [6_6_Practice](6.6/6_6_Practice/) | - |
| 6.7 | Heap, динамічна памʼять і рефакторинг | [Task](6.7/Task.md) | [6_7_Practice](6.7/6_7_Practice/) | - |
| 6.mini | Мініпроєкт: шлюз біолабораторії | [Task](6.mini/Task.md), [додатковий варіант](6.mini/Extra_Task.md) | - | [6_mini_Reference](6.mini/6_mini_Reference/) |
| STM32 | Знайомство з STM32: CubeIDE, прошивка, UART | - | [stm32_entry](stm32/stm32_entry/) | - |
| STM32 | FreeRTOS на STM32: усі теми модуля 6 | - | [module6_freertos](stm32/module6_freertos/) | - |
