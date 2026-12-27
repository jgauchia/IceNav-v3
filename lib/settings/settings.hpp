/**
 * @file settings.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Settings functions
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <EasyPreferences.hpp>
#include <NMEAGPS.h>
#include "globalGpxDef.h"
#include "tft.hpp"
#include "gps.hpp"
#include "battery.hpp"
#include "compass.hpp"
#include "mapCatalog.hpp"

/**
 * @brief Map and Zoom configuration variables
 *
 */
extern uint8_t minZoom;         /**< Minimum Zoom Level */
extern uint8_t maxZoom;         /**< Maximum Zoom Level */
extern uint8_t zoom;            /**< Current Zoom Level */
extern uint8_t defBright;       /**< Default screen brightness */
extern uint8_t screenTimeout;   /**< Minutes without input before the backlight turns off, 0 = never */
extern uint8_t defaultZoom;     /**< Default Zoom Value */

inline constexpr uint8_t SCREEN_TIMEOUT_MIN[] = {0, 1, 2, 5, 10}; /**< Selectable screen timeouts, in minutes */

/** 
 * @brief UI and toolbar settings
 *
 */
extern bool showMapToolBar;     /**< Show Map Toolbar */

/** 
 *@brief GPS and sensor settings
 *
 */
extern uint16_t gpsBaud;        /**< GPS Baud Rate */
extern uint16_t gpsUpdate;      /**< GPS Update rate (Hz or ms) */
extern uint16_t compassPosX;    /**< Compass widget position X */
extern uint16_t compassPosY;    /**< Compass widget position Y */
extern uint16_t coordPosX;      /**< Coordinates widget position X */
extern uint16_t coordPosY;      /**< Coordinates widget position Y */
extern uint16_t altitudePosX;   /**< Altitude widget position X */
extern uint16_t altitudePosY;   /**< Altitude widget position Y */
extern uint16_t speedPosX;      /**< Speed widget position X */
extern uint16_t speedPosY;      /**< Speed widget position Y */
extern uint16_t sunPosX;        /**< Sunrise/Sunset widget position X */
extern uint16_t sunPosY;        /**< Sunrise/Sunset widget position Y */

/** 
 * @brief System and environment settings 
 *
 */
extern bool enableWeb;          /**< Enable or disable web file server */
extern int8_t tempOffset;       /**< BME temperature sensor offset */
extern bool nmeaDebugTileEnabled; /**< Show the NMEA debug tile */

/**
 * @brief Structure for map settings
 *
 * @details Contains configuration flags for displaying and interacting with the map UI,
 *          such as compass, speed, map type, and scale settings.
 */
struct MAP
{
    bool showMapCompass;    /**< Show compass in map screen */
    bool compassRotation;   /**< Enable compass rotation in map screen */
    bool mapRotationComp;   /**< Rotate map with compass heading */
    bool showMapSpeed;      /**< Show speed in map screen */
    bool vectorMap;         /**< Map type: true for vector, false for rendered */
    bool pmtilesMap;        /**< Vector map type: true for PMTiles, false for the custom vector map */
    bool showMapScale;      /**< Show map scale on screen */
    bool showClimb;         /**< Show Climb analyzer */
    bool map3D;             /**< Enable pseudo-3D perspective view */
};
extern MAP mapSet; /**< Global instance for map settings */

/**
 * @brief Structure for navigation settings
 *
 * @details Contains navigation configuration 
 */
struct NAVIGATION
{
    bool simNavigation;     /**< Indicates whether navigation simulation mode is enabled or disabled. */
    uint16_t routeSpeed;    /**< Max speed (km/h) for A* heuristic: 130=car, 25=bike, 5=walk. Selects ROUTE/CAR|BIKE|WALK/ROUTE.bin on SD card. */
};
extern NAVIGATION navSet; /**< Global instance for navigation settings */

void loadPreferences();
void saveMapKind(MapKind kind);
MapKind activeMapKind();
uint8_t stepMapZoom(uint8_t level, bool up);

void saveGPSBaud(uint16_t gpsBaud);
void saveGPSUpdateRate(uint16_t gpsUpdateRate);
void saveWidgetPos(char *widget, uint16_t posX, uint16_t posY);
void saveDestination(float lat, float lon, const char *name);
bool loadDestination(float &lat, float &lon, String &name);
void clearDestination();