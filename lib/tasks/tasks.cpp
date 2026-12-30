/**
 * @file tasks.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Core Tasks implementation for GPS and CLI management
 * @version 0.4.0
 * @date 2026-12
 * @details This file contains the implementation of FreeRTOS tasks for GPS data processing
 *          and CLI interface management. It handles thread-safe GPS data reading and
 *          command-line interface operations with proper mutex protection.
 */

#include "tasks.hpp"
#include "mainScr.hpp"
#include "../lvgl/src/lvglSubjects.hpp"
#include "logger.hpp"
#include "router.hpp"
#include "gpxParser.hpp"
#include <new>
#include "navContext.hpp"
#include "navDialogs.hpp"
#include "connectivity.hpp"
#include "sensors.hpp"
#include <algorithm>
#ifdef ENABLE_IMU
    #include "imu.hpp"
#endif

/**
 * @brief Selects the off-track sensitivity from the active routing profile.
 *
 * @details navSet.routeSpeed selects the ROUTE.bin graph (5=walk, 25=bike,
 *          above=car); the deviation thresholds follow the same profile:
 *          at walking pace the sustained-time condition dominates, car speeds
 *          need a tighter threshold and faster reaction, biking sits in
 *          between. Values are initial tuning references to be refined in
 *          field validation.
 *
 * @param config Navigation config to update (off-track threshold and reroute debounce).
 */
static void applyProfileNavParams(NavConfig &config)
{
    if (navSet.routeSpeed <= 5)         // WALK graph
    {
        config.offTrackThreshold = 75.0f;
        config.rerouteOffTimeMs  = 30000u;
        config.rerouteOffDistM   = 200.0f;
    }
    else if (navSet.routeSpeed <= 25)   // BIKE graph
    {
        config.offTrackThreshold = 65.0f;
        config.rerouteOffTimeMs  = 30000u;
        config.rerouteOffDistM   = 200.0f;
    }
    else                                // CAR graph
    {
        config.offTrackThreshold = 50.0f;
        config.rerouteOffTimeMs  = 15000u;
        config.rerouteOffDistM   = 200.0f;
    }
    config.rerouteCooldownMs = 60000u;
}

xSemaphoreHandle gpsMutex;
SemaphoreHandle_t sensorMutex = NULL;
TaskHandle_t gpsTaskHandle    = NULL;
TaskHandle_t guiTaskHandle    = NULL;
TaskHandle_t sensorTaskHandle = NULL;
TaskHandle_t navTaskHandle    = NULL;
#ifndef DISABLE_CLI
TaskHandle_t cliTaskHandle    = NULL;
#endif
extern Gps gps;
SensorData globalSensorData = {};

// Debug NMEA stats — written by gpsTask, read by GUI
uint32_t nmeaDebugOk     = 0;
uint32_t nmeaDebugErr    = 0;
uint32_t nmeaDebugCycles = 0;
uint8_t  nmeaLastMsg     = 0;   // last GPS.nmeaMessage seen per cycle
portMUX_TYPE nmeaDebugMux = portMUX_INITIALIZER_UNLOCKED;

// Raw NMEA sentence ring buffer — written by gpsTask, read by debug tile
char    nmeaRawBuf[NMEA_RAW_LINES][NMEA_RAW_LEN] = {};
uint8_t nmeaRawHead = 0;

static constexpr TickType_t MUTEX_TIMEOUT_GPS  = pdMS_TO_TICKS(15);
static constexpr TickType_t MUTEX_TIMEOUT_SLOW = pdMS_TO_TICKS(10);
static constexpr uint32_t   REROUTE_MSG_MIN_MS = 2000u; /**< Minimum display time of the reroute progress message (ms) */
static constexpr uint32_t   ARRIVAL_CHECK_MS   = 500u;  /**< Period of the waypoint arrival check (ms) */

static const char* TAG = "TASK";


static struct
{
    time_t  lastTimeSent  = 0;
    int32_t lastTempSent  = INT32_MIN;
    bool    lastWifiState = false;
    int     lastSentValue = -1;
} sensorState;

/**
 * @brief GPS data processing task
 *
 * @details Continuously reads GPS data from the serial port, processes NMEA sentences,
 *          and updates the global GPS fix structure. Handles optional NMEA output to
 *          serial console and ensures thread-safe access using gpsMutex. The task runs
 *          on core 0 with high priority to ensure real-time GPS data processing.
 */
void gpsTask(void *pvParameters)
{
    ESP_LOGV(TAG, "GPS Task - running on core %d", xPortGetCoreID());
    ESP_LOGV(TAG, "Stack size: %d", uxTaskGetStackHighWaterMark(NULL));
    char    lineBuf[NMEA_RAW_LEN] = {};
    uint8_t lineLen = 0;
    // Block-read scratch: sized to ~one NMEA sentence (NMEA_RAW_LEN = 88) with
    // margin. The drain loop below reads repeatedly, so this only bounds how many
    // bytes are handled per read() call, not how many can be processed per cycle;
    // any larger backlog (driver RX buffer is 2048 B) is consumed in later passes.
    uint8_t readBuf[128];
    while (1)
    {
        bool satDataUpdated = false;

        // Read the serial port and feed the parser WITHOUT holding gpsMutex.
        // Parsing and raw capture only touch the NMEA decoder and the debug ring
        // buffer; the published gps.gpsData snapshot is written under gpsMutex
        // only when a fix is actually decoded (below). This keeps the GUI from
        // ever waiting on the byte-level parsing loop.
        if (nmea_output_enable)
        {
            int n;
            while ((n = gpsPort.read(readBuf, sizeof(readBuf))) > 0)
                Serial.write(readBuf, n);
        }
        else
        {
            // Raw sentence capture for the debug tile is only needed while that
            // tile is on screen. When it is not, skip building lineBuf and its
            // per-sentence critical section entirely. Reset any partial line so
            // re-entering the tile mid-sentence cannot stitch a stale fragment
            // onto the next captured sentence.
            const bool captureRaw = (activeTile == DEBUG_NMEA);
            if (!captureRaw)
                lineLen = 0;

            // Read in blocks and feed the parser byte by byte from the local
            // buffer (same bytes, same order a per-byte read() would yield).
            int n;
            while ((n = gpsPort.read(readBuf, sizeof(readBuf))) > 0)
            {
                for (int i = 0; i < n; i++)
                {
                    char c = (char)readBuf[i];

                    if (captureRaw)
                    {
                        if (c == '\n' || c == '\r')
                        {
                            if (lineLen > 0)
                            {
                                lineBuf[lineLen] = '\0';
                                portENTER_CRITICAL(&nmeaDebugMux);
                                strncpy(nmeaRawBuf[nmeaRawHead], lineBuf, NMEA_RAW_LEN - 1);
                                nmeaRawBuf[nmeaRawHead][NMEA_RAW_LEN - 1] = '\0';
                                nmeaRawHead = (nmeaRawHead + 1) % NMEA_RAW_LINES;
                                portEXIT_CRITICAL(&nmeaDebugMux);
                                lineLen = 0;
                            }
                        }
                        else if (lineLen < NMEA_RAW_LEN - 1)
                            lineBuf[lineLen++] = c;
                    }

                    // handle() returns DECODE_COMPLETED at the end of every
                    // sentence, but a fix is only buffered once the interval
                    // closes (LAST_SENTENCE_IN_INTERVAL). Read only when one is
                    // actually available, exactly like GPS.available() does.
                    if (GPS.handle((uint8_t)c) == NMEAGPS::DECODE_COMPLETED && GPS.available())
                    {
                        fix = GPS.read();

                        if (gpsMutex != NULL && xSemaphoreTake(gpsMutex, MUTEX_TIMEOUT_GPS) == pdTRUE)
                        {
                            gps.getGPSData();
                            {
                                LoggerGpsFix lgf;
                                lgf.lat      = gps.gpsData.latitude;
                                lgf.lon      = gps.gpsData.longitude;
                                lgf.alt      = (int16_t)gps.gpsData.altitude;
                                lgf.speedKmh = (float)gps.gpsData.speed;
                                lgf.valid    = isGpsFixed && fix.valid.location;
                                lgf.hasTime  = fix.valid.time && fix.valid.date;
                                lgf.year     = (uint16_t)(2000 + fix.dateTime.year);
                                lgf.month    = fix.dateTime.month;
                                lgf.day      = fix.dateTime.date;
                                lgf.hour     = fix.dateTime.hours;
                                lgf.minute   = fix.dateTime.minutes;
                                lgf.second   = fix.dateTime.seconds;
                                if (storage.getSdLoaded())
                                    gpxLogger.update(lgf);
                            }
                            xSemaphoreGive(gpsMutex);
                        }

                        portENTER_CRITICAL(&nmeaDebugMux);
                        nmeaDebugOk    = GPS.statistics.ok;
                        nmeaDebugErr   = GPS.statistics.errors;
                        nmeaLastMsg    = (uint8_t)GPS.nmeaMessage;
                        nmeaDebugCycles++;
                        portEXIT_CRITICAL(&nmeaDebugMux);

                        // Only flag a satellite-data update when this cycle actually
                        // carried GSV (sat_count > 0). With GSV decimated to ~1Hz the
                        // intermediate cycles report 0, so this avoids redrawing the
                        // constellation at the full rate with unchanged data.
                        if (GPS.sat_count > 0)
                            satDataUpdated = true;

                        if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, 0) == pdTRUE)
                        {
                            if (satDataUpdated)
                                lv_subject_set_int(&subject_sats_data_trigger, lv_subject_get_int(&subject_sats_data_trigger) + 1);
                            if (activeTile == DEBUG_NMEA)
                                lv_subject_set_int(&subject_nmea_debug_trigger, lv_subject_get_int(&subject_nmea_debug_trigger) + 1);
                            xSemaphoreGive(lvgl_mutex);
                        }
                    }
                }
            }
        }

        /* Non-blocking: gpsTask (core 0) never waits on the GUI task (core 1).
           If lvgl_mutex is taken, subject updates are skipped for this cycle.
           Intentional — the GPS task must not stall waiting for LVGL. */
        if (isMainScreen && !canMoveWidget && lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, 0) == pdTRUE)
        {
            lv_subject_set_int(&subject_speed, (int32_t)gps.gpsData.speed);
            lv_subject_set_int(&subject_altitude, (int32_t)gps.gpsData.altitude);
            lv_subject_set_int(&subject_lat, (int32_t)(gps.gpsData.latitude * 1000000.0f));
            lv_subject_set_int(&subject_lon, (int32_t)(gps.gpsData.longitude * 1000000.0f));
            lv_subject_set_int(&subject_sats, (int32_t)gps.gpsData.satellites);
            lv_subject_set_int(&subject_pdop, (int32_t)(gps.gpsData.pdop * 10.0f));
            lv_subject_set_int(&subject_hdop, (int32_t)(gps.gpsData.hdop * 10.0f));
            lv_subject_set_int(&subject_vdop, (int32_t)(gps.gpsData.vdop * 10.0f));
            lv_subject_set_int(&subject_fix_mode, (int32_t)gps.gpsData.fixMode);
            lv_subject_set_int(&subject_is_fixed, isGpsFixed ? 1 : 0);
            if (!mapSet.mapRotationComp)
                lv_subject_set_int(&subject_heading, (int32_t)gps.gpsData.heading);
            xSemaphoreGive(lvgl_mutex);
        }

        vTaskDelay(1);
    }
}

/**
 * @brief Initialize GPS processing task
 *
 * @details Creates and starts the GPS task on core 0 with 4KB stack size and priority 2.
 *          Includes a 500ms delay after task creation to ensure proper initialization
 *          before other system components attempt to access GPS data.
 */
void initGpsTask()
{
    xTaskCreatePinnedToCore(gpsTask, PSTR("GPS Task"), 4096, NULL, 2, &gpsTaskHandle, 0);
    vTaskDelay(pdMS_TO_TICKS(500));
}

/**
 * @brief Command-line interface processing task
 *
 * @details Handles CLI operations including command parsing, execution, and response
 *          generation. Runs on core 1 with 11KB stack size. Peak usage measured with
 *          scshot, klist, info and nmcli scan: 7644 bytes on the S3, 7296 on the P4. The task
 *          processes commands at 60ms intervals to maintain responsive user interaction.
 */
#ifndef DISABLE_CLI
void cliTask(void *param) 
{
    ESP_LOGV(TAG, "CLI Task - running on core %d", xPortGetCoreID());
    ESP_LOGV(TAG, "Stack size: %d", uxTaskGetStackHighWaterMark(NULL));
    while (1)
    {
        wcli.loop();
        initRemoteShell();
        connectivity().update();
        vTaskDelay(60 / portTICK_PERIOD_MS);
    }
    vTaskDelete(NULL);
}

/**
 * @brief Initialize CLI processing task
 *
 * @details Creates and starts the CLI task on core 1 with 11KB stack size and priority 1.
 *          Only compiled when CLI functionality is enabled (not DISABLE_CLI).
 */
void initCLITask() { xTaskCreatePinnedToCore(cliTask, "cliTask ", 11264, NULL, 1, &cliTaskHandle, 1); }

#endif


/**
 * @brief Converts a battery percentage to a 0-5 level indicator.
 *
 * @details Values above the charge sentinel map to level 5.
 *
 * @param v Battery percentage.
 * @return Level 0-5.
 */
static int getBatteryLevel(int v)
{
    if (v > BATT_CHARGE)
        return 5;
    if (v > BATT_HIGH)
        return 4;
    if (v > BATT_MED)
        return 3;
    if (v > BATT_LOW)
        return 2;
    if (v > BATT_CRITICAL)
        return 1;
    return 0;
}

/**
 * @brief Sensor data processing task
 *
 * @details Periodically reads data from non-GPS sensors (BME280, Compass, Battery)
 *          and updates the global globalSensorData structure.
 *          The compass is sampled at a high rate (50Hz) for UI fluidity, while
 *          the battery and BME are sampled slowly (~1.5s).
 *          Sensor readings are suspended during map scrolling to free up the I2C bus.
 */
void sensorTask(void *pvParameters)
{
    uint16_t slowCounter = 0;

    while (1)
    {
        if (isScrollingMap || canMoveWidget)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (sensors().hasCompass())
        {
            int newHeading = sensors().heading();
            const bool headingValid = sensors().headingValid();
            // An invalid heading is not published: the map stays at the last good one
            if (headingValid && sensorMutex != NULL && xSemaphoreTake(sensorMutex, portMAX_DELAY) == pdTRUE)
            {
                globalSensorData.heading = newHeading;
                xSemaphoreGive(sensorMutex);
            }
            /* Non-blocking: same rationale as gpsTask — sensor readings are
               best-effort; if LVGL holds the mutex this cycle is discarded. */
            if (isMainScreen && !canMoveWidget && lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, 0) == pdTRUE)
            {
                lv_subject_set_int(&subject_compass_valid, headingValid ? 1 : 0);
                if (headingValid)
                    lv_subject_set_int(&subject_compass_heading, newHeading);
                if (headingValid && mapSet.mapRotationComp)
                    lv_subject_set_int(&subject_heading, newHeading);
                xSemaphoreGive(lvgl_mutex);
            }
        }

        // Update time subject once per second (from reliable sensorTask loop)
        time_t now = time(NULL);
        if (now != sensorState.lastTimeSent)
        {
            if (isMainScreen && lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, 0) == pdTRUE)
            {
                lv_subject_set_int(&subject_time, (int32_t)now);
                lv_subject_notify(&subject_time);
                sensorState.lastTimeSent = now;
                xSemaphoreGive(lvgl_mutex);
            }
        }

        if (slowCounter++ >= 25)
        {
            if (sensors().hasAmbient())
            {
                AmbientData ambient;
                if (sensors().readAmbient(ambient) && sensorMutex != NULL &&
                    xSemaphoreTake(sensorMutex, portMAX_DELAY) == pdTRUE)
                {
                    globalSensorData.temperature = ambient.temperature;
                    globalSensorData.pressure    = ambient.pressure;
                    globalSensorData.humidity    = ambient.humidity;
                    // Clamp before the int16_t cast: a bad reading (e.g. zero
                    // pressure → +44330 m altitude) would otherwise wrap around
                    globalSensorData.altitude    = (int16_t)std::clamp(ambient.altitude, -32000.0f, 32000.0f);
                    xSemaphoreGive(sensorMutex);
                }
            }

            #ifdef ENABLE_TEMP
            int32_t currentTemp = 20;
            if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, pdMS_TO_TICKS(50)) == pdTRUE)
            {
                currentTemp = (int32_t)(globalSensorData.temperature + tempOffset);
                xSemaphoreGive(sensorMutex);
            }
            if (isMainScreen && currentTemp != sensorState.lastTempSent)
            {
                if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, MUTEX_TIMEOUT_SLOW) == pdTRUE)
                {
                    lv_subject_set_int(&subject_temp, currentTemp);
                    sensorState.lastTempSent = currentTemp;
                    xSemaphoreGive(lvgl_mutex);
                }
            }
            #endif

            bool currentWifiState = connectivity().isConnected();
            if (currentWifiState != sensorState.lastWifiState)
            {
                if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, MUTEX_TIMEOUT_SLOW) == pdTRUE)
                {
                    lv_subject_set_int(&subject_wifi, currentWifiState ? 1 : 0);
                    sensorState.lastWifiState = currentWifiState;
                    xSemaphoreGive(lvgl_mutex);
                }
            }

            float rawBattery = sensors().batteryLevel();
            // Boards without a real charging signal (S3, resistor-divider ADC)
            // infer "charging" from the over-voltage percentage overshoot.
            // Boards with a PMIC (P4, AXP2101) know it for a fact — force the
            // same charging-icon range (level > 110) so notifyBar.cpp/
            // sensorScr.cpp do not need a separate "charging" data path. Fixed
            // to a flat 150 (not rawBattery + 110) so a bogus/absent battery
            // reading while charging cannot fall outside that range.
            if (sensors().isCharging())
                rawBattery = 150.0f;
            if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, portMAX_DELAY) == pdTRUE)
            {
                globalSensorData.batteryPercent = rawBattery;
                globalSensorData.batteryVoltage = sensors().batteryVoltage();
                xSemaphoreGive(sensorMutex);
            }

            #ifdef MPU6050
            {
                float ax = 0.0f;
                float ay = 0.0f;
                float az = 0.0f;
                float gx = 0.0f;
                float gy = 0.0f;
                float gz = 0.0f;
                float imuTemp = 0.0f;
                if (mpu.readAll(ax, ay, az, gx, gy, gz, imuTemp) &&
                    sensorMutex != NULL && xSemaphoreTake(sensorMutex, portMAX_DELAY) == pdTRUE)
                {
                    globalSensorData.accelX = ax;
                    globalSensorData.accelY = ay;
                    globalSensorData.accelZ = az;
                    globalSensorData.gyroX  = gx;
                    globalSensorData.gyroY  = gy;
                    globalSensorData.gyroZ  = gz;
                    xSemaphoreGive(sensorMutex);
                }
            }
            #endif

            int current = (int)rawBattery;

            bool thresholdCrossed = getBatteryLevel(current) != getBatteryLevel(sensorState.lastSentValue);
            bool significantChange = abs(current - sensorState.lastSentValue) >= 3;

            if (isMainScreen && !canMoveWidget && (thresholdCrossed || significantChange))
            {
                if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, 0) == pdTRUE)
                {
                    lv_subject_set_int(&subject_battery, (int32_t)current);
                    sensorState.lastSentValue = current;
                    xSemaphoreGive(lvgl_mutex);
                }
            }
            slowCounter = 0;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/**
 * @brief Initialize sensor processing task
 *
 * @details Creates and starts the sensor task on core 0 with 4KB stack and priority 1.
 */
void initSensorTask()
{
    xTaskCreatePinnedToCore(sensorTask, "Sensor Task", 4096, NULL, 1, &sensorTaskHandle, 0);
}

/**
 * @brief GUI management task
 *
 * @details Handles the LVGL timer handler and UI refresh logic. It runs on core 1
 *          with high priority to ensure smooth user interaction. Includes adaptive
 *          sleep logic to save power when the UI is inactive or the device is stationary.
 */
void guiTask(void *pvParameters)
{
    while (1)
    {
        uint32_t wait_ms = 10;
        if (!waitScreenRefresh && lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, portMAX_DELAY) == pdTRUE)
        {
            wait_ms = lv_timer_handler();
            xSemaphoreGive(lvgl_mutex);
        }

        if (wait_ms > 100)
            wait_ms = 100;
        if (wait_ms < 5)
            wait_ms = 5;

        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
}

/**
 * @brief Initialize GUI management task
 *
 * @details Creates and starts the GUI task on core 1 with 12KB stack and priority 3.
 *          This ensures that UI updates and touch events are processed with the
 *          highest application priority.
 */
void initGuiTask()
{
    xTaskCreatePinnedToCore(guiTask, "GUI Task", 12288, NULL, 3, &guiTaskHandle, 1);
}

extern Maps mapView;

/**
 * @brief Applies the post-reroute UI state on the GUI thread.
 *
 * @details Scheduled with lv_async_call from navTask once a route calculation
 *          finishes: clears the rerouting flag, hides the climb panel until the
 *          next position update, refreshes the navigation tile,
 *          reveals the turn-by-turn widget if there is a route and refreshes the map tile. Running
 *          on the GUI thread guarantees the update is applied even when the GUI
 *          task is busy rendering a map frame, where a short mutex timeout from
 *          a background task would silently drop it.
 */
static void applyRerouteUiCb(void *userData)
{
    lv_subject_set_int(&subject_rerouting, 0);
    lv_subject_set_int(&subject_climb_active, 0);
    lv_obj_send_event(navTile, LV_EVENT_VALUE_CHANGED, NULL);
    if (isTrackLoaded)
        lv_obj_remove_flag(turnByTurn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_send_event(mapTile, LV_EVENT_REFRESH, NULL);
}

/**
 * @brief Tells whether a position comes from the GPS or the simulation, not from the default coordinates.
 *
 * @param gpsSnap Position to check.
 * @return True when the position can prove an arrival.
 */
static bool isPositionReal(const Gps::GpsSnapshot& gpsSnap)
{
    return navSet.simNavigation ? isTrackLoaded : gpsSnap.fixed;
}

/**
 * @brief Tells whether the followed track, or the route to the waypoint, has been completed.
 *
 * @details Call it with lvgl_mutex held, after updating the navigation for this position.
 *
 * @param gpsSnap Current position.
 * @return True at the end.
 */
static bool isPathCompleted(const Gps::GpsSnapshot& gpsSnap)
{
    if (!isPositionReal(gpsSnap))
        return false;
    if (navCtx.trkNavActive.load())
        return isTrackArrival(gpsSnap.latitude, gpsSnap.longitude, navCtx.trackData,
                              navCtx.trackGpxStart, navCtx.navState, navCtx.arrival);
    return navCtx.wptNavActive.load() &&
           isRouteArrival(gpsSnap.latitude, gpsSnap.longitude, navCtx.trackData, navCtx.navState, navCtx.arrival);
}

/**
 * @brief Closes the navigation close to the waypoint, with a route or without it, on any screen.
 *
 * @details The distance is to the waypoint itself. The end of its route, at the nearest street, also counts: isPathCompleted().
 */
static void checkWaypointArrival()
{
    if (!navCtx.wptNavActive.load())
        return;

    if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(50)) == pdTRUE)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        if (navCtx.wptNavActive.load() && isPositionReal(gpsSnap) &&
            calcDist(gpsSnap.latitude, gpsSnap.longitude, navCtx.routeDstLat, navCtx.routeDstLon) <= ARRIVAL_DIST_M)
            notifyArrival();
        xSemaphoreGive(lvgl_mutex);
    }
}

/**
 * @brief Navigation and routing task
 *
 * @details Handles route recalculation when rerouteRequested is set, then continuously
 *          runs turn-by-turn navigation updates at 10 Hz when a track is loaded and
 *          the vehicle is moving. Route calculation (A*) and navigation updates both
 *          run on core 1 alongside the GUI task; see NavContext for the track locking rule.
 */
void navTask(void *pvParameters)
{
    ESP_LOGV(TAG, "Nav Task - running on core %d", xPortGetCoreID());

    static NavConfig navConfig;
    navConfig.searchWindow    = 150;
    navConfig.maxBackwardJump = 10;
    // Off-track threshold and reroute debounce come from the active routing
    // profile; refreshed on every navigation update (applyProfileNavParams).

    static unsigned long lastNavUpdate = 0;
    static unsigned long lastArrivalCheck = 0;

    // Auto-reroute debounce state: time/dist accumulated while off-track and
    // the last auto-reroute instant (cooldown).
    static bool          wasOffTrack     = false;
    static unsigned long offTrackSince   = 0;
    static float         offTrackDist    = 0.0f;
    static float         prevNavLat      = 0.0f;
    static float         prevNavLon      = 0.0f;
    static bool          havePrevNav     = false;
    static unsigned long lastAutoReroute = 0;
    static bool          rerouteMsgOpen  = false;
    static unsigned long rerouteMsgAt    = 0;

    while (1)
    {
        // Close the reroute progress message once its minimum display time
        // has elapsed, even when the route calculation was very fast.
        if (rerouteMsgOpen && (unsigned long)millisIDF() - rerouteMsgAt >= REROUTE_MSG_MIN_MS)
        {
            if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
            {
                closeMsg();
                rerouteMsgOpen = false;
                xSemaphoreGive(lvgl_mutex);
            }
        }

        if (navCtx.rerouteRequested.exchange(false))
        {
            // Reroute destination: the waypoint target for routed navigation,
            // or the nearest point of the loaded GPX track when the deviation
            // happens during track navigation (rejoin).
            float  dstLat = navCtx.routeDstLat;
            float  dstLon = navCtx.routeDstLon;
            size_t rejoinIdx   = 0;
            bool   rejoinTrack = false;

            if (!navCtx.wptNavActive.load() &&
                xSemaphoreTake(navCtx.routeMutex, pdMS_TO_TICKS(500)) == pdTRUE)
            {
                int k = navCtx.navState.lastTrackIdx;
                if (k < navCtx.trackGpxStart)
                    k = navCtx.trackGpxStart;
                if (k >= 0 && k < (int)navCtx.trackData.size())
                {
                    dstLat      = navCtx.trackData[k].lat;
                    dstLon      = navCtx.trackData[k].lon;
                    rejoinIdx   = (size_t)k;
                    rejoinTrack = true;
                }
                xSemaphoreGive(navCtx.routeMutex);
            }

            if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, portMAX_DELAY) == pdTRUE)
            {
                showMsg(LV_SYMBOL_REFRESH, " Calculating route...", false);
                rerouteMsgOpen = true;
                rerouteMsgAt   = (unsigned long)millisIDF();
                xSemaphoreGive(lvgl_mutex);
            }

            Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
            TrackVector newRoute;
            RouterResult res = RouterResult::NO_PATH;
            if (navCtx.wptNavActive.load() || rejoinTrack)
            {
                const bool mapHeld = mapView.lendRouteMemory();
                try
                {
                    res = router.route(gpsSnap.latitude, gpsSnap.longitude,
                                       dstLat, dstLon, newRoute);
                }
                catch (const std::bad_alloc&)
                {
                    ESP_LOGW(TAG, "Not enough PSRAM for the route; keeping the current one");
                }
                if (mapHeld)
                    mapView.reclaimRouteMemory();
            }

            if (res == RouterResult::OK)
            {
                if (rejoinTrack)
                {
                    // Rejoin during GPX track navigation: prepend the new
                    // approach route to the remaining track points and
                    // recompose distance, segment index, turn points and
                    // climb profile over the merged path.
                    int approachLen = (int)newRoute.size() - 1;

                    if (xSemaphoreTake(lvgl_mutex, portMAX_DELAY) == pdTRUE)
                    {
                        xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
                        // Re-validate the rejoin point: the GUI may have loaded
                        // another track while the route was being calculated.
                        if (navCtx.trkNavActive.load() && rejoinIdx < navCtx.trackData.size() &&
                            navCtx.trackData[rejoinIdx].lat == dstLat &&
                            navCtx.trackData[rejoinIdx].lon == dstLon)
                        {
                            try
                            {
                                if (!newRoute.empty())
                                    newRoute.pop_back();
                                newRoute.insert(newRoute.end(),
                                                navCtx.trackData.begin() + rejoinIdx,
                                                navCtx.trackData.end());
                                navCtx.trackData = std::move(newRoute);

                                if (!navCtx.trackData.empty())
                                {
                                    navCtx.trackData[0].accumDist = 0.0f;
                                    for (size_t i = 1; i < navCtx.trackData.size(); ++i)
                                    {
                                        float d = calcDist(navCtx.trackData[i-1].lat, navCtx.trackData[i-1].lon,
                                                           navCtx.trackData[i].lat,   navCtx.trackData[i].lon);
                                        navCtx.trackData[i].accumDist = navCtx.trackData[i-1].accumDist + d;
                                    }
                                    for (int i = 0; i < approachLen; ++i)
                                        navCtx.trackData[i].ele = navCtx.trackData[approachLen].ele;
                                }

                                navCtx.trackGpxStart = approachLen;
                                buildTrackIndex(navCtx.trackData);

                                GPXParser gpxTmp;
                                navCtx.turnPoints = gpxTmp.getTurnPointsSlidingWindow(navCtx.trackData);

                                navCtx.climbAnalyzer.clear();
                                if (mapSet.showClimb && navCtx.trackGpxStart < (int)navCtx.trackData.size())
                                {
                                    TrackVector gpxOnly(navCtx.trackData.begin() + navCtx.trackGpxStart,
                                                        navCtx.trackData.end());
                                    navCtx.climbAnalyzer.analyze(gpxOnly, navCtx.trackGpxStart);
                                }

                                navCtx.navState = NavState{};
                                gps.resetSimulation();
                                resetNavigationUI();
                                isTrackLoaded = !navCtx.trackData.empty();
                            }
                            catch (const std::bad_alloc&)
                            {
                                ESP_LOGW(TAG, "Not enough memory to rejoin the track; navigation aids cleared");
                                navCtx.trackIndex.clear();
                                navCtx.turnPoints.clear();
                                navCtx.climbAnalyzer.clear();
                            }
                        }
                        xSemaphoreGive(navCtx.routeMutex);
                        xSemaphoreGive(lvgl_mutex);
                    }
                }
                else
                {
                    if (xSemaphoreTake(lvgl_mutex, portMAX_DELAY) == pdTRUE)
                    {
                        xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
                        // Drop the route if the GUI loaded something else while it was calculated.
                        if (navCtx.wptNavActive.load() &&
                            navCtx.routeDstLat == dstLat && navCtx.routeDstLon == dstLon)
                        {
                            try
                            {
                                isTrackLoaded = false;
                                navCtx.trackData.clear();
                                navCtx.trackData.shrink_to_fit();
                                navCtx.trackIndex.clear();
                            }
                            catch (const std::bad_alloc&)
                            {
                                ESP_LOGW(TAG, "Not enough memory while releasing the previous route");
                            }

                            try
                            {
                                navCtx.trackData = std::move(newRoute);

                                if (!navCtx.trackData.empty())
                                {
                                    navCtx.trackData[0].accumDist = 0.0f;
                                    for (size_t i = 1; i < navCtx.trackData.size(); ++i)
                                    {
                                        float d = calcDist(navCtx.trackData[i-1].lat, navCtx.trackData[i-1].lon,
                                                           navCtx.trackData[i].lat,   navCtx.trackData[i].lon);
                                        navCtx.trackData[i].accumDist = navCtx.trackData[i-1].accumDist + d;
                                    }
                                }

                                GPXParser gpxTmp;
                                navCtx.turnPoints = gpxTmp.getTurnPointsSlidingWindow(navCtx.trackData);
                                navCtx.navState   = NavState{};
                                gps.resetSimulation();
                                resetNavigationUI();
                                isTrackLoaded = !navCtx.trackData.empty();
                            }
                            catch (const std::bad_alloc&)
                            {
                                ESP_LOGW(TAG, "Not enough memory for the new route; navigation aids cleared");
                                navCtx.trackIndex.clear();
                                navCtx.turnPoints.clear();
                            }
                        }
                        xSemaphoreGive(navCtx.routeMutex);
                        xSemaphoreGive(lvgl_mutex);
                    }
                }

                // Queue a map render so the new route is drawn immediately.
                // updateMap() only sets render flags; triggerMapRedraw()
                // is what wakes the GUI render pipeline (LV_EVENT_REFRESH sent later
                // has no wired handler on mapTile).
                mapView.updateMap();
                triggerMapRedraw();
            }

            if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(500)) == pdTRUE)
            {
                lv_async_call(applyRerouteUiCb, NULL);
                xSemaphoreGive(lvgl_mutex);
            }
        }

        if (isTrackLoaded)
        {
            if (navSet.simNavigation)
            {
                float oldLat = gps.getSnapshot().latitude;
                if (xSemaphoreTake(navCtx.routeMutex, pdMS_TO_TICKS(100)) == pdTRUE)
                {
                    if (isTrackLoaded)
                        gps.simFakeGPS(navCtx.trackData, 40, 500);
                    xSemaphoreGive(navCtx.routeMutex);
                }
                Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
                if (gpsSnap.latitude != oldLat && lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                {
                    lv_subject_set_int(&subject_lat,     (int32_t)(gpsSnap.latitude  * 1000000.0f));
                    lv_subject_set_int(&subject_lon,     (int32_t)(gpsSnap.longitude * 1000000.0f));
                    lv_subject_set_int(&subject_heading, (int32_t)gpsSnap.heading);
                    lv_subject_set_int(&subject_speed,   (int32_t)gpsSnap.speed);
                    xSemaphoreGive(lvgl_mutex);
                }
            }

            Gps::GpsSnapshot navSnap = gps.getSnapshot();
            if (navSnap.speed != 0 || navSet.simNavigation)
            {
                unsigned long now = (unsigned long)millisIDF();
                if (now - lastNavUpdate > 100)
                {
                    lastNavUpdate = now;
                    if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(50)) == pdTRUE)
                    {
                        applyProfileNavParams(navConfig);
                        if (isTrackLoaded)
                        {
                            updateNavigation(navSnap.latitude, navSnap.longitude,
                                             navCtx.trackData, navCtx.turnPoints, navCtx.navState,
                                             20, 200, navConfig);
                            if (isPathCompleted(navSnap))
                                notifyArrival();
                        }
                        xSemaphoreGive(lvgl_mutex);

                        // Auto-reroute on sustained off-track: travelled distance
                        // off-route or time off-route, whichever comes first, with
                        // a cooldown to avoid re-routing loops (the first auto-reroute
                        // after boot is exempt from the cooldown). Applies to routed
                        // waypoint navigation and to GPX track navigation, where the
                        // reroute rejoins the nearest point of the track.
                        if (navCtx.navState.isOffTrack)
                        {
                            if (!wasOffTrack)
                            {
                                wasOffTrack   = true;
                                offTrackSince = now;
                                offTrackDist  = 0.0f;
                            }
                            else if (havePrevNav)
                            {
                                offTrackDist += calcDist(prevNavLat, prevNavLon,
                                                         navSnap.latitude, navSnap.longitude);
                            }

                            bool offTime   = (now - offTrackSince) > navConfig.rerouteOffTimeMs;
                            bool offDist   = offTrackDist > navConfig.rerouteOffDistM;
                            bool cooldown  = lastAutoReroute == 0 ||
                                             (now - lastAutoReroute) > navConfig.rerouteCooldownMs;
                            if ((navCtx.wptNavActive.load() || navCtx.trkNavActive.load()) &&
                                cooldown && (offTime || offDist))
                            {
                                lastAutoReroute = now;
                                navCtx.rerouteRequested.store(true);
                            }
                        }
                        else
                        {
                            wasOffTrack   = false;
                            offTrackSince = 0;
                            offTrackDist  = 0.0f;
                        }
                        prevNavLat  = navSnap.latitude;
                        prevNavLon  = navSnap.longitude;
                        havePrevNav = true;
                    }
                }
            }
        }
        else
            wasOffTrack = false;

        if ((unsigned long)millisIDF() - lastArrivalCheck >= ARRIVAL_CHECK_MS)
        {
            lastArrivalCheck = (unsigned long)millisIDF();
            checkWaypointArrival();
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/**
 * @brief Initialize navigation task
 *
 * @details Creates and starts the nav task on core 1 with 6KB stack and priority 2.
 */
void initNavTask()
{
    xTaskCreatePinnedToCore(navTask, "Nav Task", 6144, NULL, 2, &navTaskHandle, 1);
}

/**
 * @brief Suspends all FreeRTOS tasks before entering light sleep.
 *
 * @details Suspends GPS, sensor, navigation and map render tasks in dependency
 *          order to avoid inconsistent state during device suspend.
 */
void suspendAllTasks()
{
    if (gpsTaskHandle != NULL)
        vTaskSuspend(gpsTaskHandle);
    if (sensorTaskHandle != NULL)
        vTaskSuspend(sensorTaskHandle);
    if (navTaskHandle != NULL)
        vTaskSuspend(navTaskHandle);
    TaskHandle_t renderHandle = mapView.renderTaskHandle();
    if (renderHandle != NULL)
        vTaskSuspend(renderHandle);
}

/**
 * @brief Resumes all FreeRTOS tasks after returning from light sleep.
 *
 * @details Resumes tasks in reverse suspension order.
 */
void resumeAllTasks()
{
    TaskHandle_t renderHandle = mapView.renderTaskHandle();
    if (renderHandle != NULL)
        vTaskResume(renderHandle);
    if (navTaskHandle != NULL)
        vTaskResume(navTaskHandle);
    if (sensorTaskHandle != NULL)
        vTaskResume(sensorTaskHandle);
    if (gpsTaskHandle != NULL)
        vTaskResume(gpsTaskHandle);
}
