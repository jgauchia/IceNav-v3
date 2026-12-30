/**
 * @file deviceSettingsScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Device Settings Screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "deviceSettingsScr.hpp"
#include "logger.hpp"
#include "loggerConfig.hpp"
#include "display.hpp"

lv_obj_t *deviceSettingsScreen; /**< Device Settings Screen. */

static const uint16_t ROUTE_SPEED_VALUES[] = {130, 25, 5}; /**< Speed (km/h) per routing profile index: car, bike, pedestrian. */

#if defined(ENABLE_COMPASS) && defined(ENABLE_IMU)
extern Compass compass;

/**
 * @brief Accelerometer axis shown in the IMU Axes row.
 */
struct ImuAxis
{
    PKEYS key;           /**< Preference where its sign is saved. */
    const char *options; /**< Dropdown options. */
    int8_t signs[3];     /**< Sign of each option. */
    uint8_t count;       /**< Number of options. */
};

static const ImuAxis IMU_AXES[] =
{
    {PKEYS::KIMU_AXIS_X, "X -1\nX  0\nX +1", {-1, 0, 1}, 3},
    {PKEYS::KIMU_AXIS_Y, "Y -1\nY  0\nY +1", {-1, 0, 1}, 3},
    {PKEYS::KIMU_AXIS_Z, "Z -1\nZ +1", {-1, 1}, 2}
};

/**
 * @brief Saves the sign of an accelerometer axis. It is applied on the next restart.
 *
 * @param event Pointer to the LVGL event structure.
 */
static void imuAxisEvent(lv_event_t *event)
{
    lv_obj_t *obj = (lv_obj_t*)lv_event_get_target(event);
    const ImuAxis *axis = (const ImuAxis*)lv_event_get_user_data(event);
    int8_t sign = axis->signs[lv_dropdown_get_selected(obj)];
    // LVGL also sends the event when the same option is chosen again
    if (cfg.getInt(axis->key, compass.getImuAxisSign(axis - IMU_AXES)) == sign)
        return;
    cfg.saveInt(axis->key, sign);
}
#endif

/**
 * @brief Handles device settings events, updating configuration based on user selection.
 *
 * @param event Pointer to the LVGL event structure.
 */
static void deviceSettingsEvent(lv_event_t *event)
{
    lv_obj_t *obj = (lv_obj_t*)lv_event_get_target(event);
    char *option = (char *)lv_event_get_user_data(event);
    if (strcmp(option,"speed") == 0)
    {
        gpsBaud = lv_dropdown_get_selected(obj);
        saveGPSBaud(gpsBaud);
    }
    if (strcmp(option,"rate") == 0)
    {
        gpsUpdate = lv_dropdown_get_selected(obj);
        saveGPSUpdateRate(gpsUpdate);
    }
    if (strcmp(option, "routeprofile") == 0)
    {
        uint16_t idx = lv_dropdown_get_selected(obj);
        navSet.routeSpeed = ROUTE_SPEED_VALUES[idx];
        cfg.saveShort(PKEYS::KROUTE_SPEED, (int16_t)navSet.routeSpeed);
    }
    if (strcmp(option, "logprofile") == 0)
    {
        uint8_t idx = (uint8_t)lv_dropdown_get_selected(obj);
        gpxLogger.setProfile(idx);
        cfg.saveUInt(PKEYS::KLOG_PROFILE, (uint32_t)idx);
    }
    if (strcmp(option, "nmeadbg") == 0)
    {
        nmeaDebugTileEnabled = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KNMEA_DEBUG, nmeaDebugTileEnabled);
    }
    if (strcmp(option, "scrtimeout") == 0)
    {
        screenTimeout = SCREEN_TIMEOUT_MIN[lv_dropdown_get_selected(obj)];
        cfg.saveUInt(PKEYS::KSCR_TIMEOUT, screenTimeout);
    }
    if (strcmp(option, "back") == 0)
    {
        cfg.saveUInt(PKEYS::KDEF_BRIGT, defBright);
        bool needReboot = nmeaDebugTileEnabled != (nmeaDebugTile != nullptr);
        #if defined(ENABLE_COMPASS) && defined(ENABLE_IMU)
            for (uint8_t i = 0; i < 3; i++)
                if (cfg.getInt(IMU_AXES[i].key, compass.getImuAxisSign(i)) != compass.getImuAxisSign(i))
                    needReboot = true;
        #endif
        if (needReboot)
        {
            lv_obj_delete(deviceSettingsScreen);
            showRestartScr();
        }
        else
            lv_screen_load(settingsScreen);
    }
}

/**
 * @brief Brightness slider event callback, updates the display brightness.
 *
 * @param e Pointer to the LVGL event structure.
 */
static void brightnessEvent(lv_event_t *e)
{
    lv_obj_t *obj =(lv_obj_t*) lv_event_get_target(e);
    defBright =  lv_slider_get_value(obj);
    display().setBrightness(defBright);
}

/**
 * @brief Handles the upgrade firmware event, checks for firmware file and updates accordingly.
 *
 * @param event Pointer to the LVGL event structure.
 */
static void upgradeEvent(lv_event_t *event)
{
    createMsgUpgrade();
    lv_screen_load(msgUpgrade);
    if (!checkFileUpgrade())
        lv_label_set_text_static(msgUprgdText, LV_SYMBOL_WARNING " No Firmware found!");
    else
    {
        lv_label_set_text_static(msgUprgdText, LV_SYMBOL_WARNING " Firmware found!");
        lv_obj_remove_flag(btnMsgUpgrade,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(contMeter,LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Creates and configures the brightness value label 
 *
 * @param parent Menu page.
 * @param icon   Icon source, or NULL.
 * @param txt    Label text, or NULL.
 * @return Container with the icon and the label.
 */
static lv_obj_t *createBrightText(lv_obj_t *parent, const char *icon, const char *txt)
{
    lv_obj_t *obj = lv_menu_cont_create(parent);
    lv_obj_t *img = NULL;
    lv_obj_t *label = NULL;
    if (icon) 
    {
        img = lv_image_create(obj);
        lv_image_set_src(img, icon);
    }
    if (txt) 
    {
        label = lv_label_create(obj);
        lv_label_set_text(label, txt);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_set_flex_grow(label, 1);
    }
    if (icon && txt)
    {
        lv_obj_add_flag(img, LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
        lv_obj_swap(img, label);
    }
    return obj;
}

/**
 * @brief Creates a brightness slider with a label and icon, attaches an event callback, and returns the slider object.
 *
 * @param parent Parent LVGL object.
 * @param icon Icon to display next to the slider.
 * @param txt Text label for the slider.
 * @param min Minimum slider value.
 * @param max Maximum slider value.
 * @param val Starting slider value.
 * @param cb Event callback function.
 * @param filter Event code filter for the callback.
 * @return Pointer to the created LVGL slider object.
 */
static lv_obj_t *createBrightSlider(lv_obj_t *parent, const char *icon, const char *txt, int32_t min, int32_t max,
                               int32_t val, lv_event_cb_t cb, lv_event_code_t filter)
{
    lv_obj_t *obj = createBrightText(parent, icon, txt);
    lv_obj_t *slider = lv_slider_create(obj);
    lv_obj_set_width(slider,TFT_WIDTH - 80);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, val, LV_ANIM_OFF);
    if (cb != NULL) 
        lv_obj_add_event_cb(slider, cb, filter, NULL);
    if (icon == NULL) 
        lv_obj_add_flag(slider, LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
    return slider;
}

/**
 * @brief Creates the Device Settings screen 
 */
void createDeviceSettingsScr()
{
    // Device Settings Screen
    deviceSettingsScreen = lv_obj_create(NULL);
    deviceSettingsOptions = lv_list_create(deviceSettingsScreen);
    lv_obj_set_size(deviceSettingsOptions, TFT_WIDTH, TFT_HEIGHT - 60);
    lv_obj_t *label;
    lv_obj_t *list;
    lv_obj_t *btn;
    lv_obj_t *dropdown;
    // GPS Speed
    list = lv_list_add_button(deviceSettingsOptions, NULL, "GPS\nSpeed");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_OUT_LEFT_BOTTOM);
    dropdown = lv_dropdown_create(list);
    lv_dropdown_set_options(dropdown, "4800\n9600\n19200\n38400\nAUTO");
    lv_dropdown_set_selected(dropdown, gpsBaud);
    lv_obj_t* item = lv_dropdown_get_list(dropdown);
    lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(item, fontDropdown, 0);
    lv_obj_align_to(dropdown, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    lv_obj_set_width(dropdown,TFT_WIDTH / 3);
    lv_obj_add_event_cb(dropdown, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"speed");
    // GPS Update rate
    list = lv_list_add_button(deviceSettingsOptions, NULL, "GPS\nUpdate rate");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    dropdown = lv_dropdown_create(list);
    lv_dropdown_set_options(dropdown, "1 Hz\n2 Hz\n4 Hz\n5 Hz\n10 Hz");
    lv_dropdown_set_selected(dropdown, gpsUpdate);
    item = lv_dropdown_get_list(dropdown);
    lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(item, fontDropdown, 0);
    #ifndef AT6558D_GPS
        lv_obj_set_style_text_color(list, lv_palette_darken(LV_PALETTE_GREY, 2), 0);
        lv_obj_add_state(list, LV_STATE_DISABLED);
        lv_obj_set_style_text_color(dropdown, lv_palette_darken(LV_PALETTE_GREY, 2), 0);
        lv_obj_add_state(dropdown, LV_STATE_DISABLED);
    #endif
    lv_obj_set_width(dropdown,TFT_WIDTH / 3);
    lv_obj_align_to(dropdown, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(dropdown, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"rate");
    // Routing Profile
    list = lv_list_add_button(deviceSettingsOptions, NULL, "Routing\nProfile");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_OUT_LEFT_BOTTOM);
    dropdown = lv_dropdown_create(list);
    lv_dropdown_set_options(dropdown, "Car\nBike\nWalk");
    {
        uint16_t profileIdx = 0;
        if (navSet.routeSpeed <= 5)
            profileIdx = 2;
        else if (navSet.routeSpeed <= 25)
            profileIdx = 1;
        lv_dropdown_set_selected(dropdown, profileIdx);
    }
    item = lv_dropdown_get_list(dropdown);
    lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(item, fontDropdown, 0);
    lv_obj_align_to(dropdown, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    lv_obj_set_width(dropdown, TFT_WIDTH / 3);
    lv_obj_add_event_cb(dropdown, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"routeprofile");
    // Logger Profile
    if (storage.getSdLoaded())
    {
        list = lv_list_add_button(deviceSettingsOptions, NULL, "Logger\nProfile");
        lv_obj_set_style_text_font(list, fontOptions, 0);
        lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_align(list, LV_ALIGN_OUT_LEFT_BOTTOM);
        dropdown = lv_dropdown_create(list);
        lv_dropdown_set_options(dropdown, "Walk\nBike\nCar");
        lv_dropdown_set_selected(dropdown, gpxLogger.profileIndex());
        item = lv_dropdown_get_list(dropdown);
        lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
        lv_obj_set_style_text_font(item, fontDropdown, 0);
        lv_obj_align_to(dropdown, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
        lv_obj_set_width(dropdown, TFT_WIDTH / 3);
        lv_obj_add_event_cb(dropdown, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"logprofile");
    }
    // NMEA Debug Tile
    list = lv_list_add_button(deviceSettingsOptions, NULL, "NMEA Debug\nTile");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    lv_obj_t *nmeaDbgSwitch = lv_switch_create(list);
    if (nmeaDebugTileEnabled)
        lv_obj_add_state(nmeaDbgSwitch, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(nmeaDbgSwitch, LV_STATE_CHECKED);
    lv_obj_align_to(nmeaDbgSwitch, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(nmeaDbgSwitch, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"nmeadbg");
    // Upgrade button
    list = lv_list_add_button(deviceSettingsOptions, NULL, NULL);
    btn = lv_button_create(list);
    lv_obj_set_size(btn, TFT_WIDTH - 45, 40 * scale);
    label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, fontLarge, 0);
    lv_label_set_text_static(label, "Firmware Upgrade");
    lv_obj_center(label);
    lv_obj_add_event_cb(btn, upgradeEvent, LV_EVENT_CLICKED, NULL);
    // Screen Timeout
    #if defined(TOUCH_INPUT) || defined(POWER_SAVE)
        list = lv_list_add_button(deviceSettingsOptions, NULL, "Screen\nTimeout");
        lv_obj_set_style_text_font(list, fontOptions, 0);
        lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_align(list, LV_ALIGN_OUT_LEFT_BOTTOM);
        dropdown = lv_dropdown_create(list);
        lv_dropdown_set_options(dropdown, "Never\n1 min\n2 min\n5 min\n10 min");
        for (uint8_t i = 0; i < sizeof(SCREEN_TIMEOUT_MIN); i++)
            if (SCREEN_TIMEOUT_MIN[i] == screenTimeout)
                lv_dropdown_set_selected(dropdown, i);
        item = lv_dropdown_get_list(dropdown);
        lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
        lv_obj_set_style_text_font(item, fontDropdown, 0);
        lv_obj_align_to(dropdown, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
        lv_obj_set_width(dropdown, TFT_WIDTH / 3);
        lv_obj_add_event_cb(dropdown, deviceSettingsEvent, LV_EVENT_VALUE_CHANGED, (char*)"scrtimeout");
    #endif
    // Brightness Slider
    createBrightSlider(deviceSettingsOptions, LV_SYMBOL_SETTINGS, "Brightness", 5, 255, defBright, brightnessEvent, LV_EVENT_VALUE_CHANGED);
    // IMU Axes
    #if defined(ENABLE_COMPASS) && defined(ENABLE_IMU)
        list = lv_list_add_button(deviceSettingsOptions, NULL, "IMU\nAxes");
        lv_obj_set_style_text_font(list, fontOptions, 0);
        lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
        for (uint8_t i = 0; i < 3; i++)
        {
            const ImuAxis &axis = IMU_AXES[i];
            dropdown = lv_dropdown_create(list);
            lv_dropdown_set_options(dropdown, axis.options);
            lv_dropdown_set_symbol(dropdown, NULL);
            for (uint8_t j = 0; j < axis.count; j++)
                if (axis.signs[j] == compass.getImuAxisSign(i))
                    lv_dropdown_set_selected(dropdown, j);
            item = lv_dropdown_get_list(dropdown);
            lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
            lv_obj_set_style_text_font(item, fontDropdown, 0);
            lv_obj_set_width(dropdown, TFT_WIDTH * 3 / 16);
            lv_obj_set_style_pad_hor(dropdown, 6 * scale, 0);
            lv_obj_add_event_cb(dropdown, imuAxisEvent, LV_EVENT_VALUE_CHANGED, (void*)&axis);
        }
    #endif
    // Back button
    btn = lv_button_create(deviceSettingsScreen);
    lv_obj_set_size(btn, TFT_WIDTH - 30, 40 * scale);
    label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, fontLarge, 0);
    lv_label_set_text_static(label, "Back");
    lv_obj_center(label);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_add_event_cb(btn, deviceSettingsEvent, LV_EVENT_CLICKED, (char*)"back");
}
