/**
 * @file main.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  ICENAV - ESP32 GPS Navigator main code
 * @version 0.4.0
 * @date 2026-12
 */

#include <Arduino.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <driver/gpio.h>

#include "hal.hpp"
#include "gps.hpp"
#include "storage.hpp"
#include "tft.hpp"
#include "connectivity.hpp"
#include "fileServer.hpp"
#include "battery.hpp"
#include "navContext.hpp"
#include "maps.hpp"
#include "diag.hpp"
#include "lvglSubjects.hpp"
#ifdef WAVESHARE_P4_35
    #include "axp2101.hpp"
    extern Axp2101 axp2101;
#endif
#ifdef BME280
    #include "bme.hpp"
    extern BME280_Driver bme;
#endif
#ifdef DPS310
    #include "dps310.hpp"
    extern DPS310_Driver dps310;
#endif
#if defined(COMPASS_AUTO) || defined(IMU_MPU9250)
    #include "compass.hpp"
    extern Compass compass;
#endif
#ifdef MPU6050
    #include "imu.hpp"
    extern MPU6050_Driver mpu;
#endif

extern Storage storage;
extern Battery battery;
extern Maps mapView;

#include "timezone.c"
#include "settings.hpp"
#include "lvglSetup.hpp"
#include "mainScr.hpp"
#include "gpxScr.hpp"
#include "tasks.hpp"

/**
 * @brief Initialize the ESP32 GPS Navigator system
 */
void setup()
{
    #if defined(CONFIG_IDF_TARGET_ESP32P4) && !defined(WAVESHARE_P4_35)
        // Power-off wakeup: re-sleep until the power button is pressed.
        if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER)
        {
            gpio_set_direction((gpio_num_t)BOARD_BOOT_PIN, GPIO_MODE_INPUT);
            gpio_set_pull_mode((gpio_num_t)BOARD_BOOT_PIN, GPIO_PULLUP_ONLY);
            if (gpio_get_level((gpio_num_t)BOARD_BOOT_PIN) != 0)
            {
                esp_sleep_enable_timer_wakeup(POWEROFF_POLL_US);
                esp_deep_sleep_start();
            }
        }
    #endif

    gpsMutex          = xSemaphoreCreateMutex();
    navCtx.routeMutex = xSemaphoreCreateMutex();
    sensorMutex       = xSemaphoreCreateMutex();
    lutInit = initTrigLUT();
    initHAL();
    bool sdOk     = (storage.initSD()     == ESP_OK);
    bool spiffsOk = (storage.initSPIFFS() == ESP_OK);
    if (!sdOk)
        ESP_LOGE("main", "SD card init failed — map data unavailable");
    if (!spiffsOk)
        ESP_LOGE("main", "SPIFFS init failed — assets unavailable");
    diagBootReport();
    battery.initADC();
    initTFT();
    #ifdef WAVESHARE_P4_35
        // AXP2101 shares the touch I2C bus, already brought up by initTFT()
        // (LovyanGFX owns the port; see i2c_espidf's P4 guard).
        axp2101.begin(I2C_PORT);
    #endif
    #if defined(BME280) && defined(TOUCH_CAPACITIVE)
        // BME280 shares the same LovyanGFX-owned I2C bus as the touch
        // controller (and, on WAVESHARE_P4_35, the AXP2101 PMIC).
        bme.beginShared(I2C_PORT);
    #endif
    #if defined(DPS310) && defined(TOUCH_CAPACITIVE)
        // DPS310 shares the same LovyanGFX-owned I2C bus as the touch
        // controller; same pattern as the BME280 above.
        dps310.beginShared(I2C_PORT);
    #endif
    #if defined(COMPASS_AUTO) && defined(TOUCH_CAPACITIVE)
        // Compass shares the same LovyanGFX-owned I2C bus; chip (QMC5883L
        // or HMC5883L) is auto-detected at runtime.
        compass.initShared(I2C_PORT);
    #elif defined(IMU_MPU9250) && defined(TOUCH_CAPACITIVE)
        // Compass (MPU9250/AK8963) shares the same LovyanGFX-owned I2C bus.
        compass.init();
        vTaskDelay(pdMS_TO_TICKS(50));
    #endif
    #if defined(MPU6050) && defined(TOUCH_CAPACITIVE)
        // IMU shares the same LovyanGFX-owned I2C bus.
        mpu.beginShared(I2C_PORT);
    #endif
    createGpxFolders();
    loadPreferences();
    mapView.initMap(tft.width(), tft.height() - statusBarHeight);
    gps.init();
    initLVGL();
    #if CONFIG_IDF_TARGET_ESP32P4
        // Warm up the LVGL flush/DMA path with a throwaway refresh before the
        // splash screen. Without this, the first real lv_refr_now (inside
        // lv_screen_load_anim) hangs forever in Bus_SPI::wait() — the SPI_USR
        // busy-wait never clears because the panel's DMA/flush state was never
        // armed by a prior transfer. Only reproduces with the SD card mounted.
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(display_drv);
    #endif
    if (!sdOk)
    {
        showMsg(LV_SYMBOL_WARNING, "SD card not found\nMap data unavailable");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    if (mapView.hasOldFormat())
    {
        showMsg(LV_SYMBOL_WARNING, "Old map format\nPlease generate the map again");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    gps.gpsData.latitude = gps.getLat();
    gps.gpsData.longitude = gps.getLon();
    gps.publishSnapshot();
    restoreDestination();
    initGpsTask();
    initSensorTask();
    initGuiTask();
    initNavTask();
    connectivity().setPins();
    #ifndef DISABLE_CLI
        initCLI();
        initCLITask();
    #endif
    // Every task exists now, so the DIAG.log stack watermarks are real readings
    // instead of the -1 the boot snapshot reports for tasks that are not created yet.
    diagLogSnapshot("mem snapshot after task init");
    connectivity().begin();
    if (connectivity().isConnected() && enableWeb)
        fileServer().start();
    vTaskSuspend(guiTaskHandle);
    splashScreen();
    if (isGpsFixed)
    {
        isSearchingSat = false;
        loadMainScreen();
    }
    else
        resumeSatSearch();
    vTaskResume(guiTaskHandle);
    forceMapRedraw();
}

/**
 * @brief Ends the Arduino task once setup() is done, to give its stack back.
 */
void loop()
{
    vTaskDelete(NULL);
}
