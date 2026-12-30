/**
 * @file gpxDetailScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - GPX Tag detail Screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "gpxDetailScr.hpp"
#include "display.hpp"
#include <esp_log.h>

static const char *TAG = "GPXDETAIL";

extern Maps mapView;
extern Gps gps;
extern wayPoint loadWpt;
extern wayPoint addWpt;
char gpxFileFolder[128] = "";
int gpxRepeat = 0;

lv_obj_t *gpxDetailScreen;  /**< Waypoint detail screen */
lv_obj_t *gpxTag;
lv_obj_t *gpxTagValue;
lv_obj_t *labelLat;
lv_obj_t *labelLatValue;
lv_obj_t *labelLon;
lv_obj_t *labelLonValue;
static bool isScreenRotated = false;

/**
 * @brief Restores the portrait orientation if the screen was rotated.
 */
static void restoreRotation()
{
#ifdef PANEL_BUS_DSI
    if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_90)
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_0);
#else
    if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_270)
    {
        display().setRotation(0);
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_0);
    }
    isScreenRotated = false;
#endif
}

/**
 * @brief Leaves the GPX detail screen and goes back to the main screen.
 */
static void returnToMain()
{
    isMainScreen = true;
    mapView.redrawMap = true;
    gpxAction = WPT_NONE;
    lv_refr_now(display_drv);
    loadMainScreen();
}

/**
 * @brief Adds or renames the GPX tag with the typed name and returns to the main screen.
 */
static void saveGpxName()
{
    createWptFile();
    GPXParser gpx;
    switch (gpxAction)
    {
        case WPT_ADD:
        case WPT_MARK:
            addWpt.name = (char *)lv_textarea_get_text(gpxTagValue);
            if (strcmp(addWpt.name,"") != 0)
            {
                gpx.filePath = wptFile;
                gpx.addWaypoint(addWpt);
            }
            break;
        case GPX_EDIT:
            char *newName = (char *)lv_textarea_get_text(gpxTagValue);
            if (strcmp(loadWpt.name, newName) != 0)
            {
                gpx.filePath = gpxFileFolder;
                if (gpxWaypoint)
                    gpx.editTagAttrOrElem(gpxWaypointTag, nullptr, gpxNameElem, loadWpt.name, newName, gpxRepeat);
                if (gpxTrack)
                    gpx.editTagAttrOrElem(gpxTrackTag, nullptr, gpxNameElem, loadWpt.name, newName, gpxRepeat);
            }
            break;
    }
    returnToMain();
}

/**
 * @brief GPX Detail Screen event handler. Handles key and ready/cancel events for adding or editing GPX waypoints.
 *
 * @param event LVGL event pointer.
 */
static void gpxDetailScreenEvent(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);

    #ifdef TDECK_ESP32S3
        if (code == LV_EVENT_KEY)
        {
            if (lv_indev_get_key(lv_indev_active()) == 13) // Enter Key
                saveGpxName();
            if (lv_indev_get_key(lv_indev_active()) == 35) // # Key (ESCAPE)
                returnToMain();
        }
    #endif

    if (code == LV_EVENT_READY)
    {
        restoreRotation();
        saveGpxName();
    }

    if (code == LV_EVENT_CANCEL)
    {
        restoreRotation();
        returnToMain();
    }
}

/**
 * @brief Rotate Screen event handler. Toggles the screen rotation state and updates the display accordingly.
 *
 * @param event LVGL event pointer.
 */
static void rotateScreen(lv_event_t *event)
{
#ifdef PANEL_BUS_DSI
    bool isRotated = (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_90);
    ESP_LOGV(TAG, "%d", !isRotated);
    if (!isRotated)
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_90);
    else
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_0);
    lv_obj_set_width(gpxTagValue, lv_display_get_horizontal_resolution(display_drv) - 10);
    lv_obj_set_size(gpxDetailScreen, lv_display_get_horizontal_resolution(display_drv), lv_display_get_vertical_resolution(display_drv));
    lv_refr_now(display_drv);
#else
    isScreenRotated = !isScreenRotated;
    ESP_LOGV(TAG, "%d", isScreenRotated);
    if (isScreenRotated)
    {
        display().setRotation(1);
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_270);
    }
    else
    {
        display().setRotation(0);
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_0);
    }
    lv_obj_set_width(gpxTagValue, display().width() - 10);
    lv_refr_now(display_drv);
#endif
}

/**
 * @brief Title event handler. A click goes back without saving, like the cancel key.
 *
 * @param event LVGL event pointer.
 */
static void gpxTagNameEvent(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_CLICKED)
    {
        restoreRotation();
        returnToMain();
    }
}

/**
 * @brief Sets the title and the coordinates of the name screen. A track has no coordinates.
 *
 * @param action Action type (add or edit).
 */
void updateWaypoint(uint8_t action)
{
    const bool isTrack = action == GPX_EDIT && gpxTrack;
    lv_label_set_text_static(gpxTag, isTrack ? LV_SYMBOL_LEFT " Track Name:" : LV_SYMBOL_LEFT " Waypoint Name:");
    lv_obj_t *coordLabels[] = {labelLat, labelLatValue, labelLon, labelLonValue};
    for (lv_obj_t *label : coordLabels)
        lv_obj_set_flag(label, LV_OBJ_FLAG_HIDDEN, isTrack);

    switch (action)
    {
        case WPT_ADD:
        {
            const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
            addWpt.lat = gpsSnap.latitude;
            addWpt.lon = gpsSnap.longitude;
            addWpt.ele = gps.gpsData.altitude;
            addWpt.sat = gps.gpsData.satellites;
            addWpt.hdop = gps.gpsData.hdop;
            addWpt.pdop = gps.gpsData.pdop;
            addWpt.vdop = gps.gpsData.vdop;
        }
        [[fallthrough]];
        case WPT_MARK:
            lv_label_set_text_static(labelLatValue, latFormatString(addWpt.lat));
            lv_label_set_text_static(labelLonValue, lonFormatString(addWpt.lon));
            break;
        case GPX_EDIT:
            lv_label_set_text_static(labelLatValue, latFormatString(loadWpt.lat));
            lv_label_set_text_static(labelLonValue, lonFormatString(loadWpt.lon));
            break;
        default:
            break;
    }
}

/**
 * @brief Asks for the name of a new waypoint.
 *
 * @param action WPT_ADD for the GPS position, or WPT_MARK for the place already in addWpt.
 */
void askWaypointName(uint8_t action)
{
    gpxAction = action;
    isMainScreen = false;
    mapView.redrawMap = false;
    lv_textarea_set_text(gpxTagValue, "");
    lv_obj_set_width(gpxTagValue, display().width() - 10);
    updateWaypoint(action);
    lv_screen_load(gpxDetailScreen);
}

/**
 * @brief Create Waypoint screen
 *
 * @details Initializes the GPX Detail screen, including the text area for waypoint name,
 * 			rotation button (if not TDECK_ESP32S3), and labels for latitude and longitude values.
 */
void createGpxDetailScreen()
{
    gpxDetailScreen = lv_obj_create(NULL);
    gpxTagValue = lv_textarea_create(gpxDetailScreen);
    lv_textarea_set_one_line(gpxTagValue, true);
    lv_obj_align(gpxTagValue, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_set_width(gpxTagValue, lv_display_get_horizontal_resolution(display_drv) - 10);
    lv_obj_add_state(gpxTagValue, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(gpxTagValue, gpxDetailScreenEvent, LV_EVENT_ALL, gpxDetailScreen);
    #ifndef TDECK_ESP32S3
        lv_obj_t *keyboard = lv_keyboard_create(gpxDetailScreen);
        lv_keyboard_set_mode(keyboard,LV_KEYBOARD_MODE_TEXT_UPPER);
        lv_keyboard_set_textarea(keyboard, gpxTagValue);
    #endif
    #ifdef TDECK_ESP32S3
        lv_group_add_obj(scrGroup, gpxTagValue);
        lv_group_focus_obj(gpxTagValue);
    #endif
    #ifndef TDECK_ESP32S3
        // Rotate Screen button
        static lv_style_t editBtnStyleOn;
        lv_style_init(&editBtnStyleOn);
        lv_style_set_bg_color(&editBtnStyleOn, lv_color_black());
        lv_style_set_text_color(&editBtnStyleOn, lv_color_white());
        lv_obj_t *rotateScreenBtn = lv_button_create(gpxDetailScreen); 
        lv_obj_add_style(rotateScreenBtn, &editBtnStyleOn, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_align(rotateScreenBtn, LV_ALIGN_TOP_RIGHT, -10, 5);
        lv_obj_add_flag(rotateScreenBtn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(rotateScreenBtn, rotateScreen, LV_EVENT_CLICKED, NULL);
        lv_obj_set_size(rotateScreenBtn, 40, 35);
        lv_obj_t *rotateScreenLbl = lv_label_create(rotateScreenBtn);
        lv_label_set_text(rotateScreenLbl, LV_SYMBOL_LOOP);
        lv_obj_center(rotateScreenLbl);
    #endif
    gpxTag = lv_label_create(gpxDetailScreen);
    lv_obj_set_style_text_font(gpxTag, fontOptions, 0);
    lv_label_set_text_static(gpxTag, LV_SYMBOL_LEFT " Waypoint Name:");
    lv_obj_center(gpxTag);
    lv_obj_align(gpxTag,LV_ALIGN_TOP_LEFT,10,10);
    lv_obj_add_flag(gpxTag, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(gpxTag, gpxTagNameEvent, LV_EVENT_ALL, NULL);
    labelLat = lv_label_create(gpxDetailScreen);
    lv_obj_set_style_text_font(labelLat, fontOptions, 0);
    lv_label_set_text_static(labelLat, "Lat:");
    lv_obj_set_pos(labelLat, 10, 90);
    labelLon = lv_label_create(gpxDetailScreen);
    lv_obj_set_style_text_font(labelLon, fontOptions, 0);
    lv_label_set_text_static(labelLon, "Lon:");
    lv_obj_set_pos(labelLon, 10, 120);
    labelLatValue = lv_label_create(gpxDetailScreen);
    lv_obj_set_style_text_font(labelLatValue, fontOptions, 0);
    lv_label_set_text_static(labelLatValue, latFormatString(addWpt.lat));
    lv_obj_set_pos(labelLatValue, 60, 90);
    labelLonValue = lv_label_create(gpxDetailScreen);
    lv_obj_set_style_text_font(labelLonValue, fontOptions, 0);
    lv_label_set_text_static(labelLonValue, lonFormatString(addWpt.lon));
    lv_obj_set_pos(labelLonValue, 60, 120);
}