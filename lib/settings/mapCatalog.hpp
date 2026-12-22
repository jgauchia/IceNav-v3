/**
 * @file mapCatalog.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Map types and zoom levels available on the SD card
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <cstdint>

/**
 * @brief Map type, stored as the mapType preference.
 */
enum class MapKind : uint8_t
{
    Png = 0,     /**< Rendered PNG tiles in /sdcard/MAP/{z} */
    Vector = 1,  /**< Custom vector map packs /sdcard/NAVMAP/Z{z}.nav */
    Pmtiles = 2  /**< PMTiles archives /sdcard/PMTILES/Z{z}.pmtiles */
};

static constexpr uint8_t MAP_KIND_COUNT = 3;   /**< Number of map types */
static constexpr uint8_t MAP_ZOOM_LIMIT = 21;  /**< Highest zoom accepted from a file name */

void scanMapCatalog();
bool isMapKindAvailable(MapKind kind);
bool hasAnyMapKind();
MapKind firstAvailableMapKind();
const char *mapKindName(MapKind kind);
uint8_t minZoomOf(MapKind kind);
uint8_t maxZoomOf(MapKind kind);
uint8_t nextZoomOf(MapKind kind, uint8_t zoom);
uint8_t prevZoomOf(MapKind kind, uint8_t zoom);
uint8_t fitZoomOf(MapKind kind, uint8_t zoom);
