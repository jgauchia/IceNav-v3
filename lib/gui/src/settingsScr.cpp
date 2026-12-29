/**
 * @file settingsScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Settings Screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "settingsScr.hpp"
#include "display.hpp"
#include "connectivity.hpp"

bool needReboot = false; /**< Flag to indicate if a system reboot is required */

#ifdef ENABLE_COMPASS
    extern Compass compass;
#endif

/**
 * @brief Back button event
 *
 * @details Handles the back button action
 *
 * @param event LVGL event pointer.
 */
static void back(lv_event_t *event)
{
    if (isSearchingSat)
        resumeSatSearch();
    else
        loadMainScreen();
}

#if defined(TOUCH_INPUT) && defined(TOUCH_RESISTIVE)
/**
 * @brief Touch Calibration
 *
 * @details Handles the touch calibration event.
 *
 * @param event LVGL event pointer.
 */
static void touchCalib(lv_event_t *event)
{
    repeatCalib = true;
    display().clear(0x0000);
    touchCalibrate();
    repeatCalib = false;
    isMainScreen = false;
    display().clear(0x0000);
    lv_screen_load(settingsScreen);
    lv_obj_invalidate(lv_screen_active());
}
#endif

/**
 * @brief Compass Calibration
 *
 * @details Handles the compass calibration event.
 *
 * @param event LVGL event pointer.
 */
#ifdef ENABLE_COMPASS
static void compassCalib(lv_event_t *event)
{
    display().clear(0x0000);
    connectivity().pause();
    compass.calibrate();
    connectivity().resume();
    display().clear(0x0000);
    isMainScreen = false;
    lv_screen_load(settingsScreen);
    lv_obj_invalidate(lv_screen_active());
}
#endif

/**
 * @brief Map Setting
 *
 * @details Rescans the SD card maps and loads the map settings screen.
 *
 * @param event LVGL event pointer.
 */
static void mapSettings(lv_event_t *event)
{
    refreshMapSettingsScr();
    lv_screen_load(mapSettingsScreen);
}

/**
 * @brief Device Settings
 *
 * @details Handles the device settings event by loading the device settings screen.
 *
 * @param event LVGL event pointer.
 */
static void deviceSettings(lv_event_t *event)
{
    lv_screen_load(deviceSettingsScreen);
}

/**
 * @brief Sensor Info
 *
 * @details Loads the sensor info screen.
 *
 * @param event LVGL event pointer.
 */
#if defined(BATT_ADC_UNIT) || defined(WAVESHARE_P4_35) || defined(BME280) || defined(DPS310) || defined(ENABLE_IMU) || defined(ENABLE_COMPASS)
static void sensorInfo(lv_event_t *event)
{
    lv_screen_load(sensorScreen);
}
#endif

/**
 * @brief Create Settings screen
 *
 * @details Creates the settings screen 
 */
void createSettingsScr()
{
    // Settings Screen
    settingsScreen = lv_obj_create(NULL);
    settingsButtons = lv_obj_create(settingsScreen);
    lv_obj_set_size(settingsButtons, TFT_WIDTH, TFT_HEIGHT);
    lv_obj_set_flex_align(settingsButtons, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(settingsButtons, 20, 0);
    lv_obj_set_flex_flow(settingsButtons, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(settingsButtons, &styleTransparent, LV_PART_MAIN);
    lv_obj_t *btnLabel;
    lv_obj_t *btn;
    #ifdef ENABLE_COMPASS
        // Compass Calibration
        btn = lv_button_create(settingsButtons);
        lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
        btnLabel = lv_label_create(btn);
        lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
        lv_label_set_text_static(btnLabel, "Compass Calibration");
        lv_obj_center(btnLabel);
        lv_obj_add_event_cb(btn, compassCalib, LV_EVENT_CLICKED, NULL);
    #endif
    #if defined(TOUCH_INPUT) && defined(TOUCH_RESISTIVE)
        // Touch Calibration
        btn = lv_button_create(settingsButtons);
        lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
        btnLabel = lv_label_create(btn);
        lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
        lv_label_set_text_static(btnLabel, "Touch Calibration");
        lv_obj_center(btnLabel);
        lv_obj_add_event_cb(btn, touchCalib, LV_EVENT_CLICKED, NULL);
    #endif
    // Map Settings
    btn = lv_button_create(settingsButtons);
    lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
    btnLabel = lv_label_create(btn);
    lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
    lv_label_set_text_static(btnLabel, "Map Settings");
    lv_obj_center(btnLabel);
    lv_obj_add_event_cb(btn, mapSettings, LV_EVENT_CLICKED, NULL);
    // Device Settings
    btn = lv_button_create(settingsButtons);
    lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
    btnLabel = lv_label_create(btn);
    lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
    lv_label_set_text_static(btnLabel, "Device Settings");
    lv_obj_center(btnLabel);
    lv_obj_add_event_cb(btn, deviceSettings, LV_EVENT_CLICKED, NULL);
    #if defined(BATT_ADC_UNIT) || defined(WAVESHARE_P4_35) || defined(BME280) || defined(DPS310) || defined(ENABLE_IMU) || defined(ENABLE_COMPASS)
    // Sensor Info
    btn = lv_button_create(settingsButtons);
    lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
    btnLabel = lv_label_create(btn);
    lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
    lv_label_set_text_static(btnLabel, "Sensor Info");
    lv_obj_center(btnLabel);
    lv_obj_add_event_cb(btn, sensorInfo, LV_EVENT_CLICKED, NULL);
    #endif
    // Back button
    btn = lv_button_create(settingsButtons);
    lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
    btnLabel = lv_label_create(btn);
    lv_obj_set_style_text_font(btnLabel, fontLarge, 0);
    lv_label_set_text_static(btnLabel, "Back");
    lv_obj_center(btnLabel);
    lv_obj_add_event_cb(btn, back, LV_EVENT_CLICKED, NULL);
}
