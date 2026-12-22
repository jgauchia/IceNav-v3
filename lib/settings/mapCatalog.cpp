/**
 * @file mapCatalog.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Map types and zoom levels available on the SD card
 * @version 0.4.0
 * @date 2026-12
 */

#include "mapCatalog.hpp"
#include <dirent.h>
#include <cctype>
#include <strings.h>

static constexpr const char *mapKindFolder[MAP_KIND_COUNT] = {"/sdcard/MAP", "/sdcard/NAVMAP", "/sdcard/PMTILES"}; /**< Folder scanned per map type */
static constexpr const char *mapKindSuffix[MAP_KIND_COUNT] = {"", ".nav", ".pmtiles"}; /**< File name ending after the zoom digits */
static constexpr const char *mapKindLabel[MAP_KIND_COUNT] = {"PNG", "VECTOR", "PMTILES"}; /**< Map type name shown in the UI */

static uint32_t zoomMask[MAP_KIND_COUNT] = {0, 0, 0}; /**< One bit per available zoom level, per map type */

/**
 * @brief Read the zoom level from a map folder or file name.
 *
 * @details The whole name must match: digits for PNG folders, Z{n}.nav or Z{n}.pmtiles for packs, any case.
 *
 * @param name Directory entry name.
 * @param kind Map type the entry belongs to.
 * @param zoomOut Zoom level read from the name.
 * @return True when the name is a valid zoom level for that map type.
 */
static bool parseZoomName(const char *name, MapKind kind, uint8_t &zoomOut)
{
    const char *cursor = name;
    if (kind != MapKind::Png)
    {
        if (*cursor != 'Z' && *cursor != 'z')
            return false;
        cursor++;
    }

    uint32_t value = 0;
    uint8_t digits = 0;
    while (isdigit((unsigned char)*cursor) && digits < 3)
    {
        value = value * 10 + (uint32_t)(*cursor - '0');
        cursor++;
        digits++;
    }
    if (digits == 0 || value > MAP_ZOOM_LIMIT)
        return false;
    if (strcasecmp(cursor, mapKindSuffix[(uint8_t)kind]) != 0)
        return false;

    zoomOut = (uint8_t)value;
    return true;
}

/**
 * @brief List the folder of a map type and collect its zoom levels.
 *
 * @param kind Map type to scan.
 * @return Bit mask with one bit set per zoom level found.
 */
static uint32_t scanMapFolder(MapKind kind)
{
    DIR *dir = opendir(mapKindFolder[(uint8_t)kind]);
    if (dir == nullptr)
        return 0;

    uint32_t mask = 0;
    struct dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr)
    {
        bool isFolder = entry->d_type == DT_DIR;
        if (isFolder != (kind == MapKind::Png))
            continue;
        uint8_t level = 0;
        if (parseZoomName(entry->d_name, kind, level))
            mask |= 1UL << level;
    }
    closedir(dir);
    return mask;
}

/**
 * @brief Scan the SD card map folders and record the zoom levels of every map type.
 */
void scanMapCatalog()
{
    for (uint8_t kind = 0; kind < MAP_KIND_COUNT; kind++)
        zoomMask[kind] = scanMapFolder((MapKind)kind);
}

/**
 * @brief Check whether a map type has at least one zoom level on the SD card.
 *
 * @param kind Map type.
 * @return True when the map type is available.
 */
bool isMapKindAvailable(MapKind kind)
{
    return zoomMask[(uint8_t)kind] != 0;
}

/**
 * @brief Check whether any map type is available on the SD card.
 *
 * @return True when at least one map type has a zoom level.
 */
bool hasAnyMapKind()
{
    for (uint8_t kind = 0; kind < MAP_KIND_COUNT; kind++)
        if (zoomMask[kind] != 0)
            return true;
    return false;
}

/**
 * @brief First available map type in PNG, VECTOR, PMTILES order.
 *
 * @return First available map type, or PNG when none is available.
 */
MapKind firstAvailableMapKind()
{
    for (uint8_t kind = 0; kind < MAP_KIND_COUNT; kind++)
        if (zoomMask[kind] != 0)
            return (MapKind)kind;
    return MapKind::Png;
}

/**
 * @brief Display name of a map type.
 *
 * @param kind Map type.
 * @return Name shown in the UI.
 */
const char *mapKindName(MapKind kind)
{
    return mapKindLabel[(uint8_t)kind];
}

/**
 * @brief Lowest zoom level of a map type.
 *
 * @param kind Map type.
 * @return Lowest zoom level, or 0 when the map type is not available.
 */
uint8_t minZoomOf(MapKind kind)
{
    uint32_t mask = zoomMask[(uint8_t)kind];
    if (mask == 0)
        return 0;
    return (uint8_t)__builtin_ctz(mask);
}

/**
 * @brief Highest zoom level of a map type.
 *
 * @param kind Map type.
 * @return Highest zoom level, or 0 when the map type is not available.
 */
uint8_t maxZoomOf(MapKind kind)
{
    uint32_t mask = zoomMask[(uint8_t)kind];
    if (mask == 0)
        return 0;
    return (uint8_t)(31 - __builtin_clz(mask));
}

/**
 * @brief Next available zoom level above the given one, skipping missing levels.
 *
 * @param kind Map type.
 * @param zoom Current zoom level.
 * @return Next zoom level, or the same one when there is none above.
 */
uint8_t nextZoomOf(MapKind kind, uint8_t zoom)
{
    if (zoom >= MAP_ZOOM_LIMIT)
        return zoom;
    uint32_t above = zoomMask[(uint8_t)kind] & ~((2UL << zoom) - 1);
    if (above == 0)
        return zoom;
    return (uint8_t)__builtin_ctz(above);
}

/**
 * @brief Previous available zoom level below the given one, skipping missing levels.
 *
 * @param kind Map type.
 * @param zoom Current zoom level.
 * @return Previous zoom level, or the same one when there is none below.
 */
uint8_t prevZoomOf(MapKind kind, uint8_t zoom)
{
    uint8_t level = zoom > MAP_ZOOM_LIMIT + 1 ? MAP_ZOOM_LIMIT + 1 : zoom;
    uint32_t below = zoomMask[(uint8_t)kind] & ((1UL << level) - 1);
    if (below == 0)
        return zoom;
    return (uint8_t)(31 - __builtin_clz(below));
}

/**
 * @brief Fit a zoom level to the levels a map type has.
 *
 * @param kind Map type.
 * @param zoom Requested zoom level.
 * @return The same level when it exists, else the last one below it, else the lowest one.
 */
uint8_t fitZoomOf(MapKind kind, uint8_t zoom)
{
    uint32_t mask = zoomMask[(uint8_t)kind];
    if (mask == 0)
        return zoom;
    uint8_t level = zoom > MAP_ZOOM_LIMIT ? MAP_ZOOM_LIMIT : zoom;
    uint32_t atOrBelow = mask & ((2UL << level) - 1);
    if (atOrBelow == 0)
        return minZoomOf(kind);
    return (uint8_t)(31 - __builtin_clz(atOrBelow));
}
