/**
 * @file gpxScr.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - GPX list screen
 * @version 0.4.0
 * @date 2026-12
 */

#include "gpxScr.hpp"
#include "lvglSubjects.hpp"
#include "router.hpp"
#include "navContext.hpp"
#include "gps.hpp"
#include "gpsMath.hpp"
#include "display.hpp"
#include "navDialogs.hpp"
#include <new>
#include <string>

static const char *TAG = "GPXSCREEN";
static constexpr uint32_t ROUTE_PENDING_CHECK_MS = 500; /**< Period of the check that starts the route after a restart (ms) */
static constexpr int LIST_ROW_PAD = 15; /**< Space above and below the text of each row of the list (px) */

extern Maps mapView;
extern Gps gps;
extern wayPoint loadWpt;
extern bool isWaypointOpt;
extern bool isTrackOpt;
bool gpxWaypoint = false;
bool gpxTrack = false;
bool isTrackLoaded = false;

lv_obj_t *listGPXScreen;                /**< Add Waypoint screen */
static bool longPressHandled = false;   /**< Guard to prevent repeated long-press action per gesture */
static lv_obj_t *listHeader;            /**< First row of the list, which stays in place when it scrolls */
static std::string pendingName;         /**< Entry waiting for the user to accept replacing the navigation */

/**
 * @brief Sets the waypoint to follow: its mark on the map, the guidance panel and the navigation state.
 *
 * @param lat  Latitude in degrees.
 * @param lon  Longitude in degrees.
 * @param name Name of the waypoint.
 */
static void setDestination(float lat, float lon, const char *name)
{
    LV_IMG_DECLARE(navup);
    lv_image_set_src(arrowNav, &navup);

    lv_obj_remove_flag(navTile, LV_OBJ_FLAG_HIDDEN);
    if (mapView.has3D())
        lv_obj_remove_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);

    lv_label_set_text_fmt(latNav, "%s", latFormatString(lat));
    lv_label_set_text_fmt(lonNav, "%s", lonFormatString(lon));
    lv_label_set_text_fmt(nameNav, "%s", name);

    mapView.setWaypoint(lat, lon);
    mapView.updateMap();

    navCtx.routeDstLat = lat;
    navCtx.routeDstLon = lon;
    snprintf(navCtx.destName, sizeof(navCtx.destName), "%s", name);
    navCtx.trkNavActive.store(false);
    navCtx.wptNavActive.store(true);
}

/**
 * @brief Asks for the route to the restored destination, once, when there is a position to start from.
 *
 * @details Without a GPS fix the position is the default one, so it waits for it. The simulation starts from the default
 *          position. It gives up when the navigation ends, or when there is already a route or a track.
 *
 * @param timer LVGL timer handle.
 */
static void routeToDestinationCb(lv_timer_t *timer)
{
    const bool pending = navCtx.wptNavActive.load() && !isTrackLoaded;
    if (pending && (!isMainScreen || !(navSet.simNavigation || gps.getSnapshot().fixed)))
        return;

    lv_timer_delete(timer);
    if (pending)
    {
        lv_subject_set_int(&subject_rerouting, 1);
        navCtx.rerouteRequested.store(true);
    }
}

/**
 * @brief Goes back to the destination saved before the restart and leaves its route pending.
 *
 * @details Without an SD card, or with a map that cannot be read, it stays saved and is not shown. It is only forgotten
 *          when the map has been read and does not cover it. Runs before the GUI task starts.
 */
void restoreDestination()
{
    float lat = 0.0f;
    float lon = 0.0f;
    String name;
    if (!storage.getSdLoaded() || !loadDestination(lat, lon, name))
        return;

    const MapCoverage coverage = mapView.coverageAt(lat, lon);
    if (coverage == MapCoverage::Covered)
    {
        setDestination(lat, lon, name.c_str());
        lv_timer_create(routeToDestinationCb, ROUTE_PENDING_CHECK_MS, NULL);
    }
    else if (coverage == MapCoverage::Missing)
        clearDestination();
}

/**
 * @brief Loads a GPX waypoint or track from the selected file.
 *
 * @param gpx    Initialised GPXParser for the selected file.
 * @param gpxName Name of the selected entry (without icon prefix).
 */
static void handleGpxLoad(GPXParser &gpx, const char *gpxName)
{
    showMsg(LV_SYMBOL_DOWNLOAD, " Loading data...", false);
    if (gpxWaypoint)
    {
        releaseWaypoint(loadWpt);
        loadWpt = gpx.getWaypointInfo(gpxName);

        if (loadWpt.lat != 0 && loadWpt.lon != 0)
        {
            xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
            isTrackLoaded = false;
            navCtx.trackData.clear();
            navCtx.trackData.shrink_to_fit();
            navCtx.trackIndex.clear();
            navCtx.climbAnalyzer.clear();
            lv_subject_set_int(&subject_climb_active, 0);
            navCtx.navState = NavState{};
            resetNavigationUI();
            xSemaphoreGive(navCtx.routeMutex);

            setDestination(loadWpt.lat, loadWpt.lon, loadWpt.name);
            saveDestination(loadWpt.lat, loadWpt.lon, loadWpt.name);
            lv_subject_set_int(&subject_rerouting, 1);
            navCtx.rerouteRequested.store(true);

            lv_obj_send_event(mapTile, LV_EVENT_REFRESH, NULL);
        }
        else
        {
            lv_obj_add_flag(navTile, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (gpxTrack)
    {
        // Map before route: the render task takes them in this order when it draws the track.
        const bool mapHeld = mapView.lendRouteMemory();
        xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
        isTrackLoaded = false;
        navCtx.wptNavActive.store(false);
        navCtx.trackData.clear();
        navCtx.trackData.shrink_to_fit();
        navCtx.navState = NavState{};
        gps.resetSimulation();
        resetNavigationUI();
        navCtx.climbAnalyzer.clear();
        lv_subject_set_int(&subject_climb_active, 0);
        gpx.loadTrack(navCtx.trackData);

        size_t gpxStartIdx = 0;
        if (!navCtx.trackData.empty())
        {
            const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
            float distToStart = calcDist(gpsSnap.latitude, gpsSnap.longitude,
                                         navCtx.trackData[0].lat, navCtx.trackData[0].lon);
            if (distToStart > 50.0f)
            {
                try
                {
                    TrackVector approachRoute;
                    RouterResult res = router.route(gpsSnap.latitude, gpsSnap.longitude,
                                                    navCtx.trackData[0].lat, navCtx.trackData[0].lon, approachRoute);
                    if (res == RouterResult::OK && !approachRoute.empty())
                    {
                        const size_t approachStartIdx = approachRoute.size() - 1;
                        approachRoute.pop_back();
                        approachRoute.insert(approachRoute.end(), navCtx.trackData.begin(), navCtx.trackData.end());
                        navCtx.trackData = std::move(approachRoute);
                        gpxStartIdx = approachStartIdx;
                    }
                    else
                        ESP_LOGW(TAG, "No approach route (%d); starting at the first track point", (int)res);
                }
                catch (const std::bad_alloc&)
                {
                    ESP_LOGW(TAG, "Not enough PSRAM for the approach route; starting at the first track point");
                }
            }

            if (gpxStartIdx > 0)
            {
                // Recalculate accumDist only for the approach segment, then offset
                // the GPX points so the full track has a continuous distance axis.
                navCtx.trackData[0].accumDist = 0.0f;
                for (size_t i = 1; i <= gpxStartIdx; ++i)
                {
                    float d = calcDist(navCtx.trackData[i-1].lat, navCtx.trackData[i-1].lon,
                                       navCtx.trackData[i].lat,   navCtx.trackData[i].lon);
                    navCtx.trackData[i].accumDist = navCtx.trackData[i-1].accumDist + d;
                }
                float approachDist = navCtx.trackData[gpxStartIdx].accumDist;
                for (size_t i = gpxStartIdx + 1; i < navCtx.trackData.size(); ++i)
                    navCtx.trackData[i].accumDist += approachDist;
            }
        }

        try
        {
            buildTrackIndex(navCtx.trackData);

            navCtx.trackGpxStart = (int)gpxStartIdx;
            navCtx.trkNavActive.store(true);
            snprintf(navCtx.destName, sizeof(navCtx.destName), "%s", gpxName);

            if (mapSet.showClimb)
            {
                TrackVector gpxOnly(navCtx.trackData.begin() + gpxStartIdx, navCtx.trackData.end());
                navCtx.climbAnalyzer.analyze(gpxOnly, (int)gpxStartIdx);
            }
            navCtx.turnPoints = gpx.getTurnPointsSlidingWindow(18.0f, 10, 70.0f, 5, navCtx.trackData);
        }
        catch (const std::bad_alloc&)
        {
            ESP_LOGE(TAG, "Not enough memory to index the track; track discarded");
            navCtx.trackData.clear();
            navCtx.trackIndex.clear();
            navCtx.turnPoints.clear();
            navCtx.climbAnalyzer.clear();
            navCtx.trkNavActive.store(false);
        }
        isTrackLoaded = !navCtx.trackData.empty();
        xSemaphoreGive(navCtx.routeMutex);
        if (mapHeld)
            mapView.reclaimRouteMemory();
        if (isTrackLoaded)
        {
            if (mapView.has3D())
                lv_obj_remove_flag(btnToggle3D, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(turnByTurn, LV_OBJ_FLAG_HIDDEN);
        }
        mapView.updateMap();
        lv_obj_send_event(mapTile, LV_EVENT_REFRESH, NULL);
    }
    closeMsg();
    loadMainScreen();
}

/**
 * @brief Loads the entry chosen before the question, once the previous navigation has ended.
 */
static void loadPendingGpx()
{
    GPXParser gpx(gpxFileFolder);
    handleGpxLoad(gpx, pendingName.c_str());
}

/**
 * @brief Opens the GPX detail screen to edit the name of the selected waypoint or track.
 *
 * @param gpx    Initialised GPXParser for the selected file.
 * @param gpxName Name of the selected entry (without icon prefix).
 */
static void handleGpxEdit(GPXParser &gpx, const char *gpxName)
{
    isMainScreen = false;
    mapView.redrawMap = false;

    if (gpxWaypoint)
    {
        releaseWaypoint(loadWpt);
        loadWpt = gpx.getWaypointInfo(gpxName);
        lv_textarea_set_text(gpxTagValue, loadWpt.name);
        lv_label_set_text_static(gpxTag, LV_SYMBOL_LEFT " Waypoint Name:");
        lv_obj_remove_flag(labelLat, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(labelLatValue, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(labelLon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(labelLonValue, LV_OBJ_FLAG_HIDDEN);
    }

    if (gpxTrack)
    {
        releaseWaypoint(loadWpt);
        loadWpt.name = strdup(gpxName);
        lv_textarea_set_text(gpxTagValue, loadWpt.name);
        lv_label_set_text_static(gpxTag, LV_SYMBOL_LEFT " Track Name:");
        lv_obj_add_flag(labelLat, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(labelLatValue, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(labelLon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(labelLonValue, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_set_width(gpxTagValue, display().width() - 10);
    updateWaypoint(gpxAction);
    lv_screen_load(gpxDetailScreen);
}

/**
 * @brief Deletes the selected GPX waypoint or track from its file.
 *
 * @param gpx    Initialised GPXParser for the selected file.
 * @param gpxName Name of the selected entry (without icon prefix).
 */
static void handleGpxDelete(GPXParser &gpx, const char *gpxName)
{
    if (gpxWaypoint)
        gpx.deleteTagByName(gpxWaypointTag, gpxName);
    if (gpxTrack)
        gpx.deleteTagByName(gpxTrackTag, gpxName);
    loadMainScreen();
}

/**
 * @brief Waypoint list event handler. Handles long-press events on the GPX waypoint list for load, edit, or delete actions.
 *
 * @param event LVGL event pointer.
 */
void gpxListEvent(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_current_target(event);
    uint32_t row;
    uint32_t col;

    if (code == LV_EVENT_RELEASED)
        longPressHandled = false;

    if (code == LV_EVENT_LONG_PRESSED && !longPressHandled)
    {
        longPressHandled = true;
        lv_table_get_selected_cell(obj, &row, &col);

        if (row != 0)
        {
            const char *sel = lv_table_get_cell_value(obj, row, col);
            const char *gpxName = (strlen(sel) >= 6) ? sel + 6 : sel;
            const char *gpxFile = lv_table_get_cell_value(obj, row, col + 1);

            if (gpxWaypoint)
                snprintf(gpxFileFolder, sizeof(gpxFileFolder), "%s/%s", wptFolder, gpxFile);
            else if (gpxTrack)
                snprintf(gpxFileFolder, sizeof(gpxFileFolder), "%s/%s", trkFolder, gpxFile);

            GPXParser gpx(gpxFileFolder);

            if (sel != nullptr && sel[0] != '\0')
            {
                switch (gpxAction)
                {
                    case GPX_LOAD:
                        if (isNavigating())
                        {
                            pendingName = gpxName;
                            askReplaceNavigation(gpxName, loadPendingGpx);
                        }
                        else
                            handleGpxLoad(gpx, gpxName);
                        break;
                    case GPX_EDIT:   handleGpxEdit(gpx, gpxName);   break;
                    case GPX_DEL:    handleGpxDelete(gpx, gpxName); break;
                    default:         break;
                }
            }
        }
    }
}

/**
 * @brief Goes back to the map with a long press on the first row of the list.
 *
 * @param event LVGL event (LV_EVENT_LONG_PRESSED).
 */
static void listHeaderEvent(lv_event_t *event)
{
    loadMainScreen();
}

/**
 * @brief Sets the title of the list, in its first row.
 *
 * @param title Title with its icon.
 */
void setGpxListTitle(const char *title)
{
    lv_label_set_text(listHeader, title);
}

/**
 * @brief Create List Waypoint Screen
 *
 * @details Initializes the GPX Waypoint List screen with a two-column table,
 * 			sets up column widths, headers, styles, and attaches the event callback for handling user actions.
 * 			A label that does not scroll covers the first row, so that going back is always at hand.
 */
void createGpxListScreen()
{
    listGPXScreen = lv_table_create(NULL);
    lv_table_set_column_count(listGPXScreen, 2);
    lv_table_set_column_width(listGPXScreen,1,400);
    lv_obj_set_size(listGPXScreen, TFT_WIDTH, TFT_HEIGHT);
    lv_obj_set_style_text_font(listGPXScreen, fontMedium, 0);
    lv_table_set_row_count(listGPXScreen, 1);
    lv_table_set_column_width(listGPXScreen, 0, TFT_WIDTH);
    lv_obj_add_event_cb(listGPXScreen, gpxListEvent, LV_EVENT_ALL, NULL);
    lv_obj_set_style_pad_ver(listGPXScreen, LIST_ROW_PAD, LV_PART_ITEMS);
    lv_obj_set_style_border_width(listGPXScreen, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(listGPXScreen, lv_color_hex(0x303030), LV_PART_ITEMS);
    lv_obj_set_style_border_side(listGPXScreen, LV_BORDER_SIDE_BOTTOM, LV_PART_ITEMS | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(listGPXScreen, lv_color_hex(0x303030), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(listGPXScreen, LV_OPA_100, LV_PART_ITEMS | LV_STATE_PRESSED);

    listHeader = lv_label_create(listGPXScreen);
    lv_obj_add_flag(listHeader, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_flag(listHeader, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(listHeader, TFT_WIDTH, lv_font_get_line_height(fontMedium) + 2 * LIST_ROW_PAD);
    lv_obj_set_style_pad_ver(listHeader, LIST_ROW_PAD, 0);
    lv_obj_set_style_bg_opa(listHeader, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(listHeader, lv_color_hex(0x303030), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(listHeader, 1, 0);
    lv_obj_set_style_border_color(listHeader, lv_color_hex(0x303030), 0);
    lv_obj_set_style_border_side(listHeader, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_add_event_cb(listHeader, listHeaderEvent, LV_EVENT_LONG_PRESSED, NULL);
}

/**
 * @brief Update List Waypoint Screen from file.
 *
 * @details Refreshes the GPX list screen by loading and displaying waypoints or tracks from the corresponding files and folders.
 */
void updateGpxListScreen()
{
    longPressHandled = false;
    lv_table_set_row_count(listGPXScreen, 1);
    lv_obj_scroll_to(listGPXScreen, 0, 0, LV_ANIM_OFF);
    isMainScreen = false;
    showMsg(LV_SYMBOL_DOWNLOAD," Getting files...");
    if (isWaypointOpt)
    {
        gpxWaypoint = true;
        gpxTrack = false;
        uint16_t totalGpx = 1;
        std::map<std::string, std::vector<std::string>> waypointByFile = GPXParser::getTagElementList(gpxWaypointTag, gpxNameElem, wptFolder);
        for (std::map<std::string, std::vector<std::string>>::const_iterator it = waypointByFile.begin(); it != waypointByFile.end(); ++it)
        {
            const std::string& fileName = it->first;
            const std::vector<std::string>& waypointNames = it->second;
            for (const std::string& gpxTagValue : waypointNames)
            {
                lv_table_set_cell_value_fmt(listGPXScreen, totalGpx, 0, LV_SYMBOL_GPS " - %s", gpxTagValue.c_str());
                lv_table_set_cell_value_fmt(listGPXScreen, totalGpx, 1, "%s", fileName.c_str());
                totalGpx++;
            }
        }
    }
    if (isTrackOpt)
    {
        gpxWaypoint = false;
        gpxTrack = true;
        uint16_t totalGpx = 1;
        std::map<std::string, std::vector<std::string>> tracksByFile = GPXParser::getTagElementList(gpxTrackTag, gpxNameElem, trkFolder);
        for (std::map<std::string, std::vector<std::string>>::const_iterator it = tracksByFile.begin(); it != tracksByFile.end(); ++it)
        {
            const std::string& fileName = it->first;
            const std::vector<std::string>& trackNames = it->second;
            for (const std::string& trackName : trackNames)
            {
                lv_table_set_cell_value_fmt(listGPXScreen, totalGpx, 0, LV_SYMBOL_SHUFFLE " - %s", trackName.c_str());
                lv_table_set_cell_value_fmt(listGPXScreen, totalGpx, 1, "%s", fileName.c_str());
                totalGpx++;
            }
        }
    }
    closeMsg();
}
