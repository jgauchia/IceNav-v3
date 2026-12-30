/**
 * @file mainScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Main Screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "mainScr.hpp"
#include "tasks.hpp"
#include "lvglSubjects.hpp"
#include "navContext.hpp"
#include "logger.hpp"
#include "navDialogs.hpp"
#include "lvgl_private.h"
#if defined(EXTRA_LARGE_SCREEN)
#include "esp_timer.h"
#endif

static const char *zoomInIconFile = "/gfx/zoomin.bin";
static const char *zoomOutIconFile = "/gfx/zoomout.bin";

bool isMainScreen = false;
bool isScrollingMap = false;  
bool canScrollMap = false;   
uint8_t activeTile = 0;
uint8_t gpxAction = WPT_NONE;

lv_timer_t *mapInertiaTimer = NULL;

extern uint32_t DOUBLE_TOUCH_EVENT;
extern Gps gps;
extern wayPoint addWpt;

#ifdef EXTRA_LARGE_SCREEN
    int toolBarOffset = (int)(100 * scaleBut);
    int toolBarSpace  = (int)(60 * scaleBut);
#elif defined(LARGE_SCREEN)
    int toolBarOffset = 100;
    int toolBarSpace  = 60;
#else
    int toolBarOffset = 80;
    int toolBarSpace  = 50;
#endif

lv_obj_t *tilesScreen;
lv_obj_t *compassTile;
lv_obj_t *navTile;
lv_obj_t *mapTile;
lv_obj_t *satTrackTile;
lv_obj_t *nmeaDebugTile;
lv_obj_t *btnZoomIn;
lv_obj_t *btnZoomOut;
lv_obj_t *btnToggle3D;
static lv_obj_t *toggle3DImg;
static lv_obj_t *markButtons;

static lv_obj_t  *btnRec         = nullptr;
static lv_obj_t  *lblRec         = nullptr;
static lv_obj_t  *circleRec      = nullptr;
static lv_obj_t  *recHud         = nullptr;
static int32_t    recHudY        = 0;
static lv_timer_t *recTimer      = nullptr;
static lv_obj_t  *summaryOverlay = nullptr;
static bool       recBlinkOn     = false;
lv_obj_t *mapImage;
static lv_image_dsc_t map_img_dsc;
extern Maps mapView;

static constexpr float MAP_INERTIA_FRICTION   = 0.85f; /**< Velocity damping factor applied each inertia tick. */
static constexpr float MAP_INERTIA_VEL_THRESH = 0.1f;  /**< Velocity below which inertia scroll is stopped. */
static constexpr float MAP_HEADING_THRESHOLD  = 2.0f;  /**< Minimum heading change (degrees) that triggers a map redraw. */
static constexpr float MAP_VELOCITY_WEIGHT    = 0.7f;  /**< EMA weight for velocity estimation during drag. */
static constexpr int   MAP_DRAG_START_PX      = 12;    /**< Move of the finger from which a press is a drag */
#if defined(EXTRA_LARGE_SCREEN)
static constexpr float MAP_INERTIA_PERIOD_MIN_MS = 10.0f; /**< Lower clamp for the measured inertia tick period. */
static constexpr float MAP_INERTIA_PERIOD_MAX_MS = 40.0f; /**< Upper clamp for the measured inertia tick period. */
#endif

/**
 * @brief Updates the sunrise and sunset labels of the compass screen.
 */
static void updateCompassScr(lv_observer_t *observer, lv_subject_t *subject)
{
    if (gps.gpsData.sunriseHour[0] == '\0')
        return;
    lv_label_set_text_static(sunriseLabel, gps.gpsData.sunriseHour);
    lv_label_set_text_static(sunsetLabel, gps.gpsData.sunsetHour);
}

/**
 * @brief Removes the flag of the marked place, and its buttons.
 */
static void removeMapMark()
{
    mapView.hasMark = false;
    lv_obj_add_flag(markButtons, LV_OBJ_FLAG_HIDDEN);
    mapView.redrawMap = true;
    triggerMapRedraw();
}

/**
 * @brief Puts the heading arrow and the rose where the frame on screen has them.
 *
 * @details Following, the map moves and turns under a fixed arrow. Moved by hand, the arrow is at the position, points
 *          to the heading and hides out of the view, and the rose shows the north of the map.
 */
static void placeNavArrow()
{
    const int32_t heading = lv_subject_get_int(&subject_heading);
    int32_t mapHeading = heading;
    bool inView = mapView.isMapFound;
    lv_obj_invalidate(navArrow);
    if (mapView.is3DActive() && mapView.hasMark)
        removeMapMark();
    if (mapView.is3DActive())
        lv_obj_align(navArrow, LV_ALIGN_BOTTOM_MID, 0, -(mapView.mapScrHeight / 4 + mapView.mapClimbShift));
    else if (lv_subject_get_int(&subject_map_state) == MAP_MODE_FOLLOW)
        lv_obj_align(navArrow, LV_ALIGN_CENTER, 0, 0);
    else
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        int16_t x = 0;
        int16_t y = 0;
        inView = mapView.framePoint(gpsSnap.latitude, gpsSnap.longitude, x, y, mapHeading) && inView;
        if (inView)
            lv_obj_align(navArrow, LV_ALIGN_CENTER, x - mapView.mapScrWidth / 2, y - mapView.mapScrHeight / 2);
    }
    lv_image_set_rotation(navArrow, (heading - mapHeading) * 10);
    lv_obj_invalidate(navArrow);
    lv_obj_set_flag(navArrow, LV_OBJ_FLAG_HIDDEN, !inView);
    if (mapSet.compassRotation)
        lv_image_set_rotation(mapCompassImg, -mapHeading * 10);
}

/**
 * @brief Show Map Widgets.
 *
 * @details Displays or hides map-related UI widgets based on map user settings 
 */
static void showMapWidgets()
{
    placeNavArrow();
    lv_obj_remove_flag(zoomWidget, LV_OBJ_FLAG_HIDDEN);
    if (mapSet.showMapSpeed)
        lv_obj_remove_flag(mapSpeed, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(mapSpeed, LV_OBJ_FLAG_HIDDEN);
    if (mapSet.showMapCompass)
        lv_obj_remove_flag(miniCompass, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(miniCompass, LV_OBJ_FLAG_HIDDEN);
    if (mapSet.showMapScale)
        lv_obj_remove_flag(scaleWidget, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(scaleWidget, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Hide Map Widgets.
 *
 * @details Hides all map-related UI widgets on the screen.
 */
static void hideMapWidgets()
{
    lv_obj_add_flag(navArrow, LV_OBJ_FLAG_HIDDEN);  
    lv_obj_add_flag(zoomWidget, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(mapSpeed, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(miniCompass, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(scaleWidget, LV_OBJ_FLAG_HIDDEN);
}

static int global_last_heading = -1;

static struct
{
    int16_t lastDispX          = -32768;
    int16_t lastDispY          = -32768;
    int32_t lastRenderedHeading = -1;
    float   lastRenderedLat    = -1.0f;
    float   lastRenderedLon    = -1.0f;
    float   lastManualHeading  = 0.0f;
} mapRenderState;

static struct
{
    int      last_x       = 0;
    int      last_y       = 0;
    uint32_t last_time    = 0;
    bool     dragStarted  = false;
} scrollState;

static volatile bool redrawPending = false;

/**
 * @brief Shortest angle between two headings.
 *
 * @param from Heading in degrees.
 * @param to   Heading in degrees.
 * @return Difference in degrees, from 0 to 180.
 */
static int32_t headingDelta(int32_t from, int32_t to)
{
    const int32_t delta = abs(from - to) % 360;
    return delta > 180 ? 360 - delta : delta;
}

/**
 * @brief Remembers the view a frame is asked for and drops the mark of the finished one.
 *
 * @param heading Heading in degrees.
 * @param lat     Latitude of the fix.
 * @param lon     Longitude of the fix.
 */
static void keepRenderState(int32_t heading, float lat, float lon)
{
    mapRenderState.lastDispX           = mapView.offsetX;
    mapRenderState.lastDispY           = mapView.offsetY;
    mapRenderState.lastRenderedHeading = heading;
    mapRenderState.lastRenderedLat     = lat;
    mapRenderState.lastRenderedLon     = lon;
    mapRenderState.lastManualHeading   = mapView.manualHeading;
    xEventGroupClearBits(mapView.mapEventGroup, Maps::MAP_EVENT_DONE);
}

/**
 * @brief Shows the composed frame, with the heading arrow in its place.
 */
static void showMapFrame()
{
    map_img_dsc.data = (const uint8_t *)mapView.mapBuffer;
    lv_obj_invalidate(mapImage);
    placeNavArrow();
}

/**
 * @brief Async callback on the UI thread that requests map composition and displays it.
 */
static void asyncMapUpdateCb(void * user_data)
{
    __atomic_store_n(&redrawPending, false, __ATOMIC_SEQ_CST);

    if (!isMainScreen || mapImage == NULL || summaryOverlay != nullptr)
        return;

    mapView.requestGenerate(zoom);

    const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
    int32_t currentHeading = lv_subject_get_int(&subject_heading);
    float currentLat = gpsSnap.latitude;
    float currentLon = gpsSnap.longitude;

    bool headingChanged = (headingDelta(currentHeading, mapRenderState.lastRenderedHeading) > MAP_HEADING_THRESHOLD);
    bool positionChanged = (currentLat != mapRenderState.lastRenderedLat || currentLon != mapRenderState.lastRenderedLon);

    mapView.mapClimbShift = (climbOverlay != NULL && !lv_obj_has_flag(climbOverlay, LV_OBJ_FLAG_HIDDEN))
                                ? lv_obj_get_height(climbOverlay) / 2
                                : 0;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    // ESP32-P4 keeps composition on the GUI thread (no handshake latency; the
    // HW rotate fits the GUI budget). displayMap() takes the map mutex and
    // applies its own hysteresis; the MAP_EVENT_DONE condition redraws as soon
    // as the render task has a fresh frame.
    if (mapView.offsetX != mapRenderState.lastDispX ||
        mapView.offsetY != mapRenderState.lastDispY ||
        ((headingChanged || positionChanged) && mapView.followGps) ||
        mapView.redrawMap ||
        (xEventGroupGetBits(mapView.mapEventGroup) & Maps::MAP_EVENT_DONE))
    {
        keepRenderState(currentHeading, currentLat, currentLon);
        if (!mapView.displayMap())
        {
            // The map mutex was busy: keep the frame pending instead of marking it painted.
            mapView.redrawMap = true;
            triggerMapRedraw();
        }
        else
        {
            showMapFrame();
            mapView.redrawMap = false;
        }
    }
#else
    // The finished frame goes first: asking for the next one clears its flag, and a moving pan would
    // drop every frame before it was shown.
    if (xEventGroupGetBits(mapView.mapEventGroup) & Maps::MAP_EVENT_DONE)
    {
        xEventGroupClearBits(mapView.mapEventGroup, Maps::MAP_EVENT_DONE);
        mapView.displayMap();
        showMapFrame();
        lv_refr_now(lv_display_get_default());
    }

    bool composeNeeded = (mapView.offsetX != mapRenderState.lastDispX ||
                          mapView.offsetY != mapRenderState.lastDispY ||
                          ((headingChanged || positionChanged) && mapView.followGps) ||
                          mapView.manualHeading != mapRenderState.lastManualHeading ||
                          mapView.redrawMap);

    if (composeNeeded)
    {
        keepRenderState(currentHeading, currentLat, currentLon);
        mapView.mapComposePending = true;
        mapView.redrawMap = false;
    }
#endif

    lv_obj_set_pos(mapImage, 0, 0);
    if (mapSet.showClimb)
        navCtx.climbAnalyzer.updatePosition(currentLat, currentLon, navCtx.trackData);

    if (mapSet.showMapSpeed)
        lv_label_set_text_fmt(mapSpeedLabel, "%3d", gpsSnap.speed);
    if (mapSet.showMapScale)
        lv_label_set_text_fmt(scaleLabel, "%s", map_scale[zoom]);
}

/**
 * @brief Queue this module's async map callback without racing lv_timer_handler
 *
 * @details lv_async_call() allocates from the LVGL pool and inserts a node in the
 *          LVGL timer list without taking any lock, so it must not run while the
 *          GUI task is inside lv_timer_handler(). The LVGL mutex is taken only
 *          when the current task does not hold it already, which is the case for
 *          callbacks that run inside the GUI task; that keeps timer callbacks from
 *          self-deadlocking on a non recursive mutex.
 *
 * @param cb Async callback to schedule.
 * @return true if the callback was queued.
 */
static bool queueMapUpdateAsync(lv_async_cb_t cb)
{
    if (lvgl_mutex == NULL)
        return lv_async_call(cb, NULL) == LV_RESULT_OK;

    if (xSemaphoreGetMutexHolder(lvgl_mutex) == xTaskGetCurrentTaskHandle())
        return lv_async_call(cb, NULL) == LV_RESULT_OK;

    if (xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return false;

    const bool queued = (lv_async_call(cb, NULL) == LV_RESULT_OK);
    xSemaphoreGive(lvgl_mutex);
    return queued;
}

/**
 * @brief Thread-safe trigger for map redrawing from background tasks
 *
 * @details Coalesces pending requests and queues the async callback. If the LVGL
 *          mutex cannot be taken the guard is released so the next trigger retries.
 */
void triggerMapRedraw()
{
    if (__atomic_exchange_n(&redrawPending, true, __ATOMIC_SEQ_CST))
        return;

    if (!queueMapUpdateAsync(asyncMapUpdateCb))
        __atomic_store_n(&redrawPending, false, __ATOMIC_SEQ_CST);
}

/**
 * @brief Force map redraw from non-LVGL context
 *
 * @details Unconditionally resets the redraw guard and queues an
 *          async callback. Use after vTaskResume(guiTaskHandle) to
 *          ensure a fresh render from a stable LVGL task context.
 */
void forceMapRedraw()
{
    __atomic_store_n(&redrawPending, false, __ATOMIC_SEQ_CST);
    queueMapUpdateAsync(asyncMapUpdateCb);
}

/**
 * @brief Toggle 3D/2D map view event callback.
 *
 * @param event LVGL event pointer.
 */
static void toggle3DEvent(lv_event_t *event)
{
    int32_t current = lv_subject_get_int(&subject_map_3d);
    lv_subject_set_int(&subject_map_3d, current ? 0 : 1);
}

/**
 * @brief Observer callback for map position updates (GPS)
 *
 * @details Triggers map redraws automatically when position changes,
 *          but only if Follow GPS mode is active; if not, only the arrow moves.
 *          Uses lv_async_call to delegate rendering to the UI thread (Core 1).
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void mapPositionObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (activeTile != MAP || summaryOverlay != nullptr)
        return;

    if (lv_subject_get_int(&subject_map_state) == MAP_MODE_FOLLOW)
        triggerMapRedraw();
    else
        placeNavArrow();
}

/**
 * @brief Observer callback for map offset updates (Scroll or Inertia)
 *
 * @details Triggers map redraws automatically when manual offset changes.
 *          Uses lv_async_call to delegate rendering to the UI thread (Core 1).
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void mapOffsetObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (activeTile != MAP)
        return;

    triggerMapRedraw();
}

/**
 * @brief Observer callback for map heading updates (Compass or GPS)
 *
 * @details Triggers map redraws automatically when heading changes significantly,
 *          eliminating the need for manual polling in the timer; on a map moved by
 *          hand only the arrow turns. Uses lv_async_call
 *          to ensure heavy rendering happens safely on the UI thread (Core 1).
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void mapHeadingObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (activeTile != MAP || canMoveWidget || summaryOverlay != nullptr)
        return;

    int32_t newHeading = lv_subject_get_int(subject);
    
    if (headingDelta(newHeading, global_last_heading) > MAP_HEADING_THRESHOLD)
    {
        global_last_heading = newHeading;
        if (lv_subject_get_int(&subject_map_state) == MAP_MODE_FOLLOW)
            triggerMapRedraw();
        else
            placeNavArrow();
    }
}

// Sprite used to render the static elevation profile with LovyanGFX primitives.
// buf: contiguous PSRAM buffer [RGB565 W*2*H bytes | alpha W*H bytes].
// Layout matches LV_COLOR_FORMAT_RGB565A8 expected by lv_draw_buf_init.
static struct
{
    TFT_eSprite   sprite       = TFT_eSprite(&tft);
    uint8_t      *buf          = nullptr;
    lv_draw_buf_t drawBuf      = {};
    bool          profileBuilt = false;
    int           lastSegStart = -1;
    int           lastPosX     = -1;
    int           lastYTop     = -1;
    float         minEle       = 0.0f;
    float         maxEle       = 0.0f;
    float         eleRange     = 1.0f;
} climbState;

/**
 * @brief Build the static elevation profile into climbState.sprite using LovyanGFX primitives.
 *
 * @details Renders the full-track or zoomed profile once. Iterates over canvas columns
 *          (W passes) to find elevation and color per column, then draws a filled
 *          vertical bar with drawFastVLine. O(W) — fast even on ESP32-S3.
 *          After rendering, passes the sprite buffer to lv_canvas_set_buffer so LVGL
 *          displays it without any copy.
 *
 * @param startPt  First navCtx.trackData index of the visible window.
 * @param endPt    Last  navCtx.trackData index of the visible window.
 */
static void buildClimbProfile(int startPt, int endPt)
{
    if (climbCanvas == NULL || navCtx.trackData.size() < 2)
        return;

    int W = lv_obj_get_width(climbCanvas);
    int H = lv_obj_get_height(climbCanvas);
    if (W <= 0 || H <= 0)
        return;

    // Recreate sprite and unified RGB565A8 buffer if size changed
    if (climbState.sprite.width() != W || climbState.sprite.height() != H)
    {
        climbState.sprite.deleteSprite();
        climbState.sprite.setColorDepth(16);
        climbState.sprite.createSprite(W, H);

        if (climbState.buf != nullptr)
            heap_caps_free(climbState.buf);
        // RGB565 (W*2*H) + A8 mask (W*H) contiguous buffer in PSRAM
        climbState.buf = (uint8_t *)heap_caps_malloc(W * 2 * H + W * H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (climbState.buf == nullptr)
        return;

    climbState.sprite.fillScreen(TFT_BLACK);

    float distStart = navCtx.trackData[startPt].accumDist;
    float distEnd   = navCtx.trackData[endPt].accumDist;
    float distRange = distEnd - distStart;
    if (distRange < 1.0f)
        return;

    float minEle = navCtx.trackData[startPt].ele;
    float maxEle = navCtx.trackData[startPt].ele;
    for (int i = startPt + 1; i <= endPt; ++i)
    {
        if (navCtx.trackData[i].ele < minEle)
            minEle = navCtx.trackData[i].ele;
        if (navCtx.trackData[i].ele > maxEle)
            maxEle = navCtx.trackData[i].ele;
    }
    float eleRange = maxEle - minEle;
    if (eleRange < 1.0f)
        eleRange = 1.0f;

    climbState.minEle   = minEle;
    climbState.maxEle   = maxEle;
    climbState.eleRange = eleRange;

    const auto &segs = navCtx.climbAnalyzer.segments();
    auto toCol = [](uint32_t rgb) { return lgfx::rgb888_t((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); };

    uint8_t *alphaBuf = climbState.buf + W * 2 * H;
    memset(alphaBuf, 0x00, W * H);

    // Linear cursor through navCtx.trackData — O(n) total across all W columns
    int trkCursor = startPt;

    for (int x = 0; x < W; ++x)
    {
        float colDist = distStart + (float)x / (float)(W - 1) * distRange;

        while (trkCursor < endPt - 1 && navCtx.trackData[trkCursor + 1].accumDist < colDist)
            ++trkCursor;

        float d0 = navCtx.trackData[trkCursor].accumDist;
        float d1 = navCtx.trackData[trkCursor + 1].accumDist;
        float e0 = navCtx.trackData[trkCursor].ele;
        float e1 = navCtx.trackData[trkCursor + 1].ele;
        float t  = (d1 > d0) ? (colDist - d0) / (d1 - d0) : 0.0f;
        float ele = e0 + t * (e1 - e0);

        int yTop = calcYTop(ele, minEle, eleRange, H);

        lgfx::rgb888_t col = toCol(0x00C800u);
        for (const auto &seg : segs)
        {
            if (colDist >= navCtx.trackData[seg.startIdx].accumDist &&
                colDist <= navCtx.trackData[seg.endIdx].accumDist)
            {
                // Local grade over a 50m window centred on colDist
                float wHalf = 25.0f;
                float dA = colDist - wHalf;
                float dB = colDist + wHalf;
                if (dA < navCtx.trackData[seg.startIdx].accumDist)
                    dA = navCtx.trackData[seg.startIdx].accumDist;
                if (dB > navCtx.trackData[seg.endIdx].accumDist)
                    dB = navCtx.trackData[seg.endIdx].accumDist;
                int maxIdx = (int)navCtx.trackData.size() - 1;
                int ia = trkCursor;
                while (ia > 0 && navCtx.trackData[ia].accumDist > dA) --ia;
                while (ia < maxIdx && navCtx.trackData[ia + 1].accumDist < dA) ++ia;
                float ta = (ia < maxIdx && navCtx.trackData[ia + 1].accumDist > navCtx.trackData[ia].accumDist)
                           ? (dA - navCtx.trackData[ia].accumDist) / (navCtx.trackData[ia + 1].accumDist - navCtx.trackData[ia].accumDist)
                           : 0.0f;
                float eleA = navCtx.trackData[ia].ele + ta * (ia < maxIdx ? (navCtx.trackData[ia + 1].ele - navCtx.trackData[ia].ele) : 0.0f);
                int ib = ia;
                while (ib < maxIdx && navCtx.trackData[ib + 1].accumDist < dB) ++ib;
                float tb = (ib < maxIdx && navCtx.trackData[ib + 1].accumDist > navCtx.trackData[ib].accumDist)
                           ? (dB - navCtx.trackData[ib].accumDist) / (navCtx.trackData[ib + 1].accumDist - navCtx.trackData[ib].accumDist)
                           : 0.0f;
                float eleB = navCtx.trackData[ib].ele + tb * (ib < maxIdx ? (navCtx.trackData[ib + 1].ele - navCtx.trackData[ib].ele) : 0.0f);
                float winDist = dB - dA;
                float localGrade = (winDist > 1.0f) ? ((eleB - eleA) / winDist * 100.0f) : 0.0f;
                if (localGrade < 0.0f)
                    localGrade = 0.0f;
                col = toCol(climbSegmentColor(localGrade));
                break;
            }
        }

        climbState.sprite.drawFastVLine(x, yTop, H - yTop, col);

        // Alpha mask: opaque only where the bar is drawn
        for (int y = yTop; y < H; ++y)
            alphaBuf[y * W + x] = 0xFF;
    }

    // Copy sprite buffer byte-by-byte swapping pairs: LovyanGFX stores RGB565
    // with bytes already swapped for the ILI9488 bus. RGB565A8 expects unswapped
    // RGB565, so undo the hardware swap here.
    const uint8_t *src = (const uint8_t *)climbState.sprite.getBuffer();
    for (int i = 0; i < W * H; ++i)
    {
        climbState.buf[i * 2]     = src[i * 2 + 1];
        climbState.buf[i * 2 + 1] = src[i * 2];
    }

    uint32_t stride = (uint32_t)W * 2;
    lv_draw_buf_init(&climbState.drawBuf, (uint32_t)W, (uint32_t)H,
                     LV_COLOR_FORMAT_RGB565A8, stride,
                     climbState.buf, stride * (uint32_t)H + (uint32_t)W * (uint32_t)H);
    lv_canvas_set_draw_buf(climbCanvas, &climbState.drawBuf);
    lv_obj_invalidate(climbCanvas);
    climbState.profileBuilt = true;
}

/**
 * @brief Draw a white vertical line + ▼ triangle above the bar to mark GPS position.
 *
 * @details Restores the previous marker area (column + triangle), then draws the white
 *          line within the bar and a ▼ triangle in the TRI_MARGIN zone above yTop.
 *
 * @param posX  Canvas column index for the current GPS position.
 * @param yTop  Top row of the profile bar at posX (already offset by TRI_MARGIN).
 */
static void updateClimbMarker(int posX, int yTop)
{
    if (climbCanvas == NULL || climbState.buf == nullptr)
        return;

    int W = climbState.sprite.width();
    int H = climbState.sprite.height();
    if (W <= 0 || H <= 0)
        return;

    const uint8_t *src   = (const uint8_t *)climbState.sprite.getBuffer();
    uint8_t       *alpha = climbState.buf + W * 2 * H;

    auto restorePixel = [&](int x, int y)
    {
        if (x < 0 || x >= W || y < 0 || y >= H)
            return;
        int i = y * W + x;
        climbState.buf[i * 2]     = src[i * 2 + 1];
        climbState.buf[i * 2 + 1] = src[i * 2];
        uint16_t px = ((uint16_t)src[i * 2 + 1] << 8) | src[i * 2];
        alpha[y * W + x] = (px == 0x0000) ? 0x00 : 0xFF;
    };

    // Restore previous column and triangle
    if (climbState.lastPosX >= 0 && climbState.lastPosX < W)
    {
        for (int y = 0; y < H; ++y)
            restorePixel(climbState.lastPosX, y);

        for (int r = 0; r < TRI_ROWS; ++r)
        {
            int y    = climbState.lastYTop - TRI_GAP - TRI_ROWS + r;
            int half = triMask[r] / 2;
            for (int dx = -half; dx <= half; ++dx)
                restorePixel(climbState.lastPosX + dx, y);
        }
    }

    if (posX >= 0 && posX < W)
    {
        // White line inside the bar
        for (int y = 0; y < H; ++y)
        {
            int i = y * W + posX;
            uint16_t px = ((uint16_t)src[i * 2 + 1] << 8) | src[i * 2];
            if (px != 0x0000)
            {
                climbState.buf[i * 2]     = 0xFF;
                climbState.buf[i * 2 + 1] = 0xFF;
                alpha[y * W + posX] = 0xFF;
            }
        }

        // ▼ triangle in the reserved margin above yTop, with TRI_GAP blank rows
        for (int r = 0; r < TRI_ROWS; ++r)
        {
            int y    = yTop - TRI_GAP - TRI_ROWS + r;
            int half = triMask[r] / 2;
            for (int dx = -half; dx <= half; ++dx)
            {
                int tx = posX + dx;
                if (tx < 0 || tx >= W || y < 0 || y >= H)
                    continue;
                int i = y * W + tx;
                climbState.buf[i * 2]     = 0xFF;
                climbState.buf[i * 2 + 1] = 0xFF;
                alpha[y * W + tx]   = 0xFF;
            }
        }

        climbState.lastPosX = posX;
        climbState.lastYTop = yTop;
    }

    lv_obj_invalidate(climbCanvas);
}

/**
 * @brief Observer callback for subject_climb_active — controls overlay visibility only.
 *
 */
static void climbActiveObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (climbOverlay == NULL)
        return;

    if (lv_subject_get_int(&subject_climb_active) == 0)
    {
        lv_obj_add_flag(climbOverlay, LV_OBJ_FLAG_HIDDEN);
        climbState.profileBuilt = false;
        climbState.lastSegStart = -1;
        climbState.lastPosX     = -1;
        climbState.lastYTop     = -1;
    }
    else
        lv_obj_remove_flag(climbOverlay, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Observer callback for subject_climb_idx — updates labels, profile and marker.
 *
 * @details Only called when active==1. Finds the active segment using the same
 *          anticipation window as updatePosition() so buildClimbProfile is invoked
 *          from the first frame the overlay appears, not only once inside the climb.
 */
static void climbIdxObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (climbOverlay == NULL)
        return;
    if (lv_subject_get_int(&subject_climb_active) == 0)
        return;

    int32_t dist      = lv_subject_get_int(&subject_climb_dist);
    int32_t gain      = lv_subject_get_int(&subject_climb_gain);
    int32_t grade10   = lv_subject_get_int(&subject_climb_grade);
    float   grade     = grade10 / 10.0f;
    int32_t activeIdx = lv_subject_get_int(&subject_climb_idx);

    int32_t seg_num   = lv_subject_get_int(&subject_climb_seg);
    int32_t seg_total = lv_subject_get_int(&subject_climb_total);
    int32_t cat       = lv_subject_get_int(&subject_climb_cat);
    int32_t avg10     = lv_subject_get_int(&subject_climb_avg_grade);
    int32_t tot_dist  = lv_subject_get_int(&subject_climb_total_dist);
    int32_t tot_gain  = lv_subject_get_int(&subject_climb_total_gain);
    int32_t appr      = lv_subject_get_int(&subject_climb_approaching);

    lv_label_set_text_fmt(climbTotalDistLabel, "%.1fkm", tot_dist / 1000.0f);
    lv_label_set_text_fmt(climbTotalGainLabel, "%dm D+", tot_gain);
    lv_label_set_text_fmt(climbAvgGradeLabel,  "avg %.1f%%", avg10 / 10.0f);
    lv_label_set_text_fmt(climbSegLabel, "%d/%d", seg_num, seg_total);

    static const char *catStr[] = { "", "HC", "CAT 1", "CAT 2", "CAT 3", "CAT 4" };
    lv_label_set_text_static(climbCatLabel, (cat >= 0 && cat <= 5) ? catStr[cat] : "");

    if (appr)
        lv_label_set_text_fmt(climbDistLabel, LV_SYMBOL_RIGHT " %dm", dist);
    else
        lv_label_set_text_fmt(climbDistLabel, LV_SYMBOL_UP " %dm", dist);
    lv_label_set_text_fmt(climbGainLabel, "%dm D+", gain);
    lv_label_set_text_fmt(climbGradeLabel, "%.1f%%", grade);

    int W = lv_obj_get_width(climbCanvas);
    if (W <= 0)
        return;

    // Same anticipation condition as updatePosition() — covers pre-climb phase too
    const std::vector<ClimbSegment>& segs = navCtx.climbAnalyzer.segments();
    float curDistObs = navCtx.trackData[(int)activeIdx].accumDist;
    const ClimbSegment* seg = nullptr;
    for (const ClimbSegment& s : segs)
    {
        float segStartDist = navCtx.trackData[s.startIdx].accumDist;
        float segEndDist   = navCtx.trackData[s.endIdx].accumDist;
        if (curDistObs <= segEndDist && segStartDist - curDistObs <= CLIMB_ANTICIPATION_M)
        {
            seg = &s;
            break;
        }
    }
    if (seg == nullptr)
        return;

    float preStartDist = navCtx.trackData[seg->startIdx].accumDist - CLIMB_ANTICIPATION_M;
    int startPt = seg->startIdx;
    while (startPt > 0 && navCtx.trackData[startPt - 1].accumDist >= preStartDist)
        --startPt;

    int endPt  = seg->endIdx;
    float dRange = navCtx.trackData[endPt].accumDist - navCtx.trackData[startPt].accumDist;
    float dPos   = curDistObs - navCtx.trackData[startPt].accumDist;
    int posX = (dRange > 0.0f) ? (int)(dPos / dRange * (W - 1)) : 0;
    if (posX < 0)
        posX = 0;
    if (posX >= W)
        posX = W - 1;

    if (!climbState.profileBuilt || seg->startIdx != climbState.lastSegStart)
    {
        climbState.lastPosX = -1;
        climbState.lastYTop = -1;
        buildClimbProfile(startPt, endPt);
        climbState.lastSegStart = seg->startIdx;
    }

    int H = lv_obj_get_height(climbCanvas);
    float curEleObs = navCtx.trackData[(int)activeIdx].ele;
    int yTop = calcYTop(curEleObs, climbState.minEle, climbState.eleRange, H);

    updateClimbMarker(posX, yTop);
}

/**
 * @brief Async callback to delegate nav redrawing to UI thread (Core 1)
 *
 */
static void asyncNavUpdateCb(void * user_data)
{
    if (navTile != NULL)
        lv_obj_send_event(navTile, LV_EVENT_VALUE_CHANGED, NULL);
}

/**
 * @brief Observer callback for nav data updates (Lat, Lon, Heading)
 *
 * @details Triggers nav screen redraws automatically when movement or rotation occurs.
 *          Uses lv_async_call to ensure rendering happens safely on the UI thread.
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void navDataObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (activeTile != NAV)
        return;
    lv_async_call(asyncNavUpdateCb, NULL);
}

/**
 * @brief Observer callback for subject_map_3d — toggles pseudo-3D perspective in real time.
 *
 * @details Synchronizes mapSet.map3D with the subject value, invalidates the tile cache,
 *          and schedules an immediate redraw via lv_async_call.
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void map3dObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    mapSet.map3D = (lv_subject_get_int(subject) != 0);
    if (toggle3DImg != NULL)
        setScaledIcon(toggle3DImg, mapSet.map3D ? toggle3DIconFile : toggle2DIconFile, buttonScale);
    mapView.updateMap();
    triggerMapRedraw();
}

/**
 * @brief Get active tile
 *
 * @details Handles tileview scroll event, updates active tile index, and manages map/widget visibility and bar status.
 *
 * @param event LVGL event pointer.
 */
static void getActTile(lv_event_t *event)
{
    mapView.redrawMap = true;
    if (activeTile == MAP)
    {
        mapView.createMapScrSprites();
        if (mapView.isMapFound)
            showMapWidgets();
        else
            hideMapWidgets();
    }
    if (isBarOpen)
        closeOptionsPanel();
    lv_obj_t *actTile = lv_tileview_get_tile_active(tilesScreen);
    if (actTile == NULL)
        return;
    activeTile = lv_obj_get_x(actTile) / TFT_WIDTH;
    if (activeTile == NAV && navTile != NULL)
        lv_obj_send_event(navTile, LV_EVENT_VALUE_CHANGED, NULL);
}

/**
 * @brief Tile start scrolling event
 *
 * @details Stops map redraws while the tileview scrolls.
 *
 * @param event LVGL event pointer.
 */
static void scrollTile(lv_event_t *event)
{
    mapView.redrawMap = false;
}

/**
 * @brief Asks for a new map frame.
 *
 * @param event LVGL event pointer.
 */
static void updateMap(lv_event_t *event)
{
    triggerMapRedraw();
}

/**
 * @brief Shows or hides the zoom in/out buttons.
 *
 * @param show true to make buttons visible and interactive, false to hide them.
 */
static void setZoomButtonsVisible(bool show)
{
    if (show)
    {
        lv_obj_add_flag(btnZoomOut, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_add_flag(btnZoomIn, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_remove_flag(btnZoomOut, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(btnZoomIn, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_remove_flag(btnZoomOut, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_remove_flag(btnZoomIn, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_add_flag(btnZoomOut, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(btnZoomIn, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Map Tool Bar Event.
 *
 * @details Handles map toolbar visibility toggling, zoom button states, map scrollability, and map centering on GPS.
 *
 * @param event LVGL event pointer.
 */
static void mapToolBarEvent(lv_event_t *event)
{
    showMapToolBar = !showMapToolBar;
    canScrollMap = !canScrollMap;
    isScrollingMap = false;
    if (!showMapToolBar)
    {
        setZoomButtonsVisible(false);
        lv_obj_add_flag(tilesScreen, LV_OBJ_FLAG_SCROLLABLE);
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        mapView.centerOnGps(gpsSnap.latitude, gpsSnap.longitude);
        lv_subject_set_int(&subject_map_state, MAP_MODE_FOLLOW);
        mapView.updateMap();
        lv_subject_set_int(&subject_map_offset_x, mapView.offsetX);
        lv_subject_set_int(&subject_map_offset_y, mapView.offsetY);
        triggerMapRedraw();
    }
    else
    {
        setZoomButtonsVisible(true);
        lv_obj_remove_flag(tilesScreen, LV_OBJ_FLAG_SCROLLABLE);
    }
}

/**
 * @brief Timer callback for map inertia motor.
 *
 * @details Calculates the inertia movement based on velocity and applies friction.
 *          Updates the map position and triggers redrawing.
 */
static void mapInertiaTimerCb(lv_timer_t * t)
{
#if defined(EXTRA_LARGE_SCREEN)
    static uint32_t inertiaTickCount = 0;
    static int64_t inertiaLastTickUs = 0;

    float dt = 20.0f;
    const int64_t tickNowUs = esp_timer_get_time();
    if (inertiaTickCount > 0)
    {
        const uint32_t periodUs = (uint32_t)(tickNowUs - inertiaLastTickUs);
        if (periodUs > 0)
        {
            dt = (float)periodUs / 1000.0f;
            if (dt < MAP_INERTIA_PERIOD_MIN_MS)
                dt = MAP_INERTIA_PERIOD_MIN_MS;
            if (dt > MAP_INERTIA_PERIOD_MAX_MS)
                dt = MAP_INERTIA_PERIOD_MAX_MS;
        }
    }
    inertiaLastTickUs = tickNowUs;
    inertiaTickCount++;
#else
    float dt = 20.0f; // Fixed period defined in createMainScr()
#endif
    if (mapView.velocityX != 0 || mapView.velocityY != 0)
    {
        float dx = mapView.velocityX * dt;
        float dy = mapView.velocityY * dt;
        mapView.scrollMap((int16_t)dx, (int16_t)dy);

        bool renderBusy = mapView.isRendering();
        float currentFriction = renderBusy ? MAP_INERTIA_FRICTION : mapView.friction;
        mapView.velocityX *= currentFriction;
        mapView.velocityY *= currentFriction;

        if (abs(mapView.velocityX) < MAP_INERTIA_VEL_THRESH)
            mapView.velocityX = 0;
        if (abs(mapView.velocityY) < MAP_INERTIA_VEL_THRESH)
            mapView.velocityY = 0;

        lv_subject_set_int(&subject_map_offset_x, mapView.offsetX);
        lv_subject_set_int(&subject_map_offset_y, mapView.offsetY);
    }
    else
    {
#if defined(EXTRA_LARGE_SCREEN)
        inertiaTickCount = 0;
#endif
        lv_timer_pause(t);
        triggerMapRedraw();
        lv_subject_set_int(&subject_map_state, MAP_MODE_MANUAL);
    }
}

/**
 * @brief Scroll Map Event.
 *
 * @details Handles map scrolling gestures, updating the map view position and calculating
 *          real-time velocity (px/ms) for inertial movement.
 *
 * @param event LVGL event pointer.
 */
static void scrollMapEvent(lv_event_t *event)
{
    extern volatile bool twoFingerGesture;
    lv_obj_t *target = (lv_obj_t *)lv_event_get_target(event);
    if (target == btnZoomIn || target == btnZoomOut)
        return;
    if (canScrollMap)
    {
        lv_event_code_t code = lv_event_get_code(event);
        if (twoFingerGesture && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST)
            return;
        lv_indev_t * indev = lv_event_get_indev(event);
        lv_point_t p;

        switch (code)
        {
            case LV_EVENT_PRESSED:
                lv_indev_get_point(indev, &p);
                scrollState.last_x      = p.x;
                scrollState.last_y      = p.y;
                scrollState.last_time   = millisIDF();
                scrollState.dragStarted = false;
                isScrollingMap = true;
                mapView.velocityX = 0;
                mapView.velocityY = 0;
                lv_subject_set_int(&subject_map_state, MAP_MODE_MANUAL);
                if (mapInertiaTimer != NULL)
                    lv_timer_pause(mapInertiaTimer);
                break;

            case LV_EVENT_PRESSING:
            {
                lv_indev_get_point(indev, &p);
                uint32_t current_time = millisIDF();
                int dx = p.x - scrollState.last_x;
                int dy = p.y - scrollState.last_y;
                uint32_t dt = current_time - scrollState.last_time;

                if (!scrollState.dragStarted)
                {
                    if (abs(dx) > MAP_DRAG_START_PX || abs(dy) > MAP_DRAG_START_PX)
                        scrollState.dragStarted = true;
                }

                if (scrollState.dragStarted && dt > 0)
                {
                    mapView.scrollMap(-dx, -dy);
                    mapView.velocityX = mapView.velocityX * (1.0f - MAP_VELOCITY_WEIGHT) + (-(float)dx / (float)dt) * MAP_VELOCITY_WEIGHT;
                    mapView.velocityY = mapView.velocityY * (1.0f - MAP_VELOCITY_WEIGHT) + (-(float)dy / (float)dt) * MAP_VELOCITY_WEIGHT;
                    scrollState.last_x    = p.x;
                    scrollState.last_y    = p.y;
                    scrollState.last_time = current_time;
                    lv_subject_set_int(&subject_map_offset_x, mapView.offsetX);
                    lv_subject_set_int(&subject_map_offset_y, mapView.offsetY);
                }
                break;
            }
            case LV_EVENT_RELEASED:
            case LV_EVENT_PRESS_LOST:
                isScrollingMap = false;
                scrollState.dragStarted = false;
                if (abs(mapView.velocityX) > MAP_INERTIA_VEL_THRESH || abs(mapView.velocityY) > MAP_INERTIA_VEL_THRESH)
                {
                    lv_subject_set_int(&subject_map_state, MAP_MODE_INERTIA);
                    if (mapInertiaTimer != NULL)
                        lv_timer_resume(mapInertiaTimer);
                }
                else
                {
                    mapView.velocityX = 0;
                    mapView.velocityY = 0;
                    triggerMapRedraw();
                }
                break;
            default: 
                break;
        }
    }
}

/**
 * @brief Marks the place under a long press: draws the flag there and shows its buttons.
 *
 * @details Not in the 3D view, without a map or without an SD card to save it. A drag or a second finger cancel it.
 *
 * @param event LVGL event (LV_EVENT_PRESSED or LV_EVENT_LONG_PRESSED).
 */
static void markPlaceEvent(lv_event_t *event)
{
    extern volatile bool twoFingerGesture;
    static lv_point_t start;
    lv_point_t p;
    lv_indev_get_point(lv_event_get_indev(event), &p);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED)
    {
        start = p;
        return;
    }

    if (twoFingerGesture || scrollState.dragStarted || abs(p.x - start.x) > MAP_DRAG_START_PX || abs(p.y - start.y) > MAP_DRAG_START_PX)
        return;
    if (!mapView.isMapFound || mapView.is3DActive() || !storage.getSdLoaded())
        return;

    lv_area_t area;
    lv_obj_get_coords(mapTile, &area);
    mapView.framePlace(p.x - area.x1, p.y - area.y1, mapView.markLat, mapView.markLon);
    mapView.hasMark = true;
    lv_obj_remove_flag(markButtons, LV_OBJ_FLAG_HIDDEN);
    mapView.redrawMap = true;
    triggerMapRedraw();
}

/**
 * @brief Saves or discards the marked place. To save it, it asks for the name.
 *
 * @param event LVGL event, with a user data that is not null in the button that saves.
 */
static void markButtonEvent(lv_event_t *event)
{
    removeMapMark();
    if (lv_event_get_user_data(event) == NULL)
        return;
    addWpt.lat = mapView.markLat;
    addWpt.lon = mapView.markLon;
    addWpt.ele = NAN;
    askWaypointName(WPT_MARK);
}

/**
 * @brief Creates the two hidden buttons of the marked place, between the zoom and the compass.
 *
 * @param parent Map tile.
 */
static void createMarkButtons(lv_obj_t *parent)
{
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    const int size = (int)(50 * scaleBut);
#else
    const int size = 50;
#endif
    const int gap = size / 10;
    markButtons = lv_obj_create(parent);
    lv_obj_remove_style_all(markButtons);
    lv_obj_set_size(markButtons, 2 * size + gap, size);
    lv_obj_align(markButtons, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_flag(markButtons, LV_OBJ_FLAG_HIDDEN);
    for (bool save : {true, false})
    {
        lv_obj_t *button = lv_obj_create(markButtons);
        lv_obj_set_size(button, size, size);
        lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_style(button, &styleMapWidget, 0);
        lv_obj_align(button, save ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_event_cb(button, markButtonEvent, LV_EVENT_CLICKED, save ? button : NULL);
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text_static(label, save ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_font(label, fontLarge, 0);
        lv_obj_set_style_text_color(label, lv_palette_main(save ? LV_PALETTE_GREEN : LV_PALETTE_RED), 0);
        lv_obj_center(label);
    }
}

/**
 * @brief Zoom Event Toolbar.
 *
 * @details Handles zoom in/out toolbar events, updates zoom level, manages map position, and refreshes the map
 *
 * @param event LVGL event pointer.
 */
static void zoomEvent(lv_event_t *event)
{
    lv_event_stop_bubbling(event);
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_current_target(event);
    if (obj == btnZoomIn)
        zoom = stepMapZoom(zoom, true);
    else if (obj == btnZoomOut)
        zoom = stepMapZoom(zoom, false);

    mapView.velocityX = 0;
    mapView.velocityY = 0;
    if (mapInertiaTimer != NULL)
        lv_timer_pause(mapInertiaTimer);
    mapView.updateMap();
    lv_subject_set_int(&subject_map_offset_x, mapView.offsetX);
    lv_subject_set_int(&subject_map_offset_y, mapView.offsetY);
    triggerMapRedraw();
    lv_label_set_text_fmt(zoomLabel, "%2d", zoom);
}

/**
 * @brief Handles navigation waypoint screen updates 
 *
 * @param event LVGL event pointer.
 */
static void updateNavEvent(lv_event_t *event)
{
    const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
    int wptDistance = (int)calcDist(gpsSnap.latitude, gpsSnap.longitude, navCtx.routeDstLat, navCtx.routeDstLon);
    char distText[12];
    const char *distUnit = formatDistance(wptDistance, distText, sizeof(distText));
    lv_label_set_text_fmt(distNav, "%s %s", distText, distUnit);
    if (wptDistance <= ARRIVAL_DIST_M)
    {
        LV_IMG_DECLARE(navfinish);
        lv_image_set_src(arrowNav, &navfinish);
        lv_image_set_rotation(arrowNav, 0);
    }
    else
    {
        // Without a valid compass its heading is stale: the course of the GPS is still good
        const bool staleCompass = mapSet.mapRotationComp && lv_subject_get_int(&subject_compass_valid) == 0;
        float navHeading = staleCompass ? (float)gpsSnap.heading : (float)lv_subject_get_int(&subject_heading);
        float wptCourse = calcCourse(gpsSnap.latitude, gpsSnap.longitude, navCtx.routeDstLat, navCtx.routeDstLon) - navHeading;
        LV_IMG_DECLARE(navup);
        if (lv_image_get_src(arrowNav) != &navup)
            lv_image_set_src(arrowNav, &navup);
        lv_image_set_rotation(arrowNav, (wptCourse * 10));
    }
}

/**
 * @brief Report the map image as covering the area it fully contains.
 *
 * @details lv_image inherits NOT_COVER from its transparent background, so LVGL always drew the tileview
 *          underneath. The map buffer is opaque RGB565 and never rotated or scaled.
 *
 * @param e LVGL event (LV_EVENT_COVER_CHECK).
 */
static void mapImageCoverCheckEvent(lv_event_t *e)
{
    lv_cover_check_info_t *info = (lv_cover_check_info_t *)lv_event_get_param(e);
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_current_target(e);

    if (info->res == LV_COVER_RES_MASKED)
        return;
    if (lv_area_is_in(info->area, &obj->coords, 0))
        info->res = LV_COVER_RES_COVER;
}

/**
 * @brief Create Image for Map.
 *
 * @details Initializes and creates the image object for rendering the map on the specified screen.
 *
 * @param screen Pointer to the LVGL screen object.
 */
static void createMapImage(_lv_obj_t *screen)
{
    mapImage = lv_image_create(screen);
    lv_obj_set_scrollbar_mode(mapImage, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(mapImage, LV_OBJ_FLAG_FLOATING);

    // Initialize Image Descriptor for LVGL 9
    map_img_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    map_img_dsc.header.cf = LV_COLOR_FORMAT_RGB565_SWAPPED;
    map_img_dsc.header.flags = 0;
    map_img_dsc.header.w = mapView.mapScrWidth;
    map_img_dsc.header.h = mapView.mapScrHeight;
    map_img_dsc.header.stride = mapView.mapScrWidth * 2;
    map_img_dsc.data_size = mapView.mapScrWidth * mapView.mapScrHeight * 2;
    map_img_dsc.data = (const uint8_t *)mapView.mapBuffer;

    lv_image_set_src(mapImage, &map_img_dsc);
    lv_obj_add_event_cb(mapImage, mapImageCoverCheckEvent, LV_EVENT_COVER_CHECK, NULL);
}

/**
 * @brief Clear the overlay pointer once LVGL has actually destroyed it.
 *
 * @param e LVGL event (LV_EVENT_DELETE).
 */
static void summaryDeleteEvent(lv_event_t *e)
{
    summaryOverlay = nullptr;
}

/**
 * @brief Close the summary overlay when the user taps OK.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void summaryOkEvent(lv_event_t *e)
{
    if (summaryOverlay == nullptr || !lv_obj_is_valid(summaryOverlay))
        return;

    if (lv_obj_has_flag(summaryOverlay, LV_OBJ_FLAG_HIDDEN))
        return;

    lv_obj_add_flag(summaryOverlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete_async(summaryOverlay);
}

/**
 * @brief Display the post-recording summary overlay.
 *
 * @details Shows distance, total time, moving time, speeds, elevation and
 *          the GPX filename. Must be called while lvgl_mutex is held.
 */
static void showLoggerSummary()
{
    if (summaryOverlay != nullptr)
        return;

    const LoggerStats& s = gpxLogger.stats();

    summaryOverlay = lv_obj_create(lv_screen_active());
    lv_obj_set_size(summaryOverlay, TFT_WIDTH, TFT_HEIGHT);
    lv_obj_set_pos(summaryOverlay, 0, 0);
    lv_obj_add_flag(summaryOverlay, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(summaryOverlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(summaryOverlay, LV_OPA_70, 0);
    lv_obj_set_style_border_width(summaryOverlay, 0, 0);
    lv_obj_remove_flag(summaryOverlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(summaryOverlay, summaryDeleteEvent, LV_EVENT_DELETE, nullptr);

    lv_obj_t *card = lv_obj_create(summaryOverlay);
    lv_obj_set_size(card, TFT_WIDTH - 20, TFT_HEIGHT - 50);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_make(25, 25, 25), 0);
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_set_style_pad_all(card, (int)(10 * scale), 0);
#else
    lv_obj_set_style_pad_all(card, 10, 0);
#endif
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, LV_SYMBOL_OK " Track saved");
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_set_style_text_font(title, fontLarge, 0);
#elif defined(LARGE_SCREEN)
    lv_obj_set_style_text_font(title, fontLarge, 0);
#else
    lv_obj_set_style_text_font(title, fontMedium, 0);
#endif
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 0);

    char buf[128];
    char vbuf[24];
    int  y;
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    y = (int)(35 * scale);
#else
    y = 30;
#endif

    auto addRow = [&](const char *label, const char *val)
    {
        lv_obj_t *lbl = lv_label_create(card);
        snprintf(buf, sizeof(buf), "%s  %s", label, val);
        lv_label_set_text(lbl, buf);
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        lv_obj_set_style_text_font(lbl, fontDefault, 0);
#elif defined(LARGE_SCREEN)
        lv_obj_set_style_text_font(lbl, fontDefault, 0);
#else
        lv_obj_set_style_text_font(lbl, fontSmall, 0);
#endif
        lv_obj_set_pos(lbl, 0, y);
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        y += (int)(20 * scale);
#else
        y += 18;
#endif
    };

    if (s.totalDistM >= 1000.0f)
    {
        snprintf(vbuf, sizeof(vbuf), "%.2f", s.totalDistM / 1000.0f);
        char tmp[24]; snprintf(tmp, sizeof(tmp), "%s km", vbuf);
        addRow("Distance:", tmp);
    }
    else
    {
        snprintf(vbuf, sizeof(vbuf), "%d m", (int)s.totalDistM);
        addRow("Distance:", vbuf);
    }

    snprintf(vbuf, sizeof(vbuf), "%02u:%02u", s.totalTimeSec / 60, s.totalTimeSec % 60);
    addRow("Total time:", vbuf);

    snprintf(vbuf, sizeof(vbuf), "%02u:%02u", s.movingTimeSec / 60, s.movingTimeSec % 60);
    addRow("Moving time:", vbuf);

    {
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "%.1f", s.maxSpeedKmh);
        snprintf(vbuf, sizeof(vbuf), "%s km/h", tmp);
    }
    addRow("Max speed:", vbuf);

    {
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "%.1f", s.avgSpeedKmh);
        snprintf(vbuf, sizeof(vbuf), "%s km/h", tmp);
    }
    addRow("Avg speed:", vbuf);

    snprintf(vbuf, sizeof(vbuf), "+%dm / -%dm", (int)s.gainPos, (int)s.gainNeg);
    addRow("Elevation:", vbuf);

    snprintf(vbuf, sizeof(vbuf), "%lu pts", (unsigned long)s.numPoints);
    addRow("Points:", vbuf);

    const char *fn    = s.filename;
    const char *slash = strrchr(fn, '/');
    addRow("File:", slash ? slash + 1 : fn);

    lv_obj_t *btnOk = lv_button_create(card);
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_set_size(btnOk, (int)(80 * scaleBut), (int)(35 * scaleBut));
#else
    lv_obj_set_size(btnOk, 80, 35);
#endif
    lv_obj_align(btnOk, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_t *lblOk = lv_label_create(btnOk);
    lv_label_set_text(lblOk, "OK");
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_set_style_text_font(lblOk, fontDefault, 0);
#endif
    lv_obj_center(lblOk);
    lv_obj_add_event_cb(btnOk, summaryOkEvent, LV_EVENT_CLICKED, nullptr);
}

/**
 * @brief Handle REC button click: toggle recording and update UI labels.
 *
 * @details While navigating the button on the map opens the menu, whose record row lands here too.
 *
 * @param e LVGL event (LV_EVENT_CLICKED).
 */
static void recBtnEvent(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED)
        return;

    if (isNavigating() && lv_event_get_current_target(e) == btnRec)
    {
        showNavMenu(btnRec);
        return;
    }

    LoggerState st = gpxLogger.state();
    if (st == LoggerState::IDLE)
    {
        gpxLogger.start();
        lv_obj_add_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lblRec, LV_SYMBOL_STOP);
        lv_obj_remove_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(btnRec, lv_color_make(200, 0, 0), 0);
    }
    else
    {
        gpxLogger.stop();
        lv_obj_remove_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(btnRec, lv_color_make(50, 50, 50), 0);
        showLoggerSummary();
    }
}

/**
 * @brief 500 ms timer: blink the REC button and refresh the HUD label.
 *
 * @param t LVGL timer handle.
 */
static void recTimerCb(lv_timer_t *t)
{
    if (btnRec == nullptr)
        return;

    LoggerState st = gpxLogger.state();
    const bool navigating = isNavigating();

    if (!storage.getSdLoaded() && st == LoggerState::IDLE && !navigating)
    {
        lv_obj_add_flag(btnRec, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    recBlinkOn = !recBlinkOn;

    if (lv_obj_has_flag(btnRec, LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(btnRec, LV_OBJ_FLAG_HIDDEN);

    if (st == LoggerState::IDLE && navigating)
    {
        // An arrow, because it opens the menu; painted once, not on every tick
        if (lv_obj_has_flag(lblRec, LV_OBJ_FLAG_HIDDEN) || strcmp(lv_label_get_text(lblRec), LV_SYMBOL_GPS) != 0)
        {
            lv_obj_add_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(lblRec, LV_SYMBOL_GPS);
            lv_obj_remove_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(btnRec, lv_color_make(50, 50, 50), 0);
        }
    }
    else if (st == LoggerState::IDLE)
    {
        lv_obj_remove_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(btnRec, lv_color_make(50, 50, 50), 0);
    }
    else if (st == LoggerState::RECORDING)
    {
        lv_obj_add_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lblRec, LV_SYMBOL_STOP);
        lv_obj_remove_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(btnRec,
            recBlinkOn ? lv_color_make(200, 0, 0) : lv_color_make(80, 0, 0), 0);
    }
    else
    {
        lv_obj_add_flag(circleRec, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lblRec, LV_SYMBOL_STOP);
        lv_obj_remove_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(btnRec, lv_color_make(200, 120, 0), 0);
    }

    if (recBlinkOn && recHud != nullptr)
    {
        if (st != LoggerState::IDLE)
        {
            lv_obj_remove_flag(recHud, LV_OBJ_FLAG_HIDDEN);
            float    dist   = gpxLogger.stats().totalDistM;
            int32_t  gain   = gpxLogger.stats().gainPos;
            float    grade  = gpxLogger.currentGrade();
            uint32_t movMs  = gpxLogger.movingElapsedMs();
            uint32_t movMin = (movMs / 1000) / 60;
            uint32_t movSec = (movMs / 1000) % 60;
            const char *arrow = (grade > 0.5f) ? LV_SYMBOL_UP : (grade < -0.5f) ? LV_SYMBOL_DOWN : "";
            char gradeBuf[8];
            snprintf(gradeBuf, sizeof(gradeBuf), "%.1f", grade < 0.0f ? -grade : grade);
            const char *g = gradeBuf;
            char buf[80];
            if (dist >= 1000.0f)
            {
                char dbuf[12]; snprintf(dbuf, sizeof(dbuf), "%.1f", dist / 1000.0f);
                const char *p = dbuf;
                snprintf(buf, sizeof(buf), LV_SYMBOL_GPS " %skm  %02lu:%02lu\n" LV_SYMBOL_UP " %ldm  %s%s%%",
                    p, (unsigned long)movMin, (unsigned long)movSec, (long)gain, arrow, g);
            }
            else
                snprintf(buf, sizeof(buf), LV_SYMBOL_GPS " %dm  %02lu:%02lu\n" LV_SYMBOL_UP " %ldm  %s%s%%",
                    (int)dist, (unsigned long)movMin, (unsigned long)movSec, (long)gain, arrow, g);
            lv_label_set_text(recHud, buf);
        }
        else
            lv_obj_add_flag(recHud, LV_OBJ_FLAG_HIDDEN);
    }

    if (recHud != nullptr && !lv_obj_has_flag(recHud, LV_OBJ_FLAG_HIDDEN))
    {
        lv_obj_update_layout(recHud);
        const bool climbing = !lv_obj_has_flag(climbOverlay, LV_OBJ_FLAG_HIDDEN);
        const int32_t climbTop = lv_obj_get_y(climbOverlay) - lv_obj_get_height(recHud) - (int)(5 * scale);
        lv_obj_set_y(recHud, climbing ? LV_MIN(recHudY, climbTop) : recHudY);
    }
}

/**
 * @brief Create Main Screen.
 *
 * @details Initializes and configures the main screen and its tiles, widgets, and event callbacks 
 */
void createMainScr()
{
    mainScreen = lv_obj_create(NULL);
    lv_obj_remove_flag(mainScreen, LV_OBJ_FLAG_SCROLLABLE);
    tilesScreen = lv_tileview_create(mainScreen);
    compassTile = lv_tileview_add_tile(tilesScreen, 0, 0, LV_DIR_RIGHT);
    mapTile = lv_tileview_add_tile(tilesScreen, 1, 0, (lv_dir_t)(LV_DIR_LEFT | LV_DIR_RIGHT));
    lv_obj_remove_flag(mapTile, LV_OBJ_FLAG_SCROLLABLE);
    navTile = lv_tileview_add_tile(tilesScreen, 2, 0, (lv_dir_t)(LV_DIR_LEFT | LV_DIR_RIGHT));
    lv_obj_add_flag(navTile, LV_OBJ_FLAG_HIDDEN);
    // The satellite tile keeps a right swipe only when the NMEA debug tile exists.
    lv_dir_t satTileDir = nmeaDebugTileEnabled ? (lv_dir_t)(LV_DIR_LEFT | LV_DIR_RIGHT) : LV_DIR_LEFT;
    satTrackTile = lv_tileview_add_tile(tilesScreen, 3, 0, satTileDir);
    if (nmeaDebugTileEnabled)
        nmeaDebugTile = lv_tileview_add_tile(tilesScreen, 4, 0, LV_DIR_LEFT);
    lv_obj_set_size(tilesScreen, TFT_WIDTH, TFT_HEIGHT - 25);
    lv_obj_set_pos(tilesScreen, 0, 25);
    lv_obj_add_style(tilesScreen, &styleScrollbarWhite, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(tilesScreen, getActTile, LV_EVENT_SCROLL_END, NULL);
    lv_obj_add_event_cb(tilesScreen, scrollTile, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(tilesScreen, getActTile, LV_EVENT_SCROLL, NULL);
    compassWidget(compassTile);
    positionWidget(compassTile);
    altitudeWidget(compassTile);
    speedWidget(compassTile);
    sunWidget(compassTile);
    // mainScreen never destroyed — manual observer intentional (updateCompassScr targets two labels, no single obj)
    lv_subject_add_observer(&subject_sunrise, updateCompassScr, NULL);
    createMapImage(mapTile);
    navArrowWidget(mapTile);
    mapZoomWidget(mapTile);
    mapSpeedWidget(mapTile);
    mapCompassWidget(mapTile);
    mapScaleWidget(mapTile);
    turnByTurnWidget(mapTile);
    climbWidget(mapTile);
    lv_subject_add_observer_obj(&subject_climb_active, climbActiveObserverCb, climbOverlay, NULL);
    lv_subject_add_observer_obj(&subject_climb_idx,    climbIdxObserverCb,    climbOverlay, NULL);
    lv_subject_add_observer_obj(&subject_heading, mapHeadingObserverCb, mapTile, NULL);
    lv_subject_add_observer_obj(&subject_lat, mapPositionObserverCb, mapTile, NULL);
    lv_subject_add_observer_obj(&subject_lon, mapPositionObserverCb, mapTile, NULL);
    btnZoomOut = lv_image_create(mapTile);
    setScaledIcon(btnZoomOut, zoomOutIconFile, buttonScale);
    lv_obj_update_layout(btnZoomOut);
    lv_obj_set_size(btnZoomOut,  48 * scaleBut, 48 * scaleBut);
    lv_obj_remove_flag(btnZoomOut, LV_OBJ_FLAG_SCROLLABLE);
    btnZoomIn = lv_image_create(mapTile);
    setScaledIcon(btnZoomIn, zoomInIconFile, buttonScale);
    lv_obj_update_layout(btnZoomIn);
    lv_obj_set_size(btnZoomIn,  48 * scaleBut, 48 * scaleBut);
    lv_obj_remove_flag(btnZoomIn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(btnZoomOut, 10, mapView.mapScrHeight - toolBarOffset);
    lv_obj_set_pos(btnZoomIn, 10, mapView.mapScrHeight - (toolBarOffset + toolBarSpace));
    if (!showMapToolBar)
    {
        lv_obj_remove_flag(btnZoomOut, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_remove_flag(btnZoomIn, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_add_flag(btnZoomOut, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(btnZoomIn, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(btnZoomOut, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_add_flag(btnZoomIn, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_remove_flag(btnZoomOut, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(btnZoomIn, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_event_cb(mapTile, updateMap, LV_EVENT_VALUE_CHANGED, NULL);
    lv_subject_add_observer_obj(&subject_map_offset_x, mapOffsetObserverCb, mapTile, NULL);
    lv_subject_add_observer_obj(&subject_map_offset_y, mapOffsetObserverCb, mapTile, NULL);
    DOUBLE_TOUCH_EVENT = lv_event_register_id();
    lv_obj_add_event_cb(mapTile, mapToolBarEvent, (lv_event_code_t)DOUBLE_TOUCH_EVENT, NULL);
    lv_obj_add_event_cb(mapTile, scrollMapEvent, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(mapTile, markPlaceEvent, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(mapTile, markPlaceEvent, LV_EVENT_LONG_PRESSED, NULL);
    createMarkButtons(mapTile);
    lv_obj_add_event_cb(btnZoomOut, zoomEvent, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(btnZoomIn, zoomEvent, LV_EVENT_CLICKED, NULL);
    navigationScr(navTile);
    lv_subject_add_observer_obj(&subject_lat, navDataObserverCb, navTile, NULL);
    lv_subject_add_observer_obj(&subject_lon, navDataObserverCb, navTile, NULL);
    lv_subject_add_observer_obj(&subject_heading, navDataObserverCb, navTile, NULL);
    lv_obj_add_event_cb(navTile, updateNavEvent, LV_EVENT_VALUE_CHANGED, NULL);
    btnToggle3D = lv_obj_create(mapTile);
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_set_size(btnToggle3D, (int)(60 * scaleBut), (int)(60 * scaleBut));
#else
    lv_obj_set_size(btnToggle3D, 60, 60);
#endif
    lv_obj_remove_flag(btnToggle3D, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_style(btnToggle3D, &styleMapWidget, 0);
    lv_obj_add_flag(btnToggle3D, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_FLOATING));
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    lv_obj_align(btnToggle3D, LV_ALIGN_TOP_RIGHT, 0, (int)(170 * scale));
#else
    lv_obj_align(btnToggle3D, LV_ALIGN_TOP_RIGHT, 0, 170);
#endif
    toggle3DImg = lv_image_create(btnToggle3D);
    lv_obj_center(toggle3DImg);
    lv_obj_add_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(btnToggle3D, toggle3DEvent, LV_EVENT_CLICKED, NULL);
    lv_subject_set_int(&subject_map_3d, mapSet.map3D ? 1 : 0);
    lv_subject_add_observer_obj(&subject_map_3d, map3dObserverCb, mapTile, NULL);
    satelliteScr(satTrackTile);
    if (nmeaDebugTileEnabled)
        nmeaDebugScr(nmeaDebugTile);
    // timer is permanent — mainScreen is never destroyed
    mapInertiaTimer = lv_timer_create(mapInertiaTimerCb, 20, NULL);
    lv_timer_pause(mapInertiaTimer);

    // ── GPX Logger REC button ─────────────────────────────────────────────
    if (storage.getSdLoaded())
    {
        btnRec = lv_obj_create(mapTile);
    #if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        lv_obj_set_size(btnRec, (int)(50 * scaleBut), (int)(50 * scaleBut));
    #else
        lv_obj_set_size(btnRec, 50, 50);
    #endif
        lv_obj_remove_flag(btnRec, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_style(btnRec, &styleMapWidget, 0);
        lv_obj_add_flag(btnRec, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_FLOATING));
    #if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        lv_obj_align_to(btnRec, zoomWidget, LV_ALIGN_OUT_BOTTOM_MID, 0, (int)(5 * scaleBut));
    #else
        lv_obj_align_to(btnRec, zoomWidget, LV_ALIGN_OUT_BOTTOM_MID, 0, 5);
    #endif
        lv_obj_set_style_bg_color(btnRec, lv_color_make(50, 50, 50), 0);
        circleRec = lv_obj_create(btnRec);
    #if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        lv_obj_set_size(circleRec, (int)(16 * scaleBut), (int)(16 * scaleBut));
    #else
        lv_obj_set_size(circleRec, 16, 16);
    #endif
        lv_obj_set_style_radius(circleRec, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(circleRec, lv_color_make(200, 0, 0), 0);
        lv_obj_set_style_bg_opa(circleRec, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(circleRec, 0, 0);
        lv_obj_remove_flag(circleRec, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
        lv_obj_center(circleRec);
        lblRec = lv_label_create(btnRec);
        lv_label_set_text(lblRec, LV_SYMBOL_STOP);
        lv_obj_set_style_text_font(lblRec, fontLarge, 0);
        lv_obj_center(lblRec);
        lv_obj_add_flag(lblRec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(btnRec, recBtnEvent, LV_EVENT_CLICKED, nullptr);
        createNavDialogs(recBtnEvent);

        recHud = lv_label_create(mapTile);
        lv_label_set_text(recHud, "");
        lv_obj_add_style(recHud, &styleMapWidget, 0);
        lv_obj_set_style_text_font(recHud, fontMedium, 0);
        lv_obj_set_style_text_color(recHud, lv_color_white(), 0);
        lv_obj_add_flag(recHud, (lv_obj_flag_t)(LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_HIDDEN));
    #if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
        lv_obj_align_to(recHud, mapSpeed, LV_ALIGN_OUT_TOP_LEFT, 0, (int)(-25 * scale));
    #else
        lv_obj_align_to(recHud, mapSpeed, LV_ALIGN_OUT_TOP_LEFT, 0, -25);
    #endif
        lv_obj_update_layout(recHud);
        recHudY = lv_obj_get_y(recHud);

        recTimer = lv_timer_create(recTimerCb, 500, nullptr);

        gpxLogger.init();
    }

    #ifdef BOARD_HAS_PSRAM
        #ifdef TDECK_ESP32S3
            createSatRadar(constMsg);
            lv_obj_align(satRadar, LV_ALIGN_CENTER, 0, 0);
        #endif
    #endif
    if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
    {
        lv_subject_set_int(&subject_lat, (int32_t)(gps.getLat() * 1000000.0f));
        lv_subject_set_int(&subject_lon, (int32_t)(gps.getLon() * 1000000.0f));
        xSemaphoreGive(lvgl_mutex);
    }
}
