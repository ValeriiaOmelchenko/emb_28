# SystemView для своїх FreeRTOS-проєктів на Linux (ESP32-S3, PlatformIO)

Це та сама інструкція, що й `SystemView_для_студентів.md`, але для Linux (перевірено на Ubuntu 26.04, x86_64). Відрізняється тільки крок 1 (підготовка комп'ютера) і частина типових помилок. Налаштування проєкту, запис і читання таймлайну такі самі, як на Windows.

SEGGER SystemView показує роботу FreeRTOS на часовій шкалі: яка задача зараз виконується і на якому ядрі, хто кого витіснив, хто чекає, скільки триває переривання.

Це бонус, а не обов'язкова частина домашки. Для здачі достатньо логів у консолі.

Аналогія: лог у консолі - це записки кухаря «зробив салат», «зробив суп». SystemView - відео з камери над кухнею: видно, хто кого відштовхнув від плити і хто так і не дочекався своєї черги.

## Що потрібно

- ESP32-S3-DevKitC-1 і кабель у порт USB (не UART). Через цей порт працюють і прошивка, і монітор, і трасування.
- Проєкт на ESP-IDF у PlatformIO (`framework = espidf`). З фреймворком Arduino ця інструкція не працює.
- J-Link не потрібен: дані йдуть через вбудований у ESP32-S3 USB-JTAG.
- Права `sudo` на комп'ютері (для встановлення пакетів і правил udev).

## Крок 1. Підготовка комп'ютера (один раз, зробіть до заняття)

### 1.1. PlatformIO

На Ubuntu/Debian PlatformIO не встановиться без модуля `venv` для Python. Поставте його до встановлення розширення:

```bash
sudo apt install python3-venv
```

Далі у VS Code: Extensions, знайти `PlatformIO IDE`, Install. Або з терміналу:

```bash
code --install-extension platformio.platformio-ide
```

Після встановлення перезапустіть VS Code і дочекайтеся, поки PlatformIO допише встановлення ядра (повідомлення внизу праворуч).

Щоб команда `pio` працювала у звичайному терміналі, а не тільки в терміналі PlatformIO:

```bash
mkdir -p ~/.local/bin
ln -s ~/.platformio/penv/bin/pio ~/.local/bin/pio
```

Після цього відкрийте новий термінал і перевірте: `pio --version`.

### 1.2. SystemView

1. Завантажте SystemView 3.60 або новіший: https://www.segger.com/downloads/systemview/ (рядок «SystemView for Linux, DEB installer, 64-bit»). Для навчання він безкоштовний. Старіші версії не вміють відкривати запис з обох ядер в одному файлі.
2. Встановіть (назва файлу - ваша):
   ```bash
   sudo apt install ~/Downloads/SystemView_Linux_V410b_x86_64.deb
   ```
3. Програма встановлюється в `/opt/SEGGER/SystemView_V<версія>/` (наприклад, `/opt/SEGGER/SystemView_V410b/`). Запуск - з меню програм або командою `systemview`.

Для Fedora та інших дистрибутивів на тій самій сторінці є RPM і TGZ.

### 1.3. Опис подій ESP-IDF

ESP-IDF нумерує події FreeRTOS не так, як стандартний FreeRTOS. Без цього кроку частина подій на шкалі буде без назв.

Файл з'являється після першої збірки будь-якого ESP-IDF проєкту в PlatformIO (тоді PlatformIO завантажує `framework-espidf`). Тому спершу зберіть проєкт `6_2_SystemView` (`pio run`), а потім:

```bash
SV=/opt/SEGGER/SystemView_V410b/Description
sudo mv "$SV/SYSVIEW_FreeRTOS.txt" "$SV/SYSVIEW_FreeRTOS.txt.orig"
sudo cp ~/.platformio/packages/framework-espidf/tools/esp_app_trace/SYSVIEW_FreeRTOS.txt "$SV/"
```

Версію в шляху `SystemView_V410b` замініть на свою.

### 1.4. OpenOCD

OpenOCD - програма, яка читає дані з плати через JTAG. Потрібна саме версія `v0.12.0-esp32-20251215`, яку рекомендує ESP-IDF 5.5. Ту, що ставить сам PlatformIO (2022 року), не використовуйте: SystemView не відкриє її запис (помилка 140).

```bash
OCD=~/.espressif/tools/openocd-esp32/v0.12.0-esp32-20251215
mkdir -p "$OCD"
wget -P ~/Downloads https://github.com/espressif/openocd-esp32/releases/download/v0.12.0-esp32-20251215/openocd-esp32-linux-amd64-0.12.0-esp32-20251215.tar.gz
tar -xzf ~/Downloads/openocd-esp32-linux-amd64-0.12.0-esp32-20251215.tar.gz -C "$OCD"
"$OCD/openocd-esp32/bin/openocd" --version
```

Остання команда має вивести `Open On-Chip Debugger v0.12.0-esp32-20251215`. Якщо пише `error while loading shared libraries: libusb-1.0.so.0`, поставте `sudo apt install libusb-1.0-0`.

Шлях збігається з `custom_sysview_openocd` у `platformio.ini` (`~/.espressif/...`), тож у проєкті нічого міняти не треба. Скрипт `sysview_target.py` сам бере `bin/openocd` замість `bin/openocd.exe`.

Для Raspberry Pi та інших ARM-комп'ютерів на сторінці релізу є архів `linux-arm64`.

### 1.5. Доступ до USB-JTAG (замість Zadig)

На Linux драйвер ставити не треба, але звичайний користувач за замовчуванням не має доступу до USB-пристроїв. Доступ дають правила udev і групи.

1. Правила для USB-JTAG ESP32 (лежать в архіві OpenOCD) і для плат PlatformIO:
   ```bash
   OCD=~/.espressif/tools/openocd-esp32/v0.12.0-esp32-20251215
   sudo cp "$OCD/openocd-esp32/share/openocd/contrib/60-openocd.rules" /etc/udev/rules.d/
   curl -fsSL https://raw.githubusercontent.com/platformio/platformio-core/develop/platformio/assets/system/99-platformio-udev.rules | sudo tee /etc/udev/rules.d/99-platformio-udev.rules > /dev/null
   sudo udevadm control --reload-rules && sudo udevadm trigger
   ```
   Правила PlatformIO, крім доступу, кажуть ModemManager не чіпати порт плати. Без них ModemManager у перші секунди після підключення займає `/dev/ttyACM0`, і прошивка падає з `port is busy`.
2. Додайте себе в групи `dialout` (COM-порт) і `plugdev` (USB):
   ```bash
   sudo usermod -aG dialout,plugdev $USER
   ```
3. Вийдіть із системи і зайдіть знову (або перезавантажтеся): нові групи діють тільки після повторного входу. Перевірка: `groups` має показати `dialout` і `plugdev`.
4. Перепідключіть плату і перевірте:
   ```bash
   lsusb | grep 303a
   ```
   Має бути рядок `303a:1001 Espressif USB JTAG/serial debug unit`. Порт для прошивки і монітора - `/dev/ttyACM0`.

## Крок 2. Налаштування проєкту

Цей крок однаковий для Windows і Linux.

### 2.1. Увімкнути SystemView у конфігурації

Варіант А, через menuconfig:

```
pio run -t menuconfig
```

Керування: стрілки - рух, Enter - зайти в меню, пробіл - увімкнути, Esc - назад, S - зберегти, Q - вийти.

У `Component config → Application Level Tracing`:

1. `Data Destination 1` → `JTAG`. Поки цього не зроблено, підменю SystemView не видно.
2. `FreeRTOS SystemView Tracing` → `[*] SystemView Tracing Enable`
3. Там же `Timer to use as timestamp source` → `esp_timer high resolution timer`

Решту не змінюйте: події задач, переривань і idle увімкнені за замовчуванням.

Варіант Б, через файл `sdkconfig.defaults` у корені проєкту:

```
CONFIG_APPTRACE_DEST_JTAG=y
CONFIG_APPTRACE_SV_ENABLE=y
CONFIG_APPTRACE_SV_TS_SOURCE_ESP_TIMER=y
```

Якщо проєкт уже збирався раніше, видаліть файл `sdkconfig.<назва середовища>` (наприклад, `sdkconfig.esp32-s3-devkitc-1`). Інакше PlatformIO не підхопить нові налаштування: `sdkconfig.defaults` він читає лише тоді, коли `sdkconfig` ще не існує.

Після зміни конфігурації збірка буде повна, це 2-3 хвилини.

### 2.2. Скрипт запису

1. Скопіюйте `sysview_target.py` з проєкту `6_2_SystemView` у корінь свого проєкту (поруч із `platformio.ini`).
2. Додайте в `platformio.ini` у своє середовище `[env:...]`:
   ```ini
   extra_scripts = sysview_target.py
   custom_sysview_seconds = 10
   custom_sysview_openocd = ~/.espressif/tools/openocd-esp32/v0.12.0-esp32-20251215/openocd-esp32
   ```

### 2.3. Код

Обов'язково змінювати нічого не треба. Задачі, перемикання між ними, переривання і блокування SystemView бачить сам.

Одна порада: давайте задачам зрозумілі імена (другий аргумент `xTaskCreate` / `xTaskCreatePinnedToCore`). SystemView показує саме їх, і на шкалі `"Sensor"` читається набагато легше, ніж `"task1"`.

### 2.4. Маркери (за бажанням)

Маркер виділяє на шкалі окрему ділянку коду, наприклад «читання датчика» всередині задачі:

```c
#if CONFIG_APPTRACE_SV_ENABLE
#include "SEGGER_SYSVIEW.h"
#define SV_MARK_START(id) SEGGER_SYSVIEW_MarkStart(id)
#define SV_MARK_STOP(id)  SEGGER_SYSVIEW_MarkStop(id)
#else
#define SV_MARK_START(id) ((void)(id))
#define SV_MARK_STOP(id)  ((void)(id))
#endif

#define MARK_SENSOR_READ 1U

/* у задачі */
SV_MARK_START(MARK_SENSOR_READ);
read_sensor();
SV_MARK_STOP(MARK_SENSOR_READ);
```

Обгортка `#if` потрібна, щоб код збирався і з вимкненим SystemView: тоді маркери просто зникають, і прибирати їх перед здачею не треба.

У `src/CMakeLists.txt` додайте `app_trace`:

```cmake
idf_component_register(SRCS ${app_sources}
                       PRIV_REQUIRES app_trace)
```

## Крок 3. Запис

```bash
pio run -t upload
pio run -t sysview
```

Або в панелі PlatformIO у VS Code: Project Tasks > (ваше середовище) > Custom > SystemView trace.

Скрипт скидає плату, записує 10 секунд роботи з обох ядер і зберігає `trace.SVDat` у корені проєкту. Запис починається зі старту прошивки, тому на шкалі видно, як `app_main` створює задачі.

Відкрийте файл у SystemView: File > Load Data > `trace.SVDat`. Або одразу з терміналу: `systemview trace.SVDat`.

Перед наступним записом закрийте файл у SystemView, інакше запис може не вдатися.

Монітор (`pio device monitor`) можна тримати відкритим паралельно.

## Крок 4. Як читати запис

Цей крок однаковий для Windows і Linux. Якщо якогось вікна не видно, увімкніть його через меню View.

### Яка задача на якому ядрі

- Задачі, створені через `xTaskCreatePinnedToCore`, працюють на ядрі з останнього аргументу (0 або 1).
- Задачі простою мають номер ядра в назві: `IDLE0`, `IDLE1`. Так само системні `ipc0`, `ipc1`.
- Задача `main` виконує `app_main` і завершується після його виходу (подія Task Terminate на початку запису).

### Contexts (таблиця задач і переривань)

Для кожної задачі: пріоритет, скільки разів активувалась, скільки часу виконувалась, відсоток CPU.

Activations - це скільки разів задача прокинулась, тобто перейшла з Blocked у Ready. Задача, яка засинає у `vTaskDelay` / `vTaskDelayUntil` або чекає на черзі, має багато активацій. Задача, яка ніколи не блокується, має одну активацію за весь запис: її створили, і вона так і лишається Ready. Коли таку задачу витісняє пріоритетніша, вона не засинає, а стоїть у Ready і чекає. Одна активація при великому відсотку CPU - ознака того, що задача ніколи не віддає процесор і може голодувати решту задач на своєму ядрі.

Якщо `IDLE0` або `IDLE1` має близько 0% CPU, задача простою на цьому ядрі не отримує часу, і через ~5 с task watchdog напише в лог `IDLE1 did not reset the watchdog`.

### Timeline (часова шкала)

Кожна задача і кожне переривання має свій рядок, смуга означає, що контекст зараз виконується. Колесом миші змінюйте масштаб.

Що шукати:
- Витіснення (preemption): довга смуга низькопріоритетної задачі, яку перериває коротка смуга пріоритетнішої.
- SysTick: тонкі риски кожні 10 мс на обох ядрах, це тік планувальника 100 Гц (`CONFIG_FREERTOS_HZ=100`). Звідси і точність `vTaskDelay`: менше одного тіку (10 мс) задача заснути не може.
- Маркери: ділянки між `SV_MARK_START` і `SV_MARK_STOP`. Їхню тривалість можна виміряти прямо на шкалі.

### Events List (список подій)

Усі події по порядку: Task Run, Task Stop, Task Ready, ISR Enter/Exit, Task Create, маркери. Якщо клацнути подію в списку, Timeline перейде на неї. Біля Task Stop видно, чим задача заблокувалась (`vTaskDelay`, `vTaskDelayUntil`, `xQueueReceive`...).

### CPU Load

Завантаження кожного ядра за часом.

### Terminal

Тут буде порожньо, і це нормально. `ESP_LOGI` пише в UART, а не в SystemView. У Terminal потрапляє тільки те, що виводиться через `SEGGER_SYSVIEW_Print`.

## Вправи

1. Знайдіть на Timeline момент, коли пріоритетніша задача витісняє менш пріоритетну. Що саме її будить? Подивіться, яке переривання стоїть прямо перед витісненням.
2. Виміряйте відстань між двома запусками задачі з `vTaskDelayUntil`. Замініть його на `vTaskDelay` з тим самим числом і порівняйте. `vTaskDelay` відраховує час від моменту виклику, а не від попереднього пробудження, тому період збільшується на час роботи задачі, округлений до тіків. Якщо робота коротша за тік (10 мс), різниці може не бути. Збільште роботу до 15 мс і порівняйте ще раз.
3. Знайдіть у своїй домашці задачу з однією активацією (або переконайтесь, що такої немає). Якщо є, додайте в неї блокування (`vTaskDelay`, чекання на черзі) і подивіться, як змінилися `IDLE` і Activations.

## Типові помилки

| Що бачимо | Причина | Що робити |
|---|---|---|
| `pio: command not found` | `pio` не в PATH | Відкрити термінал PlatformIO (PlatformIO: New Terminal) або зробити посилання в `~/.local/bin` (крок 1.1) |
| PlatformIO не встановлюється, у лозі `ensurepip is not available` | Немає `python3-venv` | `sudo apt install python3-venv`, перезапустити VS Code (крок 1.1) |
| `LIBUSB_ERROR_ACCESS`, `could not find or open device` | Немає правил udev або ще не діють нові групи | Крок 1.5, вийти й зайти в систему, перепідключити кабель. Підказку скрипта про WinUSB на Linux ігноруйте, вона для Windows |
| `Permission denied: '/dev/ttyACM0'` | Користувач не в групі `dialout` | Крок 1.5, пункти 2-3 |
| `port is busy` одразу після підключення плати | ModemManager перевіряє новий порт | Правила PlatformIO з кроку 1.5 або зачекати 10 с і повторити |
| `error while loading shared libraries: libusb-1.0.so.0` | Немає libusb | `sudo apt install libusb-1.0-0` |
| `OpenOCD not found: ...` | OpenOCD не розпаковано або інший шлях | Крок 1.4 або виправити `custom_sysview_openocd` |
| SystemView: помилка 140 при відкритті | Запис зроблено старим OpenOCD 2022 року | Крок 1.4, записати заново |
| `SEGGER: Unsupported predef event 0` | Той самий старий OpenOCD | Крок 1.4 |
| `sysview: Invalid init seq`, файл 0 байт | Залишки попередньої сесії в буфері плати | Запустити запис ще раз; якщо повторюється - перепідключити кабель |
| `esp_usb_jtag: IN buffer overflow` | USB-JTAG у збійному стані після попередньої сесії | Запустити ще раз або перепідключити кабель |
| `Cannot overwrite ... close it in SystemView first` | Файл не вдалося видалити перед записом | Закрити файл у SystemView і повторити |
| У menuconfig немає варіанту JTAG | Увімкнено Power Management (`CONFIG_PM_ENABLE`) | Вимкнути PM. У проєктах з light sleep (урок 6.6) SystemView через JTAG не працює |
| Частина подій на шкалі без назв | Не замінено `SYSVIEW_FreeRTOS.txt` | Крок 1.3 |

## Що варто пам'ятати

- Трасування теж споживає процесорний час: кожна подія займає CPU і канал JTAG. Таймінги під трасуванням трохи відрізняються від звичайної роботи, тож для точних вимірів воно не еталон.
- Безкоштовна версія SystemView обмежує кількість подій у записі, тож записуйте коротко: 5-10 с.

## Джерела

- ESP-IDF: System Behavior Analysis with SEGGER SystemView - https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-guides/tracing/sysview.html
- ESP-IDF v5.5: Application Level Tracing - https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-guides/app_trace.html
- ESP-IDF: налаштування JTAG на Linux (правила udev) - https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-guides/jtag-debugging/configure-builtin-jtag.html
- PlatformIO: правила udev для Linux - https://docs.platformio.org/en/latest/core/installation/udev-rules.html
- Приклад ESP-IDF: `examples/system/sysview_tracing`
- OpenOCD для ESP32, релізи: https://github.com/espressif/openocd-esp32/releases
- SEGGER SystemView User Guide (UM08027), лежить у папці SystemView: `/opt/SEGGER/SystemView_V<версія>/Doc/UM08027_SystemView.pdf`
