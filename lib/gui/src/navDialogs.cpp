/**
 * @file navDialogs.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Navigation menu, arrival notice and end of the navigation
 * @version 0.4.0
 * @date 2026-12
 */

#include "navDialogs.hpp"
#include "mainScr.hpp"
#include "navContext.hpp"
#include "lvglSubjects.hpp"
#include "logger.hpp"
#include "gps.hpp"
#include "lvglSetup.hpp"

extern Maps mapView;
extern Gps gps;

static constexpr uint32_t ARRIVAL_NOTICE_MS = 60000;                            /**< Time the arrival notice stays without a touch */
static constexpr float    DIALOG_SCALE      = scaleBut < 1.0f ? 1.0f : scaleBut; /**< Small screens keep the size a finger needs */
static constexpr float    FLAG_SCALE        = 0.72f * DIALOG_SCALE;              /**< Scale of the 100 px finish flag */

static lv_obj_t   *navMenu         = nullptr;
static lv_obj_t   *navMenuCard     = nullptr;
static lv_obj_t   *recordRow       = nullptr;
static lv_obj_t   *recordMark      = nullptr;
static lv_obj_t   *recordLabel     = nullptr;
static lv_obj_t   *arrivalNotice   = nullptr;
static lv_obj_t   *arrivalName     = nullptr;
static lv_timer_t *arrivalTimer    = nullptr;
static lv_obj_t   *replaceQuestion = nullptr;
static lv_obj_t   *replaceText     = nullptr;
static void      (*replaceAccept)() = nullptr;

/**
 * @brief Scales a size drawn for the 320x480 screen.
 *
 * @param size Size in pixels.
 * @return Size for this screen.
 */
static int dialogPx(int size)
{
    return (int)(size * DIALOG_SCALE);
}

/**
 * @brief Tells whether a track, a route or a waypoint is being followed.
 *
 * @return True while navigating.
 */
bool isNavigating()
{
    return isTrackLoaded || mapView.getHasWaypoint();
}

/**
 * @brief Ends the navigation, forgets the saved destination and releases everything it holds. The recording goes on.
 *
 * @details Runs on the GUI thread.
 */
void endNavigation()
{
    lv_obj_add_flag(navMenu, LV_OBJ_FLAG_HIDDEN);

    xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
    isTrackLoaded = false;
    navCtx.wptNavActive.store(false);
    navCtx.trkNavActive.store(false);
    navCtx.rerouteRequested.store(false);
    navCtx.trackData.clear();
    navCtx.trackData.shrink_to_fit();
    navCtx.trackIndex.clear();
    navCtx.trackIndex.shrink_to_fit();
    navCtx.turnPoints.clear();
    navCtx.turnPoints.shrink_to_fit();
    navCtx.climbAnalyzer.clear();
    navCtx.trackGpxStart = 0;
    navCtx.navState = NavState{};
    navCtx.arrival = ArrivalState{};
    gps.resetSimulation();
    resetNavigationUI();
    xSemaphoreGive(navCtx.routeMutex);

    mapView.clearWaypoint();
    clearDestination();
    lv_subject_set_int(&subject_climb_active, 0);
    lv_subject_set_int(&subject_rerouting, 0);

    lv_obj_add_flag(navTile, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(turnByTurn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);
    if (activeTile == NAV)
        lv_tileview_set_tile_by_index(tilesScreen, MAP, 0, LV_ANIM_OFF);

    mapView.updateMap();
    // The position may not change again, so the frame without the mark is asked for now
    mapView.redrawMap = true;
    triggerMapRedraw();
}

/**
 * @brief Hides the arrival notice.
 */
static void hideArrivalNotice()
{
    lv_timer_pause(arrivalTimer);
    lv_obj_add_flag(arrivalNotice, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Ends the navigation and shows the arrival notice.
 *
 * @param userData Unused.
 */
static void applyArrivalCb(void *userData)
{
    // The user may have ended it, or loaded something else, since the arrival was detected
    if (!navCtx.arrival.reached)
        return;

    lv_label_set_text(arrivalName, navCtx.destName);
    endNavigation();

    lv_obj_remove_flag(arrivalNotice, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(arrivalTimer);
    lv_timer_resume(arrivalTimer);
}

/**
 * @brief Asks the GUI thread to close the navigation. Call it with lvgl_mutex held.
 */
void notifyArrival()
{
    if (!navCtx.arrival.reached)
        navCtx.arrival.reached = (lv_async_call(applyArrivalCb, NULL) == LV_RESULT_OK);
}

/**
 * @brief Closes the navigation menu without doing anything.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void closeMenuEvent(lv_event_t *e)
{
    lv_obj_add_flag(navMenu, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Ends the navigation from the menu.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void endNavigationEvent(lv_event_t *e)
{
    endNavigation();
}

/**
 * @brief Closes the arrival notice with its OK button.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void arrivalOkEvent(lv_event_t *e)
{
    hideArrivalNotice();
}

/**
 * @brief Closes the arrival notice when nobody touches it.
 *
 * @param timer LVGL timer handle.
 */
static void arrivalTimeoutCb(lv_timer_t *timer)
{
    hideArrivalNotice();
}

/**
 * @brief Keeps the current navigation.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void replaceCancelEvent(lv_event_t *e)
{
    lv_obj_add_flag(replaceQuestion, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Ends the current navigation and loads what the user chose.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void replaceLoadEvent(lv_event_t *e)
{
    lv_obj_add_flag(replaceQuestion, LV_OBJ_FLAG_HIDDEN);
    endNavigation();
    replaceAccept();
}

/**
 * @brief Creates a hidden scrim over every screen.
 *
 * @return Scrim object.
 */
static lv_obj_t *createOverlay()
{
    lv_obj_t *overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(overlay);
    lv_obj_add_style(overlay, &styleScrim, 0);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    return overlay;
}

/**
 * @brief Creates the dark card of a dialog.
 *
 * @param overlay Scrim of the dialog.
 * @param width   Card width in pixels.
 * @param height  Card height in pixels.
 * @param pad     Inner margin in pixels.
 * @return Card object, centered.
 */
static lv_obj_t *createCard(lv_obj_t *overlay, int width, int height, int pad)
{
    lv_obj_t *card = lv_obj_create(overlay);
    lv_obj_set_size(card, width, height);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_make(25, 25, 25), 0);
    lv_obj_set_style_pad_all(card, pad, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

/**
 * @brief Creates a white label.
 *
 * @param parent Parent object.
 * @param text   Text.
 * @param font   Font.
 * @return Label object.
 */
static lv_obj_t *createText(lv_obj_t *parent, const char *text, const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    return label;
}

/**
 * @brief Creates a flat button.
 *
 * @param parent Parent object.
 * @param width  Width in pixels.
 * @param height Height in pixels.
 * @param cb     Click callback.
 * @return Button object.
 */
static lv_obj_t *createButton(lv_obj_t *parent, int width, int height, lv_event_cb_t cb)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, nullptr);
    // Out of the keyboard group: its Enter key also reaches hidden buttons
    lv_group_remove_obj(button);
    return button;
}

/**
 * @brief Creates the menu of the button on the map.
 *
 * @param recordCb Click callback that starts or stops the recording.
 */
static void createNavMenu(lv_event_cb_t recordCb)
{
    const int pad       = dialogPx(10);
    const int titleH    = dialogPx(28);
    const int rowH      = dialogPx(46);
    const int gap       = dialogPx(8);
    const int rowPad    = dialogPx(8);
    const int textX     = dialogPx(27);
    const int cardW     = LV_MIN(dialogPx(200), TFT_WIDTH - dialogPx(68));
    const int rowW      = cardW - pad * 2 - 2;
    const int crossSize = dialogPx(28);

    navMenu = createOverlay();
    lv_obj_add_event_cb(navMenu, closeMenuEvent, LV_EVENT_CLICKED, nullptr);
    navMenuCard = createCard(navMenu, cardW, pad * 2 + titleH + rowH * 2 + gap + 2, pad);
    lv_obj_set_align(navMenuCard, LV_ALIGN_TOP_LEFT);

    createText(navMenuCard, "Navigation", fontMedium);
    lv_obj_t *cross = createText(navMenuCard, LV_SYMBOL_CLOSE, fontLarge);
    lv_obj_set_size(cross, crossSize, crossSize);
    lv_obj_set_style_text_align(cross, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(cross, LV_ALIGN_TOP_RIGHT, 0, -dialogPx(2));
    lv_obj_add_flag(cross, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(cross, pad);
    lv_obj_add_event_cb(cross, closeMenuEvent, LV_EVENT_CLICKED, nullptr);

    recordRow = createButton(navMenuCard, rowW, rowH, closeMenuEvent);
    lv_obj_set_pos(recordRow, 0, titleH);
    lv_obj_set_style_pad_hor(recordRow, rowPad, 0);
    lv_obj_add_event_cb(recordRow, recordCb, LV_EVENT_CLICKED, nullptr);
    recordMark = lv_obj_create(recordRow);
    lv_obj_set_size(recordMark, dialogPx(16), dialogPx(16));
    lv_obj_set_style_bg_color(recordMark, lv_color_make(220, 40, 40), 0);
    lv_obj_set_style_border_width(recordMark, 0, 0);
    lv_obj_remove_flag(recordMark, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_align(recordMark, LV_ALIGN_LEFT_MID, dialogPx(2), 0);
    recordLabel = createText(recordRow, "", fontMedium);
    lv_obj_align(recordLabel, LV_ALIGN_LEFT_MID, textX, 0);

    lv_obj_t *endRow = createButton(navMenuCard, rowW, rowH, endNavigationEvent);
    lv_obj_set_pos(endRow, 0, titleH + rowH + gap);
    lv_obj_set_style_pad_hor(endRow, rowPad, 0);
    lv_obj_t *endIcon = createText(endRow, LV_SYMBOL_GPS, fontLarge);
    lv_obj_set_style_text_color(endIcon, lv_color_hex(accentColor), 0);
    lv_obj_align(endIcon, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_align(createText(endRow, "End navigation", fontMedium), LV_ALIGN_LEFT_MID, textX, 0);
}

/**
 * @brief Creates the arrival notice.
 */
static void createArrivalNotice()
{
    LV_IMG_DECLARE(navfinish);
    const int cardW = TFT_WIDTH - dialogPx(50);
    const int pad   = dialogPx(14);

    arrivalNotice = createOverlay();
    lv_obj_t *card = createCard(arrivalNotice, cardW, dialogPx(230), pad);

    lv_obj_t *flag = lv_image_create(card);
    lv_image_set_src(flag, &navfinish);
    lv_image_set_scale(flag, (int)(LV_SCALE_NONE * FLAG_SCALE));
    // The scale does not change the box of the image, so its margin is taken away here
    lv_obj_align(flag, LV_ALIGN_TOP_MID, 0, (int)(50 * (FLAG_SCALE - 1.0f)) - dialogPx(6));

    lv_obj_align(createText(card, "You have arrived", fontLarge), LV_ALIGN_TOP_MID, 0, dialogPx(80));
    arrivalName = createText(card, "", fontMedium);
    lv_label_set_long_mode(arrivalName, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(arrivalName, cardW - pad * 2 - 4, lv_font_get_line_height(fontMedium));
    lv_obj_set_style_text_align(arrivalName, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(arrivalName, lv_color_hex(0xBBBBBB), 0);
    lv_obj_align(arrivalName, LV_ALIGN_TOP_MID, 0, dialogPx(112));

    lv_obj_t *ok = createButton(card, dialogPx(110), dialogPx(42), arrivalOkEvent);
    lv_obj_align(ok, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_center(createText(ok, "OK", fontMedium));

    arrivalTimer = lv_timer_create(arrivalTimeoutCb, ARRIVAL_NOTICE_MS, nullptr);
    lv_timer_pause(arrivalTimer);
}

/**
 * @brief Creates the question asked before replacing the current navigation.
 */
static void createReplaceQuestion()
{
    const int cardW   = TFT_WIDTH - dialogPx(40);
    const int pad     = dialogPx(14);
    const int inner   = cardW - pad * 2 - 4;
    const int buttonW = (inner - dialogPx(12)) / 2;
    const int buttonH = dialogPx(44);

    replaceQuestion = createOverlay();
    lv_obj_t *card = createCard(replaceQuestion, cardW, dialogPx(210), pad);
    lv_obj_align(createText(card, "Navigation in progress", fontLarge), LV_ALIGN_TOP_MID, 0, 0);

    replaceText = createText(card, "", fontMedium);
    lv_label_set_long_mode(replaceText, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(replaceText, inner, lv_font_get_line_height(fontMedium) * 4);
    lv_obj_set_style_text_align(replaceText, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(replaceText, LV_ALIGN_TOP_MID, 0, dialogPx(44));

    lv_obj_t *cancel = createButton(card, buttonW, buttonH, replaceCancelEvent);
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_center(createText(cancel, "Cancel", fontMedium));

    lv_obj_t *load = createButton(card, buttonW, buttonH, replaceLoadEvent);
    lv_obj_align(load, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(load, lv_color_hex(accentColor), 0);
    lv_obj_center(createText(load, "Load", fontMedium));
}

/**
 * @brief Creates the navigation dialogs, hidden. They are never deleted.
 *
 * @param recordCb Click callback that starts or stops the recording.
 */
void createNavDialogs(lv_event_cb_t recordCb)
{
    createNavMenu(recordCb);
    createArrivalNotice();
    createReplaceQuestion();
}

/**
 * @brief Opens the navigation menu beside the button on the map.
 *
 * @param anchor Button that opens it.
 */
void showNavMenu(lv_obj_t *anchor)
{
    const bool idle = gpxLogger.state() == LoggerState::IDLE;

    lv_label_set_text(recordLabel, idle ? "Record" : "Stop recording");
    lv_obj_set_style_radius(recordMark, idle ? LV_RADIUS_CIRCLE : dialogPx(2), 0);
    lv_obj_set_state(recordRow, LV_STATE_DISABLED, idle && !storage.getSdLoaded());

    lv_area_t area;
    lv_obj_get_coords(anchor, &area);
    lv_obj_set_pos(navMenuCard, area.x2 + dialogPx(7), area.y1);
    lv_obj_remove_flag(navMenu, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Asks before replacing the current navigation.
 *
 * @param name     Waypoint or track to load.
 * @param onAccept Loads it, once the current navigation has ended.
 */
void askReplaceNavigation(const char *name, void (*onAccept)())
{
    replaceAccept = onAccept;
    lv_label_set_text_fmt(replaceText, "End it and load\n%s?", name);
    lv_obj_remove_flag(replaceQuestion, LV_OBJ_FLAG_HIDDEN);
}
