/**
 * @file mapSettingsScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Map Settings screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "mapSettingsScr.hpp"
#include "lvglSubjects.hpp"
#include <cstring>

lv_obj_t *mapSettingsScreen; /**< Map Settings Screen. */

extern lv_obj_t *mapSpeed;
extern lv_obj_t *miniCompass;
extern lv_obj_t *mapCompassImg;
extern lv_obj_t *scaleWidget;
extern lv_obj_t *zoomLabel;

extern Maps mapView;

static MapKind listedKinds[MAP_KIND_COUNT]; /**< Map type shown at each dropdown position */
static uint8_t listedCount = 0;             /**< Map types shown in the dropdown */
static MapKind runningKind;                 /**< Map type in use since the start: another one needs a restart */

/**
 * @brief Fill the map type dropdown with the map types found on the SD card.
 *
 * @details Without any map type it shows a disabled "NO MAP" entry.
 */
static void fillMapTypeList()
{
    char options[32] = "";
    uint16_t selected = 0;
    MapKind active = activeMapKind();
    listedCount = 0;
    for (uint8_t kind = 0; kind < MAP_KIND_COUNT; kind++)
    {
        if (!isMapKindAvailable((MapKind)kind))
            continue;
        if ((MapKind)kind == active)
            selected = listedCount;
        if (listedCount > 0)
            strlcat(options, "\n", sizeof(options));
        strlcat(options, mapKindName((MapKind)kind), sizeof(options));
        listedKinds[listedCount] = (MapKind)kind;
        listedCount++;
    }

    if (listedCount == 0)
    {
        lv_dropdown_set_options(mapType, "NO MAP");
        lv_obj_add_state(mapType, LV_STATE_DISABLED);
        return;
    }
    lv_dropdown_set_options(mapType, options);
    lv_dropdown_set_selected(mapType, selected);
    lv_obj_remove_state(mapType, LV_STATE_DISABLED);
}

/**
 * @brief Enable or disable the default zoom buttons and spinbox.
 *
 * @param enabled True to enable them, false to disable them.
 */
static void setZoomControlsEnabled(bool enabled)
{
    lv_obj_t *controls[] = {zoomBtnUp, zoomLevel, zoomBtnDown};
    for (lv_obj_t *control : controls)
    {
        if (enabled)
            lv_obj_remove_state(control, LV_STATE_DISABLED);
        else
            lv_obj_add_state(control, LV_STATE_DISABLED);
    }
}

/**
 * @brief Rescan the SD card and update the map type list, the default zoom range and the 3D switch.
 *
 * @details Without any map type the default zoom controls are disabled.
 */
void refreshMapSettingsScr()
{
    lv_obj_set_state(check3DMap, LV_STATE_CHECKED, mapSet.map3D);
    scanMapCatalog();
    fillMapTypeList();
    setZoomControlsEnabled(listedCount > 0);
    MapKind kind = activeMapKind();
    if (!isMapKindAvailable(kind))
        return;
    minZoom = minZoomOf(kind);
    maxZoom = maxZoomOf(kind);
    uint8_t fitted = fitZoomOf(kind, defaultZoom);
    if (fitted != defaultZoom)
    {
        defaultZoom = fitted;
        cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
    }
    lv_spinbox_set_range(zoomLevel, minZoom, maxZoom);
    lv_spinbox_set_value(zoomLevel, defaultZoom);
}

/**
 * @brief Handles events for map settings UI elements, updating configuration, UI visibility, and persistent storage as needed.
 *
 * @param event LVGL event pointer.
 */
static void mapSettingsEvents(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target_obj(event);
    lv_event_code_t code = lv_event_get_code(event);

    if (obj == btnBack)
    {
        if (activeMapKind() != runningKind)
        {
            saveMapKind(activeMapKind());
            cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
            lv_obj_delete(mapSettingsScreen);
            showRestartScr();
        }
        else
            lv_screen_load(settingsScreen);
    }

    if (obj == zoomBtnUp)
    {
        if (code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_LONG_PRESSED_REPEAT)
        {
            defaultZoom = stepMapZoom(defaultZoom, true);
            lv_spinbox_set_value(zoomLevel, defaultZoom);
            zoom = defaultZoom;
            lv_label_set_text_fmt(zoomLabel, "%2d", zoom);
            cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
        }
    }

    if (obj == zoomBtnDown)
    {
        if (code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_LONG_PRESSED_REPEAT)
        {
            defaultZoom = stepMapZoom(defaultZoom, false);
            lv_spinbox_set_value(zoomLevel, defaultZoom);
            zoom = defaultZoom;
            lv_label_set_text_fmt(zoomLabel, "%2d", zoom);
            cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
        }
    }

    if (obj == mapType)
    {
        MapKind kind = listedKinds[lv_dropdown_get_selected(obj)];
        mapSet.vectorMap = kind != MapKind::Png;
        mapSet.pmtilesMap = kind == MapKind::Pmtiles;
        saveMapKind(kind);
        minZoom = minZoomOf(kind);
        maxZoom = maxZoomOf(kind);
        defaultZoom = fitZoomOf(kind, defaultZoom);
        cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
        lv_spinbox_set_range(zoomLevel, minZoom, maxZoom);
        lv_spinbox_set_value(zoomLevel, defaultZoom);
        zoom = defaultZoom;
        lv_label_set_text_fmt(zoomLabel, "%2d", zoom);
    }

    if (obj == mapSwitch)
    {
        mapSet.mapRotationComp = lv_dropdown_get_selected(obj) == 1;
        cfg.saveBool(PKEYS::KMAP_ROT_MODE, mapSet.mapRotationComp);
    }

    if (obj == checkCompass)
    {
        mapSet.showMapCompass = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KMAP_COMPASS, mapSet.showMapCompass);
        if (mapSet.showMapCompass)
            lv_obj_remove_flag(miniCompass,LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(miniCompass,LV_OBJ_FLAG_HIDDEN);
    }

    if (obj == checkCompassRot)
    {
        mapSet.compassRotation = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KMAP_COMP_ROT, mapSet.compassRotation);
        if (!mapSet.compassRotation)
            lv_image_set_rotation(mapCompassImg, 0);
    }

    if (obj == checkSpeed)
    {
        mapSet.showMapSpeed = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KMAP_SPEED, mapSet.showMapSpeed);
        if (mapSet.showMapSpeed)
            lv_obj_remove_flag(mapSpeed,LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(mapSpeed,LV_OBJ_FLAG_HIDDEN);
    }

    if (obj == checkScale)
    {
        mapSet.showMapScale = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KMAP_SCALE, mapSet.showMapScale);
        if (mapSet.showMapScale)
            lv_obj_remove_flag(scaleWidget,LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(scaleWidget,LV_OBJ_FLAG_HIDDEN);
    }

    if (obj == checkClimb)
    {
        mapSet.showClimb = lv_obj_has_state(obj, LV_STATE_CHECKED);
        cfg.saveBool(PKEYS::KMAP_CLIMB, mapSet.showClimb);
        if (!mapSet.showClimb)
            lv_subject_set_int(&subject_climb_active, 0);
    }

    if (obj == check3DMap)
    {
        lv_subject_set_int(&subject_map_3d, lv_obj_has_state(obj, LV_STATE_CHECKED) ? 1 : 0);
        cfg.saveBool(PKEYS::KMAP_3D, mapSet.map3D);
    }


    if (obj == mapType)
    {
        if (mapSet.vectorMap)
            lv_obj_remove_flag(list3DMap, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(list3DMap, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Create Map Settings screen.
 *
 * @details Initializes map settings screen, including controls for map type, rotation, zoom, and display options.
 */
void createMapSettingsScr()
{
    // Map Settings Screen
    runningKind = activeMapKind();
    mapSettingsScreen = lv_obj_create(NULL);
    mapSettingsOptions = lv_list_create(mapSettingsScreen);
    lv_obj_set_size(mapSettingsOptions, TFT_WIDTH, TFT_HEIGHT - 60);
    lv_obj_t *label;
    // Map Type
    list = lv_list_add_button(mapSettingsOptions, NULL, "Map Type");
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    lv_obj_set_style_text_font(list, fontOptions, 0);
    mapType = lv_dropdown_create(list);
    fillMapTypeList();
    lv_obj_t *item = lv_dropdown_get_list(mapType);
    lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_align_to(mapType, list, LV_ALIGN_RIGHT_MID, 0, 0);
#if defined(LARGE_SCREEN) && !defined(EXTRA_LARGE_SCREEN) && !defined(T4_S3)
    lv_obj_set_width(mapType, TFT_WIDTH * 2 / 5);
    lv_obj_set_style_text_font(mapType, fontMedium, 0);
    lv_obj_set_style_text_font(item, fontMedium, 0);
#else
    lv_obj_set_width(mapType, TFT_WIDTH / 3);
    lv_obj_set_style_text_font(item, fontDropdown, 0);
#endif
    lv_obj_add_event_cb(mapType, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Map Rotation
#if defined(LARGE_SCREEN) && !defined(EXTRA_LARGE_SCREEN) && !defined(T4_S3)
    list = lv_list_add_button(mapSettingsOptions, NULL, "Map Rotation\nMode");
#else
    list = lv_list_add_button(mapSettingsOptions, NULL, "Map Rotation Mode");
#endif
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    lv_obj_set_style_text_font(list, fontOptions, 0);
    mapSwitch = lv_dropdown_create(list);
    lv_dropdown_set_options(mapSwitch, "HEADING\nCOMPASS");
    lv_dropdown_set_selected(mapSwitch, mapSet.mapRotationComp ? 1 : 0);
    item = lv_dropdown_get_list(mapSwitch);
    lv_obj_set_style_bg_color(item, lv_color_hex(objectColor), LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_align_to(mapSwitch, list, LV_ALIGN_RIGHT_MID, 0, 0);
#if defined(LARGE_SCREEN) && !defined(EXTRA_LARGE_SCREEN) && !defined(T4_S3)
    lv_obj_set_width(mapSwitch, TFT_WIDTH * 2 / 5);
    lv_obj_set_style_text_font(mapSwitch, fontMedium, 0);
    lv_obj_set_style_text_font(item, fontMedium, 0);
#else
    lv_obj_set_width(mapSwitch, TFT_WIDTH / 3);
    lv_obj_set_style_text_font(item, fontDropdown, 0);
#endif
    lv_obj_add_event_cb(mapSwitch, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Default zoom level
    list = lv_list_add_button(mapSettingsOptions, NULL, "Default\nZoom Level");
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    lv_obj_set_style_text_font(list, fontOptions, 0);
    zoomBtnUp = lv_button_create(list);
    lv_obj_set_size(zoomBtnUp, 40 * scale, 40 * scale);
    lv_obj_align_to(zoomBtnUp, list, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_image_src(zoomBtnUp, LV_SYMBOL_PLUS, 0);
    lv_obj_add_event_cb(zoomBtnUp, mapSettingsEvents, LV_EVENT_ALL, NULL);
    zoomLevel = lv_spinbox_create(list);
    lv_spinbox_set_range(zoomLevel, minZoom, maxZoom);
    lv_obj_set_width(zoomLevel, 40 * scale);
    lv_obj_remove_flag(zoomLevel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_font(zoomLevel, fontLarge, 0);
    lv_spinbox_set_value(zoomLevel, defaultZoom);
    lv_spinbox_set_digit_format(zoomLevel, 2, 0);
    lv_obj_align_to(zoomLevel, list, LV_ALIGN_RIGHT_MID, 0, 0);
    objHideCursor(zoomLevel);
    zoomBtnDown = lv_button_create(list);
    lv_obj_set_size(zoomBtnDown, 40 * scale, 40 * scale);
    lv_obj_align_to(zoomBtnDown, list, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_image_src(zoomBtnDown, LV_SYMBOL_MINUS, 0);
    lv_obj_add_event_cb(zoomBtnDown, mapSettingsEvents, LV_EVENT_ALL, NULL);
    // Show Compass
    list = lv_list_add_button(mapSettingsOptions, NULL, "Show Compass");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    checkCompass = lv_switch_create(list);
    lv_obj_align_to(checkCompass, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.showMapCompass)
        lv_obj_add_state(checkCompass, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(checkCompass, LV_STATE_CHECKED);
    lv_obj_add_event_cb(checkCompass, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Compass Rotation
    list = lv_list_add_button(mapSettingsOptions, NULL, "Compass Rotation");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    checkCompassRot = lv_switch_create(list);
    lv_obj_align_to(checkCompassRot, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.compassRotation)
        lv_obj_add_state(checkCompassRot, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(checkCompassRot, LV_STATE_CHECKED);
    lv_obj_add_event_cb(checkCompassRot, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Show Speed
    list = lv_list_add_button(mapSettingsOptions, NULL, "Show Speed");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    checkSpeed = lv_switch_create(list);
    lv_obj_align_to(checkSpeed, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.showMapSpeed)
        lv_obj_add_state(checkSpeed, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(checkSpeed, LV_STATE_CHECKED);
    lv_obj_add_event_cb(checkSpeed, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Show Map Scale
    list = lv_list_add_button(mapSettingsOptions, NULL, "Show Map Scale");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    checkScale = lv_switch_create(list);
    lv_obj_align_to(checkScale, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.showMapScale)
        lv_obj_add_state(checkScale, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(checkScale, LV_STATE_CHECKED);
    lv_obj_add_event_cb(checkScale, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Show Climb Analyzer
    list = lv_list_add_button(mapSettingsOptions, NULL, "Climb Analyzer");
    lv_obj_set_style_text_font(list, fontOptions, 0);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list, LV_ALIGN_LEFT_MID);
    checkClimb = lv_switch_create(list);
    lv_obj_align_to(checkClimb, list, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.showClimb)
        lv_obj_add_state(checkClimb, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(checkClimb, LV_STATE_CHECKED);
    lv_obj_add_event_cb(checkClimb, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // 3D Map View, hidden with a PNG map
    list3DMap = lv_list_add_button(mapSettingsOptions, NULL, "3D Navigation Map View");
    lv_obj_set_style_text_font(list3DMap, fontOptions, 0);
    lv_obj_remove_flag(list3DMap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_align(list3DMap, LV_ALIGN_LEFT_MID);
    check3DMap = lv_switch_create(list3DMap);
    lv_obj_align_to(check3DMap, list3DMap, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    if (mapSet.map3D)
        lv_obj_add_state(check3DMap, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(check3DMap, LV_STATE_CHECKED);
    if (!mapView.has3D())
        lv_obj_add_flag(list3DMap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(check3DMap, mapSettingsEvents, LV_EVENT_VALUE_CHANGED, NULL);
    // Back button
    btnBack = lv_button_create(mapSettingsScreen);
    lv_obj_set_size(btnBack, TFT_WIDTH - 30, 40 * scale);
    label = lv_label_create(btnBack);
    lv_obj_set_style_text_font(label, fontLarge, 0);
    lv_label_set_text_static(label, "Back");
    lv_obj_center(label);
    lv_obj_align(btnBack, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_add_event_cb(btnBack, mapSettingsEvents, LV_EVENT_CLICKED, NULL);
    setZoomControlsEnabled(listedCount > 0);
}
