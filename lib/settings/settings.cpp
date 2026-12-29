/**
 * @file settings.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Settings functions
 * @version 0.4.0
 * @date 2026-12
 */

#include "settings.hpp"
#include "logger.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

MAP mapSet;
NAVIGATION navSet;

/**
 * @brief Zoom Levels and Default zoom
 */
uint8_t minZoom = 0;         /**< Minimum Zoom Level */
uint8_t maxZoom = 0;         /**< Maximum Zoom Level */
uint8_t defZoom = 15;        /**< Default Zoom Level for rendered map */
uint8_t zoom = 0;            /**< Current Zoom Level */

#ifdef EXTRA_LARGE_SCREEN
    static const float scale = 1.5f;   /**< Scale factor for extra large screens */
#elif defined(LARGE_SCREEN)
    static const float scale = 1.0f;   /**< Scale factor for large screens */
#else
    static const float scale = 0.75f;  /**< Scale factor for small screens */
#endif

/**
 * @brief Global variables definition for device preferences & config.
 */
uint8_t  defaultZoom    = 0;    /**< Default Zoom Value */
uint8_t  defBright      = 255;  /**< Default Brightness */
uint8_t  screenTimeout  = 0;    /**< Minutes without input before the backlight turns off, 0 = never */
uint16_t gpsBaud        = 0;    /**< GPS Baud Rate */
uint16_t gpsUpdate      = 0;    /**< GPS Update Rate */
uint16_t compassPosX    = 0;    /**< Compass widget position X */
uint16_t compassPosY    = 0;    /**< Compass widget position Y */
uint16_t coordPosX      = 0;    /**< Coordinates widget position X */
uint16_t coordPosY      = 0;    /**< Coordinates widget position Y */
uint16_t altitudePosX   = 0;    /**< Altitude widget position X */
uint16_t altitudePosY   = 0;    /**< Altitude widget position Y */
uint16_t speedPosX      = 0;    /**< Speed widget position X */
uint16_t speedPosY      = 0;    /**< Speed widget position Y */
uint16_t sunPosX        = 0;    /**< Sunrise/sunset widget position X */
uint16_t sunPosY        = 0;    /**< Sunrise/sunset widget position Y */
bool     enableWeb      = true; /**< Enable or disable web file server */
bool     showMapToolBar = false;/**< Show Map Toolbar */
int8_t   tempOffset     = 0;    /**< BME Temperature offset */
bool     nmeaDebugTileEnabled = false; /**< Show the NMEA debug tile */


extern Battery battery;
#ifdef ENABLE_COMPASS
    extern Compass compass;
#endif

/**
 * @brief Read the stored map type.
 *
 * @details Without a valid mapType key, the type comes from the legacy vectMap/pmtiles keys.
 *
 * @param valid Set to true when a valid mapType key was read.
 * @return Stored map type.
 */
static MapKind storedMapKind(bool &valid)
{
    valid = false;
    if (cfg.isKey(CONFKEYS::KMAP_TYPE))
    {
        uint32_t stored = cfg.getUInt(PKEYS::KMAP_TYPE, 0);
        if (stored < MAP_KIND_COUNT)
        {
            valid = true;
            return (MapKind)stored;
        }
    }
    if (!cfg.getBool(PKEYS::KMAP_VECTOR, false))
        return MapKind::Png;
    return cfg.getBool(PKEYS::KMAP_PMTILES, false) ? MapKind::Pmtiles : MapKind::Vector;
}

/**
 * @brief Save the map type in mapType and in the legacy vectMap/pmtiles keys.
 *
 * @param kind Map type to save.
 */
void saveMapKind(MapKind kind)
{
    cfg.saveUInt(PKEYS::KMAP_TYPE, (uint8_t)kind);
    cfg.saveBool(PKEYS::KMAP_VECTOR, kind != MapKind::Png);
    cfg.saveBool(PKEYS::KMAP_PMTILES, kind == MapKind::Pmtiles);
}

/**
 * @brief Map type in use, from the vectorMap and pmtilesMap flags.
 *
 * @return Active map type.
 */
MapKind activeMapKind()
{
    if (!mapSet.vectorMap)
        return MapKind::Png;
    return mapSet.pmtilesMap ? MapKind::Pmtiles : MapKind::Vector;
}

/**
 * @brief Step one zoom level up or down, skipping the levels the active map type lacks.
 *
 * @details Without that map type on the SD card it steps by one inside minZoom-maxZoom.
 *
 * @param level Current zoom level.
 * @param up True to zoom in, false to zoom out.
 * @return New zoom level, or the same one at the limit.
 */
uint8_t stepMapZoom(uint8_t level, bool up)
{
    MapKind kind = activeMapKind();
    if (isMapKindAvailable(kind))
        return up ? nextZoomOf(kind, level) : prevZoomOf(kind, level);
    if (up)
        return level < maxZoom ? level + 1 : level;
    return level > minZoom ? level - 1 : level;
}

/**
 * @brief Pick the map type and zoom range from the maps on the SD card.
 *
 * @details A stored type or default zoom missing on the SD card is replaced and saved. Without any map the
 *          stored values are kept and the range stays 6-17.
 */
static void loadMapKindAndZoom()
{
    scanMapCatalog();
    bool kindValid = false;
    MapKind kind = storedMapKind(kindValid);
    bool anyMap = hasAnyMapKind();
    if (anyMap && !isMapKindAvailable(kind))
    {
        kind = firstAvailableMapKind();
        kindValid = false;
    }
    if (anyMap && !kindValid)
        saveMapKind(kind);
    mapSet.vectorMap = kind != MapKind::Png;
    mapSet.pmtilesMap = kind == MapKind::Pmtiles;

    minZoom = 6;
    maxZoom = 17;
    defaultZoom = cfg.getUInt(PKEYS::KDEF_ZOOM, defZoom);
    uint8_t storedZoom = defaultZoom;
    if (anyMap)
    {
        minZoom = minZoomOf(kind);
        maxZoom = maxZoomOf(kind);
        defaultZoom = fitZoomOf(kind, storedZoom);
        if (defaultZoom != storedZoom)
            cfg.saveUInt(PKEYS::KDEF_ZOOM, defaultZoom);
    }
    zoom = defaultZoom;
}

/**
 * @brief Load stored preferences
 *
 * @details Loads all device configuration parameters from persistent storage.
 * 			Configures peripherals, map settings, widget positions, and feature flags
 * 			based on user or default preferences.
 */
void loadPreferences()
{
    cfg.init("ICENAV");
    #ifdef ENABLE_COMPASS
        compass.setOffsets(cfg.getFloat(PKEYS::KCOMP_OFFSET_X, 0.0f), cfg.getFloat(PKEYS::KCOMP_OFFSET_Y, 0.0f));
        compass.setDeclinationAngle(cfg.getFloat(PKEYS::KDECL_ANG, 0.037f));
        compass.enableKalmanFilter(cfg.getBool(PKEYS::KKALM_FIL, false));
        compass.setKalmanFilterConst(cfg.getFloat(PKEYS::KKALM_Q, 0.01f),cfg.getFloat(PKEYS::KKALM_R, 0.1f));
        #ifdef ENABLE_IMU
            compass.setImuAxisSigns(cfg.getInt(PKEYS::KIMU_AXIS_X, IMU_ACCEL_X_SIGN),
                                    cfg.getInt(PKEYS::KIMU_AXIS_Y, IMU_ACCEL_Y_SIGN),
                                    cfg.getInt(PKEYS::KIMU_AXIS_Z, IMU_ACCEL_Z_SIGN));
        #endif
    #endif  
    mapSet.mapRotationComp = cfg.getBool(PKEYS::KMAP_ROT_MODE, false);
    mapSet.showMapCompass = cfg.getBool(PKEYS::KMAP_COMPASS, true);
    mapSet.compassRotation = cfg.getBool(PKEYS::KMAP_COMP_ROT, true);
    mapSet.showMapSpeed = cfg.getBool(PKEYS::KMAP_SPEED, true);
    mapSet.showMapScale = cfg.getBool(PKEYS::KMAP_SCALE, true);
    mapSet.showClimb = cfg.getBool(PKEYS::KMAP_CLIMB, false);
    mapSet.map3D = cfg.getBool(PKEYS::KMAP_3D, false);
    navSet.simNavigation = cfg.getBool(PKEYS::KSIM_NAV, false);
    navSet.routeSpeed = cfg.getShort(PKEYS::KROUTE_SPEED, 130);
    gpsBaud = cfg.getShort(PKEYS::KGPS_SPEED, GPS_BAUD_AUTO);
    // Move a stored AUTO from index 3 to 4 once, then stamp the schema
    if (cfg.getShort(PKEYS::KCFG_VER, 0) < 1)
    {
        if (gpsBaud == GPS_BAUD_AUTO_LEGACY)
            gpsBaud = GPS_BAUD_AUTO;
        cfg.saveShort(PKEYS::KGPS_SPEED, gpsBaud);
        cfg.saveShort(PKEYS::KCFG_VER, 1);
    }
    gpsUpdate = cfg.getShort(PKEYS::KGPS_RATE, GPS_RATE_DEFAULT);
    // The console can store any index: outside the tables, use the factory one
    if (gpsBaud > GPS_BAUD_AUTO)
        gpsBaud = GPS_BAUD_AUTO;
    if (gpsUpdate >= sizeof(GPS_RATE_HZ) / sizeof(GPS_RATE_HZ[0]))
        gpsUpdate = GPS_RATE_DEFAULT;
    compassPosX = cfg.getInt(PKEYS::KCOMP_X, (TFT_WIDTH / 2) - (100 * scale));
    compassPosY = cfg.getInt(PKEYS::KCOMP_Y, 80 * scale);
    coordPosX = cfg.getInt(PKEYS::KCOORD_X, (TFT_WIDTH / 2) - (90 * scale));
    coordPosY = cfg.getInt(PKEYS::KCOORD_Y, 30 * scale);
    altitudePosX = cfg.getInt(PKEYS::KALTITUDE_X, 8);
    altitudePosY = cfg.getInt(PKEYS::KALTITUDE_Y, TFT_HEIGHT - (170 * scale));
    speedPosX = cfg.getInt(PKEYS::KSPEED_X, 1);
    speedPosY = cfg.getInt(PKEYS::KSPEED_Y, TFT_HEIGHT - (130 * scale));
    sunPosX = cfg.getInt(PKEYS::KSUN_X, 170);
    sunPosY = cfg.getInt(PKEYS::KSUN_Y, TFT_HEIGHT - (170 * scale));
    defBright = cfg.getUInt(PKEYS::KDEF_BRIGT, 254);
    // Without touch or button nothing could turn the backlight back on
    #if defined(TOUCH_INPUT) || defined(POWER_SAVE)
        const uint32_t storedTimeout = cfg.getUInt(PKEYS::KSCR_TIMEOUT, 0);
        for (uint8_t minutes : SCREEN_TIMEOUT_MIN)
            if (minutes == storedTimeout)
                screenTimeout = minutes;
    #endif
    loadMapKindAndZoom();
    GPS_TX = cfg.getUInt(PKEYS::KGPS_TX, GPS_TX);
    GPS_RX = cfg.getUInt(PKEYS::KGPS_RX, GPS_RX);
    enableWeb = cfg.getBool(PKEYS::KWEB_FILE, enableWeb);
    tempOffset = cfg.getInt(PKEYS::KTEMP_OFFS, 0);
    nmeaDebugTileEnabled = cfg.getBool(PKEYS::KNMEA_DEBUG, false);
    gpxLogger.setProfile((uint8_t)cfg.getUInt(PKEYS::KLOG_PROFILE, 0));

    // Default Widgets positions
    #ifdef TDECK_ESP32S3
        compassPosX = cfg.isKey(CONFKEYS::KCOMP_X) ? cfg.getInt(CONFKEYS::KCOMP_X, compassPosX) : 162;
        compassPosY = cfg.isKey(CONFKEYS::KCOMP_Y) ? cfg.getInt(CONFKEYS::KCOMP_Y, compassPosY) : 6;
        coordPosX = cfg.isKey(CONFKEYS::KCOORD_X) ? cfg.getInt(CONFKEYS::KCOORD_X, coordPosX) : 1;
        coordPosY = cfg.isKey(CONFKEYS::KCOORD_Y) ? cfg.getInt(CONFKEYS::KCOORD_Y, coordPosY) : 10;
        altitudePosX = cfg.isKey(CONFKEYS::KALTITUDE_X) ? cfg.getInt(CONFKEYS::KALTITUDE_X, altitudePosX) : 5;
        altitudePosY = cfg.isKey(CONFKEYS::KALTITUDE_Y) ? cfg.getInt(CONFKEYS::KALTITUDE_Y, altitudePosY) : 57;
        speedPosX = cfg.isKey(CONFKEYS::KSPEED_X) ? cfg.getInt(CONFKEYS::KSPEED_X, speedPosX) : 3;
        speedPosY = cfg.isKey(CONFKEYS::KSPEED_Y) ? cfg.getInt(CONFKEYS::KSPEED_Y, speedPosY) : 94;
        sunPosX = cfg.isKey(CONFKEYS::KSUN_X) ? cfg.getInt(CONFKEYS::KSUN_X, sunPosX) : 3;
        sunPosY = cfg.isKey(CONFKEYS::KSUN_Y) ? cfg.getInt(CONFKEYS::KSUN_Y, sunPosY) : 110;
    #endif

    battery.setBatteryLevels(cfg.getFloat(PKEYS::KVMAX_BATT, 4.2f), cfg.getFloat(PKEYS::KVMIN_BATT, 3.6f));
}

/**
 * @brief Save GPS baud rate setting
 *
 * @details Saves the GPS baud rate to persistent storage and configures the GPS port
 * 			accordingly. If not using auto baud detection, switches the GPS module
 * 			(AT6558D) to the new baud rate, reopens the port at that rate, and only then
 * 			persists the module configuration.
 * 			If using auto baud detection (gpsBaud == GPS_BAUD_AUTO), the running port is left
 * 			alone: it already runs at the module rate, and the sweep happens on the next boot.
 *
 * @param gpsBaud Baud rate index to save and configure
 */
void saveGPSBaud(uint16_t gpsBaud)
{
    cfg.saveShort(PKEYS::KGPS_SPEED, gpsBaud);
    if (gpsBaud != GPS_BAUD_AUTO)
    {
        #ifdef AT6558D_GPS
            gpsPort.flush();
            gpsPort.println(GPS_BAUD_PCAS[gpsBaud]);
            gpsPort.flush();
            vTaskDelay(pdMS_TO_TICKS(200));
        #endif
        gpsPort.flush();
        gpsPort.end();
        vTaskDelay(pdMS_TO_TICKS(1000));
        gpsPort.setRxBufferSize(2048);
        gpsPort.begin(GPS_BAUD[gpsBaud], SERIAL_8N1, GPS_RX, GPS_TX);
        vTaskDelay(pdMS_TO_TICKS(1000));
        #ifdef AT6558D_GPS
            // The module drops the save command until the port runs at the new rate
            gpsPort.println("$PCAS00*01\r\n");
            gpsPort.flush();
            vTaskDelay(pdMS_TO_TICKS(1000));
            while (gpsPort.available())
                gpsPort.read();
        #endif
    }
    // AUTO: nothing to reconfigure here. The open port already matches the module
    // and the GPS task is reading it, so the rate is detected at the next boot.
}

/**
 * @brief Save GPS update rate
 *
 * @details Saves the GPS update rate to persistent storage and, if using the AT6558D GPS module,
 * 			sends the corresponding configuration commands to set the update rate.
 *
 * @param gpsUpdateRate Update rate index to save and configure
 */
void saveGPSUpdateRate(uint16_t gpsUpdateRate)
{
    cfg.saveShort(PKEYS::KGPS_RATE, gpsUpdateRate);
    #ifdef AT6558D_GPS
        gpsPort.flush();
        gpsPort.println(GPS_RATE_PCAS[gpsUpdateRate]);
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));
        // Re-decimate GSA/GSV for the new rate so the 9600 link stays within budget
        char pcas03[40];
        buildPcas03(pcas03, sizeof(pcas03), gpsUpdateRate);
        gpsPort.println(pcas03);
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));
        gpsPort.println("$PCAS00*01\r\n");
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(500));
        while (gpsPort.available())
            gpsPort.read();
    #endif
}

/**
 * @brief Save widget position
 *
 * @details Saves the X and Y coordinates of a given widget to persistent storage.
 *
 * @param widget Name of the widget (used as key prefix)
 * @param posX   X position to save
 * @param posY   Y position to save
 */
void saveWidgetPos(char *widget, uint16_t posX, uint16_t posY)
{
    char widgetX[30];
    char widgetY[30];
    snprintf(widgetX, sizeof(widgetX), "%sX", widget);
    snprintf(widgetY, sizeof(widgetY), "%sY", widget);

    cfg.saveInt(widgetX, posX);
    cfg.saveInt(widgetY, posY);
}

/**
 * @brief Save the waypoint being followed, so that it survives a restart or a power off.
 *
 * @param lat  Latitude of the waypoint in degrees.
 * @param lon  Longitude of the waypoint in degrees.
 * @param name Name of the waypoint.
 */
void saveDestination(float lat, float lon, const char *name)
{
    cfg.saveFloat(PKEYS::KDEST_LAT, lat);
    cfg.saveFloat(PKEYS::KDEST_LON, lon);
    cfg.saveString(PKEYS::KDEST_NAME, name);
    cfg.saveBool(PKEYS::KDEST_SET, true);
}

/**
 * @brief Read the saved destination.
 *
 * @param lat  Output: latitude in degrees.
 * @param lon  Output: longitude in degrees.
 * @param name Output: name of the waypoint.
 * @return True when there is one.
 */
bool loadDestination(float &lat, float &lon, String &name)
{
    if (!cfg.getBool(PKEYS::KDEST_SET, false))
        return false;
    lat = cfg.getFloat(PKEYS::KDEST_LAT, 0.0f);
    lon = cfg.getFloat(PKEYS::KDEST_LON, 0.0f);
    name = cfg.getString(PKEYS::KDEST_NAME, "");
    return true;
}

/**
 * @brief Forget the saved destination. Without one, nothing is written.
 */
void clearDestination()
{
    if (cfg.getBool(PKEYS::KDEST_SET, false))
        cfg.saveBool(PKEYS::KDEST_SET, false);
}
