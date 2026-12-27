/**
 * @file pngSource.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  The PNG source of the map engine: one rendered file per tile, decoded into its slot
 * @version 0.4.0
 * @date 2026-12
 */

#include "mapSource.hpp"
#include "pngTile.hpp"
#include "esp_timer.h"
#include <cerrno>
#include <cstdio>

/**
 * @brief Keeps the feature pools unreserved: a PNG map never decodes features.
 */
void Maps::PngSource::start()
{
}

/**
 * @brief Decodes the PNG file of a tile into its pool slot.
 *
 * @param slot    Claimed pool slot.
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param paintUs Accumulator for the decode time, null outside the render pass.
 * @return True when the file exists and was decoded.
 */
bool Maps::PngSource::renderTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs)
{
    const int64_t decodeMarkUs = esp_timer_get_time();
    char tilePath[128];
    snprintf(tilePath, sizeof(tilePath), mapRenderFolder, zoom, tileX, tileY);
    maps.tileDecodeSprite.setBuffer(maps.tilePixels(slot), mapTileSize, mapTileSize, 16);
    PngTile::load(tilePath);
    maps.readNextTileAhead(zoom);
    const bool drawn = PngTile::draw(maps.tileDecodeSprite, tilePath);
    if (paintUs != nullptr)
        *paintUs += (uint32_t)(esp_timer_get_time() - decodeMarkUs);
    return drawn;
}

/**
 * @brief Starts reading the next PNG file into the second file buffer.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 */
void Maps::PngSource::readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    char tilePath[128];
    snprintf(tilePath, sizeof(tilePath), mapRenderFolder, zoom, tileX, tileY);
    PngTile::startReadAhead(tilePath);
}

/**
 * @brief Paints a tile with no file: the no-map image on black.
 *
 * @param x Screen column of the tile.
 * @param y Screen row of the tile.
 */
void Maps::PngSource::drawMissingTile(int16_t x, int16_t y)
{
    maps.mapSprite.fillRect(x, y, mapTileSize, mapTileSize, TFT_BLACK);
    maps.mapSprite.drawPngFile(noMapFile, x + mapTileSize / 2 - 50, y + mapTileSize / 2 - 50);
}

/**
 * @brief Looks for the PNG file of a tile.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return Unknown when the card fails: only a missing file proves that there is no map.
 */
MapCoverage Maps::PngSource::tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    char tilePath[128];
    snprintf(tilePath, sizeof(tilePath), mapRenderFolder, zoom, tileX, tileY);
    errno = 0;
    if (storage.exists(tilePath))
        return MapCoverage::Covered;
    return errno == ENOENT ? MapCoverage::Missing : MapCoverage::Unknown;
}
