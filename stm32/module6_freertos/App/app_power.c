/*
 * app_power.c - енергозбереження (6.6).
 *
 * Два рівні:
 *
 * 1. Tickless idle + Sleep (configUSE_TICKLESS_IDLE = 1).
 *    Коли всі задачі заблоковані, Idle зупиняє SysTick на час до найближчої події і
 *    викликає PreSleepProcessing(). Ядро стоїть на WFI, периферія (UART, таймери) працює.
 *    Аналог автоматичного light sleep ESP-IDF (CONFIG_PM_ENABLE + tickless).
 *    CubeMX робить так, що порт FreeRTOS сам WFI НЕ виконує (обнуляє очікуваний час у
 *    configPRE_SLEEP_PROCESSING) - засинає саме наш PreSleepProcessing().
 *
 * 2. STOP + пробудження від RTC або кнопки (стан LOGGER).
 *    Зупиняються всі тактові сигнали 1,2 В домену, RAM і регістри зберігаються.
 *    Після пробудження МК працює від HSI 16 МГц - PLL треба запустити знову
 *    (SystemClock_Config). На ESP32 esp_light_sleep_start() відновлює тактування сам.
 *    Тік FreeRTOS під час STOP стоїть: «час ОС» не йде (на ESP32 light sleep його доганяє).
 *    Для реального часу тут є RTC.
 */
#include "app.h"

#include "main.h"

extern RTC_HandleTypeDef hrtc;
void SystemClock_Config(void); /* з main.c */

void app_power_init(void)
{
#ifdef DEBUG
    /* Без цього ST-Link втрачає зв'язок, щойно ядро засне: у Sleep вимикається HCLK,
     * у STOP - усе тактування. Ціна - вищий струм у сні, тому лише в Debug-збірці.
     * На ESP32-S3 USB-JTAG так само «відвалюється» в light/deep sleep. */
    HAL_DBGMCU_EnableDBGSleepMode();
    HAL_DBGMCU_EnableDBGStopMode();
#endif
}

/* ---------- Tickless idle: викликає Idle з вимкненими перериваннями (PRIMASK) ----------
 * WFI все одно прокидається від переривання, яке чекає; обробник виконається, коли
 * порт FreeRTOS знову ввімкне переривання після PostSleepProcessing(). */
void PreSleepProcessing(uint32_t ulExpectedIdleTime)
{
    (void)ulExpectedIdleTime;
    /* HAL-тік (TIM1) будив би ядро щомілісекунди і зводив би tickless нанівець */
    HAL_SuspendTick();
    HAL_PWR_EnterSLEEPMode(PWR_MAINREGULATOR_ON, PWR_SLEEPENTRY_WFI);
}

void PostSleepProcessing(uint32_t ulExpectedIdleTime)
{
    (void)ulExpectedIdleTime;
    HAL_ResumeTick();
}

/* ---------- STOP до пробудження ----------
 * Викликається з control_task. Повертається в ту саму точку з тим самим стеком. */
void app_power_stop_until_wakeup(uint32_t wake_period_s)
{
    /* 1. UART має дописати все: у STOP USART без тактування */
    app_log_flush();

    /* 2. RTC: ck_spre = 32768 / (127+1) / (255+1) = 1 Гц; лічильник рахує від N-1 до 0 */
    if (HAL_RTCEx_DeactivateWakeUpTimer(&hrtc) != HAL_OK) {
        app_fatal("rtc", "deactivate");
    }
    if (HAL_RTCEx_SetWakeUpTimer_IT(&hrtc, wake_period_s - 1U, RTC_WAKEUPCLOCK_CK_SPRE_16BITS) != HAL_OK) {
        app_fatal("rtc", "set wakeup");
    }

    /* 3. Зупинити планувальник (НЕ переривання: саме вони нас розбудять).
     *    Критична секція тут не годиться: BASEPRI маскує EXTI/RTC з пріоритетом 6,
     *    і WFI на них не прокинеться. */
    vTaskSuspendAll();
    HAL_SuspendTick();
    __HAL_PWR_CLEAR_FLAG(PWR_FLAG_WU);

    HAL_PWR_EnterSTOPMode(PWR_LOWPOWERREGULATOR_ON, PWR_STOPENTRY_WFI);

    /* 4. Прокинулись. ISR (RTC або EXTI) уже відпрацював на HSI 16 МГц і поклав подію в чергу. */
    SystemClock_Config();
    HAL_ResumeTick();
    (void)xTaskResumeAll();

    /* 5. Якщо розбудила кнопка - RTC ще тікає; вимикаємо, щоб не отримати «зайву» перевірку */
    if (HAL_RTCEx_DeactivateWakeUpTimer(&hrtc) != HAL_OK) {
        app_fatal("rtc", "deactivate");
    }
}

/* ---------- ISR RTC wakeup (EXTI line 22, пріоритет 6) ---------- */
void HAL_RTCEx_WakeUpTimerEventCallback(RTC_HandleTypeDef *rtc)
{
    (void)rtc;
    BaseType_t woken = pdFALSE;
    app_post_event_from_isr(EV_RTC_WAKE, &woken);
    portYIELD_FROM_ISR(woken);
}
