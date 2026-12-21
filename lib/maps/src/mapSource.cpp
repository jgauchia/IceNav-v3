/**
 * @file mapSource.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  What the map sources share, and the pick of the active one
 * @version 0.3.3
 * @date 2026-12
 */

#include "mapSource.hpp"

/**
 * @brief Picks the source of the map type in the settings, which only changes with a restart.
 *
 * @return Source of the active map type.
 */
Maps::MapSource* Maps::pickSource()
{
    switch (activeMapKind())
    {
        case MapKind::Png:
        {
            static PngSource png(*this);
            return &png;
        }
        case MapKind::Pmtiles:
        {
            static PmtilesSource pmtiles(*this);
            return &pmtiles;
        }
        default:
        {
            static VectorSource vector(*this);
            return &vector;
        }
    }
}

/**
 * @brief Reserves the PSRAM pools of the decoded features, before the render task starts.
 */
void Maps::MapSource::start()
{
    maps.reserveVectorPools();
}

/**
 * @brief Paints the features of a tile into its pool slot.
 *
 * @param slot    Claimed pool slot.
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param paintUs Accumulator for the paint time, null outside the render pass.
 * @return True when the archive has the tile and the slot was filled.
 */
bool Maps::MapSource::renderTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs)
{
    return maps.fillVectorTile(slot, tileX, tileY, zoom, paintUs);
}

/**
 * @brief Paints a tile the archive lacks: the paper colour.
 *
 * @param x Screen column of the tile.
 * @param y Screen row of the tile.
 */
void Maps::MapSource::drawMissingTile(int16_t x, int16_t y)
{
    maps.mapSprite.fillRect(x, y, mapTileSize, mapTileSize, TFT_WHITE);
}
