/**
 * @file powerP4.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief ESP32-P4 power management implementation
 * @version 0.4.0
 * @date 2026-12
 */

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4

#include "power.hpp"

#include "i2c_espidf.hpp"
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_sleep.h>
#include "tft.hpp"
#include "display.hpp"
#include "storage.hpp"
#include "../../../../include/hal.hpp"
#include "lvgl.h"
#include "globalGuiDef.h"
#include "taskControl.hpp"
#include <time.h>

#ifdef WAVESHARE_P4_35
    #include "axp2101.hpp"
    extern Axp2101 axp2101;
#endif

void closeMsg();

extern Storage storage;

static const char *TAG = "POWER";

RTC_DATA_ATTR time_t rtcSavedTime = 0;
RTC_DATA_ATTR bool   rtcTimeValid = false;

/**
 * @brief Reads the boot button level, honoring INVERT_BOOT_PIN.
 *
 * @return 0 when pressed.
 */
static inline uint8_t getBootPin()
{
    #ifdef INVERT_BOOT_PIN
        return !gpio_get_level((gpio_num_t)BOARD_BOOT_PIN);
    #else
        return gpio_get_level((gpio_num_t)BOARD_BOOT_PIN);
    #endif
}

/**
 * @class PowerP4
 * @brief Layer-0 power implementation for ESP32-P4 boards.
 *
 * @details Light sleep wakes on PWR_KEY via timer-based polling (see
 *          powerLightSleep()). Deep sleep wakeup and radio (ESP-Hosted C6)
 *          teardown are completed in the PMIC/battery phase, together with the
 *          AXP2101 driver; on the P4 the radio lives in the C6 co-processor, so
 *          no local esp_wifi/esp_bt teardown applies here.
 */
class PowerP4 : public IPower
{
public:
    /**
     * @brief Enters light sleep and restores the display and tasks on wake.
     */
    void suspend() override
    {
        int brightness = tft.getBrightness();
        closeMsg();
        lv_refr_now(display_drv);

        suspendAllTasks();

        display().sleepOff();

        powerLightSleep();

        display().sleepOn(0);
        // The resumed panel created fresh frame buffers; re-bind them before the repaints.
        lvglRestoreDrawBuffers();
        #ifdef PANEL_BUS_DSI
            // The bridge alternates the two panel framebuffers, so both need the frame.
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(display_drv);
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(display_drv);
        #endif
        display().setBrightness(brightness);

        resumeAllTasks();
        // Wait for button release after wake (getBootPin returns 0 = pressed)
        while (getBootPin() == 0)
            vTaskDelay(pdMS_TO_TICKS(5));
        ESP_LOGV(TAG, "Exited sleep mode");
    }

    /**
     * @brief Powers off the peripherals and enters deep sleep.
     */
    void shutdown() override
    {
        powerOffPeripherals();
        powerDeepSleep();
    }

private:
    /**
     * @brief Deep Sleep Mode.
     *
     * @details Saves RTC time, then powers off. On WAVESHARE_P4_35 this
     *          delegates the real power-off to the AXP2101 PMIC (soft
     *          PWROFF, REG10H bit0): all rails except RTCLDO drop, including
     *          ESP_EN, so the ESP32-P4 loses power entirely and this call
     *          does not return. Power-on afterwards is handled autonomously
     *          by the PMIC when PWRON (the physical button, wired directly
     *          to the PMIC) is pressed — no ESP32-P4 wakeup source is
     *          involved, consistent with PWR_KEY (GPIO49) being outside the
     *          P4 RTC/LP GPIO range. On P4 boards without this PMIC, the
     *          RTC timer wakes the chip periodically and setup() re-sleeps
     *          it until the power button is pressed.
     */
    void powerDeepSleep()
    {
        esp_deep_sleep_disable_rom_logging();
        vTaskDelay(pdMS_TO_TICKS(10));

        rtcSavedTime = time(NULL);
        rtcTimeValid = (rtcSavedTime > 0);

#ifdef WAVESHARE_P4_35
        axp2101.softPowerOff();
#else
        // Wake periodically so setup() can poll the power button.
        esp_sleep_enable_timer_wakeup(POWEROFF_POLL_US);
        esp_deep_sleep_start();
#endif
    }

    static constexpr uint64_t pollIntervalUs = 100000;

    /**
     * @brief Light Sleep Mode.
     *
     * @details PWR_KEY (GPIO49) is outside the P4 RTC/LP GPIO range (0-15) and
     *          cannot be used as an esp_sleep wakeup source on this chip, unlike
     *          the S3 boot pin. The CPU is instead woken periodically by a timer
     *          and polls the button between naps, exiting as soon as it reads
     *          pressed (getBootPin returns 0 = pressed).
     */
    void powerLightSleep()
    {
        do
        {
            esp_sleep_enable_timer_wakeup(pollIntervalUs);
            esp_light_sleep_start();
        } while (getBootPin() != 0);
    }

    /**
     * @brief Powers off peripheral devices to reduce power consumption.
     *
     * @details Turns off the TFT display, clears the screen and ends I2C. The SD
     *          card is unmounted; on the P4 it is driven over SDMMC (added in a
     *          later phase), so no SPI bus is freed here.
     */
    void powerOffPeripherals()
    {
        tftOff();
        tft.fillScreen(TFT_BLACK);
        storage.deinitSD();
        i2c.end();
    }
};

/**
 * @brief Provides the P4 power implementation as the Layer-1 .
 *
 * @return The P4 power implementation.
 */
IPower &power()
{
    static PowerP4 instance;
    return instance;
}

#endif // CONFIG_IDF_TARGET_ESP32P4
