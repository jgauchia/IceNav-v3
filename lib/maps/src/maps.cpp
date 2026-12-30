/**
 * @file maps.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  Maps draw class
 * @version 0.4.0
 * @date 2026-12
 */

#include "maps.hpp"
#include "mapSource.hpp"
#include "varint.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cmath>
#include <climits>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <new>
#include "tasks.hpp"
#include "mainScr.hpp"
#include "navContext.hpp"
#if defined(CONFIG_IDF_TARGET_ESP32P4)
#include "driver/ppa.h"
#include "esp_cache.h"
#endif

#include "../../images/src/waypoint.h"

extern Gps gps;
static const char* TAG = "MAPS";

static uint32_t passCounter = 0;
static uint32_t totalUs = 0;
static uint32_t tpaintUs = 0;
static uint32_t slotsPainted = 0;
static uint32_t slotsReused = 0;
static uint32_t tilesRendered = 0;
static uint32_t fillPx = 0;
static uint32_t linePx = 0;

struct RibbonVertex
{
    float x = 0.0f;
    float y = 0.0f;
    float half = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
};

static RibbonVertex ribbonPrev;
static RibbonVertex ribbonCur;
static uint16_t* ribbonBuf = nullptr;
static uint32_t ribbonStride = 0;
static int16_t ribbonWidth = 0;
static int16_t ribbonHeight = 0;
static int16_t ribbonClipTop = 0;
static uint16_t ribbonColor = 0;
static int ribbonStage = 0;

static uint8_t* tilePoolBuf = nullptr;
static uint8_t tilePoolSlots = 0;
static constexpr uint8_t TILE_POOL_MAX_SLOTS = Maps::MAX_TILES_GRID * Maps::MAX_TILES_GRID;
static uint64_t tilePoolKey[TILE_POOL_MAX_SLOTS] = {};
static uint32_t tilePoolUse[TILE_POOL_MAX_SLOTS] = {};
static bool tilePoolMissing[TILE_POOL_MAX_SLOTS] = {};
static bool tilePoolNoMap[TILE_POOL_MAX_SLOTS] = {};
static uint32_t tilePoolClock = 0;

// Span of one decoded 3D cell inside a priority list, for a source that does not shift cells: the cells
// are decoded one after another.
struct P3DLayerRange
{
    uint16_t begin;
    uint16_t end;
};
static P3DLayerRange p3dLayerRange[TILE_POOL_MAX_SLOTS][16] = {};
static P3DLayerRange p3dCasingRange[TILE_POOL_MAX_SLOTS][16] = {};

/**
 * @brief Clears the instrumentation counters of a render pass.
 */
static inline void resetPassCounters()
{
    totalUs = 0;
    tpaintUs = 0;
    slotsPainted = 0;
    slotsReused = 0;
    tilesRendered = 0;
    fillPx = 0;
    linePx = 0;
}

/**
 * @brief Map Class constructor
 */
Maps::Maps() : gridZoom(0),
               gridStale(true),
               mapTlX(-1),
               mapTlY(-1),
               lastRenderedHeading(0xFFFF),
               lastRenderedArrowPos({-32768, -32768}),
               mapTilt(60.0f),
               focalLength(300.0f)
{
    static_assert(Maps::MAX_FEATURE_POOL_SIZE <= 65535U,
        "featurePool index stored as uint16_t — pool size must not exceed 65535");
    }

/**
 * @brief Allocate the PSRAM pools of the decoded features.
 *
 * @details Called from initMap() by the sources that decode features, before the render task starts: a PNG map
 *          keeps none of this memory.
 */
void Maps::reserveVectorPools()
{
    projBuf32X.reserve(MAX_POLYGON_POINTS);
    projBuf32Y.reserve(MAX_POLYGON_POINTS);
    decodedCoords.reserve(MAX_POLYGON_POINTS * 2);
    edgePool.reserve(EDGE_POOL_RESERVE);
    edgeBuckets.resize(tileHeight, -1);
    featurePool.reserve(MAX_FEATURE_POOL_SIZE);

    for (int i = 0; i < 16; i++)
    {
        layers[i].reserve(MAX_FEATURE_POOL_SIZE / 4);
        layersCasing[i].reserve(MAX_FEATURE_POOL_SIZE / 8);
        layersText[i].reserve(MAX_FEATURE_POOL_SIZE / 16);
    }
    layers[12].reserve(MAX_LAYER_INDEXES);

    ringEndsCache.reserve(MAX_POLYGON_POINTS);
    placedLabelsCache.reserve(MAX_PLACED_LABELS);
}

/**
 * @brief Allocate the sync primitives and start the render task.
 *
 * @details Split out of the constructor so it runs from setup(), when PSRAM and
 *          the FreeRTOS scheduler are available.
 */
void Maps::initResources()
{
    mapMutex = xSemaphoreCreateRecursiveMutex();
    mapEventGroup = xEventGroupCreate();
    xTaskCreatePinnedToCore(mapRenderTask, "MapRenderTask", 6144, this, 2, &mapRenderTaskHandle, 0);
}

/**
 * @brief Computes the Mercator northing (merc_n) from a latitude in degrees.
 *
 * @details Shared helper used by lat2posy() and lat2tiley() to avoid duplicating
 *          the same trigonometric projection calculation.
 *
 * @param f_lat Latitude in degrees.
 * @return Mercator northing value (natural log of the secant-tangent term).
 */
static float calcMercatorN(float f_lat)
{
    float lat_rad = f_lat * static_cast<float>(M_PI) / 180.0f;
    return logf(tanf(lat_rad) + 1.0f / cosf(lat_rad));
}

/**
 * @brief Get pixel X position from longitude
 *
 * @param f_lon Longitude coordinate.
 * @param zoom Zoom level.
 * @param tileSize Size of the map tile in pixels.
 * @return Pixel X position within the tile.
 */
uint16_t Maps::lon2posx(float f_lon, uint8_t zoom, uint16_t tileSize)
{
    uint32_t scale = 1 << zoom;
    return static_cast<uint16_t>(((f_lon + 180.0f) / 360.0f * scale * tileSize)) % tileSize;
}

/**
 * @brief Get pixel Y position from latitude
 *
 * @param f_lat Latitude coordinate.
 * @param zoom Zoom level.
 * @param tileSize Size of the map tile in pixels.
 * @return Pixel Y position within the tile.
 */
uint16_t Maps::lat2posy(float f_lat, uint8_t zoom, uint16_t tileSize)
{
    float merc_n = calcMercatorN(f_lat);
    uint32_t scale = 1 << zoom;
    float total_scale = scale * tileSize;
    return static_cast<uint16_t>(((1.0f - merc_n / static_cast<float>(M_PI)) / 2.0f * total_scale)) % tileSize;
}

/**
 * @brief Get TileX for OSM files
 *
 * @param f_lon Longitude coordinate.
 * @param zoom Zoom level.
 * @return X tile index.
 */
uint32_t Maps::lon2tilex(float f_lon, uint8_t zoom)
{
    uint32_t scale = 1 << zoom;
    float rawTile = (f_lon + 180.0f) / 360.0f * scale;
    rawTile += 1e-6f;
    return static_cast<uint32_t>(rawTile);
}

/**
 * @brief Get TileY for OSM files
 *
 * @param f_lat Latitude coordinate.
 * @param zoom Zoom level.
 * @return Y tile index.
 */
uint32_t Maps::lat2tiley(float f_lat, uint8_t zoom)
{
    float merc_n = calcMercatorN(f_lat);
    uint32_t scale = 1 << zoom;
    float rawTile = (1.0f - merc_n / static_cast<float>(M_PI)) / 2.0f * scale;
    rawTile += 1e-6f;
    return static_cast<uint32_t>(rawTile);
}

/**
 * @brief Get Longitude from tile X
 *
 * @param tileX Tile X index.
 * @param zoom Zoom level.
 * @return Longitude coordinate.
 */
float Maps::tilex2lon(uint32_t tileX, uint8_t zoom)
{
    uint32_t scale = 1 << zoom;
    return static_cast<float>(tileX) * 360.0f / scale - 180.0f;
}

/**
 * @brief Get Latitude from tile Y
 *
 * @param tileY Tile Y index.
 * @param zoom Zoom level.
 * @return Latitude coordinate.
 */
float Maps::tiley2lat(uint32_t tileY, uint8_t zoom)
{
    float scale = static_cast<float>(1 << zoom);
    float n = static_cast<float>(M_PI) * (1.0f - 2.0f * static_cast<float>(tileY) / scale);
    return 180.0f / static_cast<float>(M_PI) * atanf(sinhf(n));
}

/**
 * @brief Get map tile structure from GPS Coordinates
 * 
 * @param lon Longitude
 * @param lat Latitude
 * @param zoomLevel Zoom level
 * @param offsetX X Screen tile offset
 * @param offsetY Y Screen tile offset
 * @return Maps::MapTile structure
 */
Maps::MapTile Maps::getMapTile(float lon, float lat, uint8_t zoomLevel, int8_t offsetX, int8_t offsetY)
{
    MapTile data;
    data.tilex = Maps::lon2tilex(lon, zoomLevel) + offsetX;
    data.tiley = Maps::lat2tiley(lat, zoomLevel) + offsetY;
    data.zoom = zoomLevel;
    data.lat = lat; 
    data.lon = lon;
    return data;
}

/**
 * @brief Get geographic boundaries of a tile
 * 
 * @param tileX X Tile
 * @param tileY Y Tile
 * @param zoom Zoom level
 * @return Maps::tileBounds structure
 */
Maps::tileBounds Maps::getTileBounds(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    tileBounds bounds;
    bounds.lon_min = Maps::tilex2lon(tileX, zoom);
    bounds.lat_min = Maps::tiley2lat(tileY + 1, zoom);
    bounds.lon_max = Maps::tilex2lon(tileX + 1, zoom);
    bounds.lat_max = Maps::tiley2lat(tileY, zoom);
    return bounds;
}

/**
 * @brief Convert GPS Coordinates to screen position
 * 
 * @param lon Longitude
 * @param lat Latitude
 * @param zoomLevel Zoom level
 * @param tileSize Tile size
 * @return Maps::ScreenCoord x,y screen position
 */
Maps::ScreenCoord Maps::coord2ScreenPos(float lon, float lat, uint8_t zoomLevel, uint16_t tileSize)
{
    ScreenCoord data;
    data.posX = Maps::lon2posx(lon, zoomLevel, tileSize);
    data.posY = Maps::lat2posy(lat, zoomLevel, tileSize);
    return data;
}

/**
 * @brief Position of the GPS fix in grid pixels, measured from the grid origin.
 *
 * @details The arrow and the pivot share it, so a fix whose tile is not the grid origin
 *          still lands on the grid pixel. A fix outside the grid is clamped to its edge, so
 *          the int16_t position cannot overflow after a jump.
 *
 * @param lon Longitude of the fix.
 * @param lat Latitude of the fix.
 * @return Position in grid pixels, from the top-left corner of the grid.
 */
Maps::ScreenCoord Maps::gpsGridPosition(float lon, float lat)
{
    const int32_t gpsTileX = (int32_t)Maps::lon2tilex(lon, zoomLevel);
    const int32_t gpsTileY = (int32_t)Maps::lat2tiley(lat, zoomLevel);
    ScreenCoord pos = coord2ScreenPos(lon, lat, zoomLevel, mapTileSize);

    int32_t tileDx = gpsTileX - (int32_t)mapTlX;
    int32_t tileDy = gpsTileY - (int32_t)mapTlY;
    if (tilesGrid > 0)
    {
        tileDx = std::clamp<int32_t>(tileDx, 0, tilesGrid - 1);
        tileDy = std::clamp<int32_t>(tileDy, 0, tilesGrid - 1);
    }

    pos.posX = (int16_t)(tileDx * mapTileSize + pos.posX);
    pos.posY = (int16_t)(tileDy * mapTileSize + pos.posY);
    return pos;
}

/**
 * @brief Initialize map sprites and variables
 * 
 * @param mapWidth Map width
 * @param mapHeight Map height
 */
void Maps::initMap(uint16_t mapWidth, uint16_t mapHeight)
{
    const uint16_t maxScreenDim = std::max(mapHeight, mapWidth);
    uint8_t neededGrid = 3;
    while ((neededGrid * mapTileSize - maxScreenDim) / 2 < mapTileSize / 2)
        neededGrid++;
    if (neededGrid > MAX_TILES_GRID)
    {
        ESP_LOGW(TAG, "MAP %ux%u needs grid %u, capped at %u",
                 (unsigned)mapWidth,
                 (unsigned)mapHeight,
                 (unsigned)neededGrid,
                 (unsigned)MAX_TILES_GRID);
        neededGrid = MAX_TILES_GRID;
    }
    Maps::tilesGrid = neededGrid;
    Maps::tileWidth = neededGrid * mapTileSize;
    Maps::tileHeight = neededGrid * mapTileSize;

    source = pickSource();
    source->start();
    initResources();
    Maps::mapScrHeight = mapHeight;
    Maps::mapScrWidth = mapWidth;
    constexpr float referenceHeight = 480.0f - statusBarHeight;
    Maps::focalLength = 300.0f * (static_cast<float>(mapHeight) / referenceHeight);
    Maps::tiltCos = cosf(Maps::mapTilt * (static_cast<float>(M_PI) / 180.0f));
    Maps::mapSprite.createSprite(mapWidth, mapHeight);
    Maps::mapBuffer = Maps::mapSprite.getBuffer();
    Maps::skyPainted = false;
    Maps::currentMapTile = {};
    Maps::navArrowPosition = {0, 0};
}

/**
 * @brief Load the VLW map font once into PSRAM to avoid per-glyph file access
 */
void Maps::loadMapFont()
{
    if (Maps::fontData)
        return;
    FILE* fontFile = std::fopen("/spiffs/font/font.vlw", "rb");
    if (!fontFile)
        return;
    std::fseek(fontFile, 0, SEEK_END);
    long fileSize = std::ftell(fontFile);
    std::fseek(fontFile, 0, SEEK_SET);
    uint8_t* buffer = nullptr;
    if (fileSize > 0)
        buffer = static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(fileSize), MALLOC_CAP_SPIRAM));
    if (!buffer)
    {
        std::fclose(fontFile);
        return;
    }
    size_t readBytes = std::fread(buffer, 1, static_cast<size_t>(fileSize), fontFile);
    std::fclose(fontFile);
    if (readBytes != static_cast<size_t>(fileSize))
    {
        heap_caps_free(buffer);
        return;
    }
    Maps::fontData = buffer;
    Maps::mapSprite.loadFont(Maps::fontData);
}

/**
 * @brief Creates the scratch sprite used to rotate one label with the map.
 *
 * @details The PSRAM buffer is allocated once at the largest label the rotation accepts.
 *          Each label then uses a logical crop of that buffer, so the rotation reads only
 *          the pixels the text occupies instead of the whole scratch.
 *
 * @return True when the scratch is ready to draw labels.
 */
bool Maps::ensureLabelSprite()
{
    if (labelSpriteReady)
        return true;
    if (Maps::fontData == nullptr)
        Maps::loadMapFont();
    if (Maps::fontData == nullptr)
        return false;

    const size_t bufferSize = (size_t)LABEL_SPRITE_W * LABEL_SPRITE_H * 2;
    labelSpriteBuf = static_cast<uint8_t*>(heap_caps_malloc(bufferSize, MALLOC_CAP_SPIRAM));
    if (labelSpriteBuf == nullptr)
        return false;

    labelSprite.setPsram(true);
    labelSprite.setColorDepth(16);
    labelSprite.setBuffer(labelSpriteBuf, LABEL_SPRITE_W, LABEL_SPRITE_H, 16);
    labelSprite.loadFont(Maps::fontData);
    labelSpriteReady = true;
    return true;
}

/**
 * @brief Reassign map buffer pointer
 */
void Maps::createMapScrSprites()
{
    Maps::mapBuffer = Maps::mapSprite.getBuffer();
}

/**
 * @brief Latitude and longitude bounds of the grid the current pass renders into.
 *
 * @details Built from the tile bounds of the two opposite grid corners. Kept in geographic space on purpose: the
 *          pixel space of latLonToPixel() is an int16_t, so a point far from the grid origin saturates
 *          and cannot be used to reject work.
 *
 * @param[out] bounds Geographic bounds of the grid.
 * @return True when the bounds are usable, false when the grid is not set up yet.
 */
bool Maps::trackViewBounds(tileBounds& bounds)
{
    if (tilesGrid < 1)
        return false;
    const tileBounds firstBounds = getTileBounds((uint32_t)mapTlX, (uint32_t)mapTlY, gridZoom);
    const tileBounds lastBounds = getTileBounds((uint32_t)(mapTlX + tilesGrid - 1),
                                                (uint32_t)(mapTlY + tilesGrid - 1),
                                                gridZoom);
    bounds.lat_min = fminf(firstBounds.lat_min, lastBounds.lat_min);
    bounds.lat_max = fmaxf(firstBounds.lat_max, lastBounds.lat_max);
    bounds.lon_min = fminf(firstBounds.lon_min, lastBounds.lon_min);
    bounds.lon_max = fmaxf(firstBounds.lon_max, lastBounds.lon_max);
    return bounds.lat_min <= bounds.lat_max && bounds.lon_min <= bounds.lon_max;
}

static void fillQuadRaw(uint16_t* buf, uint32_t stride, int16_t ax, int16_t ay, int16_t bx,
                        int16_t by, int16_t cx, int16_t cy, int16_t dx, int16_t dy,
                        uint16_t rawColor, int16_t w, int16_t h, int16_t clipTop);

/**
 * @brief Maps a grid-canvas pixel to the destination the composition paints into.
 *
 * @details A plain shift for the cropped view, the affine the canvas rotation used to
 *          apply for the rotated one, so tiles, track and waypoint stay registered.
 *
 * @param view Transform to apply, or nullptr to leave the point untouched.
 * @param cx Grid-canvas X.
 * @param cy Grid-canvas Y.
 * @param[out] vx Destination X.
 * @param[out] vy Destination Y.
 */
void Maps::viewPoint(const ViewXform* view, int16_t cx, int16_t cy, int16_t& vx, int16_t& vy) const
{
    if (view == nullptr)
    {
        vx = cx;
        vy = cy;
        return;
    }
    if (view->rotate)
    {
        const float dx = (float)cx - view->pivX;
        const float dy = (float)cy - view->pivY;
        vx = (int16_t)lroundf((float)mapScrWidth * 0.5f + view->cosA * dx - view->sinA * dy);
        vy = (int16_t)lroundf((float)mapScrHeight * 0.5f + view->sinA * dx + view->cosA * dy);
    }
    else
    {
        vx = (int16_t)(cx + view->offX);
        vy = (int16_t)(cy + view->offY);
    }
}

/**
 * @brief Screen width of the track at the current zoom, from a small table of stops.
 *
 * @details Screen pixels, not ground: it grows sublinearly with the zoom, as a styled map does,
 *          instead of doubling with it.
 *
 * @return Width in screen pixels.
 */
uint8_t Maps::trackWidthPx() const
{
    static const uint8_t widths[] = {3, 4, 5, 6, 8, 10};

    return widths[std::clamp((int)zoomLevel - 12, 0, 5)];
}

/**
 * @brief Pixel position of a track point in the grid.
 *
 * @details The projection is trigonometry in software, so it is done once per point and kept in it.
 *          It depends only on the coordinates, which never change, so nothing has to invalidate it.
 *
 * @param point Track point; the caller holds the route mutex.
 * @param[out] px Horizontal pixel relative to the grid.
 * @param[out] py Vertical pixel relative to the grid.
 */
void Maps::trackPointPixel(wayPoint& point, int16_t& px, int16_t& py)
{
    if (point.worldX == 0 || point.worldY == 0)
    {
        const float worldSize = static_cast<float>(1u << TRACK_WORLD_ZOOM) * 256.0f;
        point.worldX = static_cast<int32_t>((point.lon + 180.0f) / 360.0f * worldSize);
        point.worldY = static_cast<int32_t>((1.0f - calcMercatorN(point.lat) / static_cast<float>(M_PI)) / 2.0f * worldSize);
    }
    const int shift = TRACK_WORLD_ZOOM - gridZoom;
    // Saturate instead of wrapping, as latLonToPixel() does.
    const int32_t limit = 22000;
    const int32_t x = (point.worldX >> shift) - static_cast<int32_t>(mapTlX * 256.0f);
    const int32_t y = (point.worldY >> shift) - static_cast<int32_t>(mapTlY * 256.0f);
    px = static_cast<int16_t>(std::max(-limit, std::min(limit, x)));
    py = static_cast<int16_t>(std::max(-limit, std::min(limit, y)));
}

/**
 * @brief Walks the track segments the 2D and the pseudo-3D passes share.
 *
 * @details Culls by geographic bounds: far from the origin the pixel space saturates. Each caller only differs in
 *          how it maps and draws a pair of points.
 *
 * @param begin   Opens the ribbon.
 * @param end     Closes the ribbon at every break.
 * @param segment Receives one pair of consecutive points, in pixel space.
 */
template <typename BeginFn, typename EndFn, typename SegmentFn>
void Maps::forEachTrackSegment(BeginFn begin, EndFn end, SegmentFn segment)
{
    xSemaphoreTake(navCtx.routeMutex, portMAX_DELAY);
    if (navCtx.trackData.size() < 2)
    {
        xSemaphoreGive(navCtx.routeMutex);
        return;
    }

    tileBounds viewBounds;
    const bool haveBounds = trackViewBounds(viewBounds);
    begin();

    const int lastIdx = (int)navCtx.trackData.size() - 1;
    TrackSegment wholeTrack;
    const TrackSegment* segments = navCtx.trackIndex.data();
    size_t segmentCount = navCtx.trackIndex.size();
    if (segmentCount == 0)
    {
        wholeTrack.startIdx = 0;
        wholeTrack.endIdx = lastIdx;
        segments = &wholeTrack;
        segmentCount = 1;
    }

    for (size_t s = 0; s < segmentCount; s++)
    {
        const TrackSegment& seg = segments[s];
        if (seg.endIdx < 1)
        {
            end();
            continue;
        }
        if (haveBounds && segmentCount > 1 &&
            (seg.maxLat < viewBounds.lat_min || seg.minLat > viewBounds.lat_max ||
             seg.maxLon < viewBounds.lon_min || seg.minLon > viewBounds.lon_max))
        {
            end();
            continue;
        }

        const int firstIdx = seg.startIdx > 0 ? seg.startIdx - 1 : 0;
        int16_t prevX = 0;
        int16_t prevY = 0;
        trackPointPixel(navCtx.trackData[firstIdx], prevX, prevY);
        const int endIdx = seg.endIdx < lastIdx ? seg.endIdx : lastIdx;
        for (int i = firstIdx + 1; i <= endIdx; i++)
        {
            int16_t curX = 0;
            int16_t curY = 0;
            trackPointPixel(navCtx.trackData[i], curX, curY);
            segment(prevX, prevY, curX, curY);
            prevX = curX;
            prevY = curY;
        }
    }

    end();
    xSemaphoreGive(navCtx.routeMutex);
}

/**
 * @brief Draw current track on map
 *
 * @details Emits the track as one ribbon of quads, the emitter the pseudo-3D pass already uses,
 *          clipped to the canvas the ribbon paints into.
 *
 * @param map Target sprite.
 * @param view Grid-canvas to destination mapping, or nullptr to draw unshifted.
 */
void Maps::drawTrack(MapCanvas& map, const ViewXform* view)
{
    uint16_t* const trackBuf = static_cast<uint16_t*>(map.getBuffer());
    if (trackBuf == nullptr)
        return;

    const int16_t trackW = (int16_t)map.width();
    const int16_t trackH = (int16_t)map.height();
    if (trackH <= 0)
        return;

    const uint32_t trackStride = (uint32_t)(map.bufferLength() / ((size_t)trackH * 2));
    const uint16_t trackColor = (uint16_t)((0x6298u >> 8) | (0x6298u << 8));
    const float trackHalf = (float)trackWidthPx() * 0.5f;
    const uint32_t linePxStart = linePx;

    forEachTrackSegment(
        [&]()
        {
            ribbonBegin(trackBuf, trackStride, trackW, trackH, 0, trackColor);
        },
        [&]()
        {
            ribbonEnd();
        },
        [&](int16_t ax, int16_t ay, int16_t bx, int16_t by)
        {
            int16_t x0 = 0;
            int16_t y0 = 0;
            int16_t x1 = 0;
            int16_t y1 = 0;
            viewPoint(view, ax, ay, x0, y0);
            viewPoint(view, bx, by, x1, y1);
            // A segment can cross the canvas with both ends outside it.
            if (std::max(x0, x1) >= 0 && std::min(x0, x1) < trackW &&
                std::max(y0, y1) >= 0 && std::min(y0, y1) < trackH)
            {
                ribbonAdd((float)x0, (float)y0, trackHalf);
                ribbonAdd((float)x1, (float)y1, trackHalf);
            }
            else
                ribbonEnd();
        });

    const uint32_t trackPxDelta = linePx - linePxStart;
    linePx -= trackPxDelta;
}

/**
 * @brief Draw the waypoint marker onto the grid sprite.
 *
 * @details Stamps the marker in grid space (same coordinate frame as drawTrack) and maps it
 *          with the same transform, so it travels with the grid during scroll and rotation.
 *          Drawn only when a waypoint is set and its grid position is in range.
 *
 * @param map Target sprite.
 * @param view Grid-canvas to destination mapping, or nullptr to draw unshifted.
 */
void Maps::drawWaypoint(MapCanvas& map, const ViewXform* view)
{
    if (!hasWaypoint)
        return;
    if (wptPosX >= tileWidth || wptPosY >= tileHeight)
        return;
    int16_t vx = 0;
    int16_t vy = 0;
    viewPoint(view, (int16_t)wptPosX, (int16_t)wptPosY, vx, vy);
    pushWaypointIcon(map, vx, vy, 0);
}

/**
 * @brief Draws the waypoint flag with the foot of its pole on a point.
 *
 * @param map Target sprite.
 * @param x Column of the foot.
 * @param y Row of the foot.
 * @param clipTop First row that can be painted.
 */
void Maps::pushWaypointIcon(MapCanvas& map, int16_t x, int16_t y, int16_t clipTop)
{
    const int16_t top = (int16_t)(y - WAYPOINT_FOOT_Y);
    const int16_t skipped = (int16_t)std::max(0, clipTop - top);
    if (skipped >= WAYPOINT_HEIGHT)
        return;
    map.pushImage(x - WAYPOINT_FOOT_X, top + skipped, WAYPOINT_WIDTH, WAYPOINT_HEIGHT - skipped,
                  (uint16_t *)(waypoint + skipped * WAYPOINT_WIDTH * 2), TFT_BLACK);
}

/**
 * @brief Tells whether the active map has the pseudo-3D view.
 *
 * @return True when the source can draw it. Valid after initMap().
 */
bool Maps::has3D() const
{
    return source->has3D;
}

/**
 * @brief Tells whether the map of the start-up zoom has an old format, so it has to be generated again.
 *
 * @return True when the map was rejected. Valid after initMap().
 */
bool Maps::hasOldFormat() const
{
    return source->oldFormat;
}

/**
 * @brief Converts a pixel of the world map to a geographic position.
 *
 * @param worldX Column in the world map of that zoom.
 * @param worldY Row in the world map of that zoom.
 * @param zoom Zoom level.
 * @param[out] lat Latitude in degrees.
 * @param[out] lon Longitude in degrees.
 */
void Maps::worldToLatLon(double worldX, double worldY, uint8_t zoom, float& lat, float& lon)
{
    const double scale = (double)mapTileSize * (double)(1u << zoom);
    lon = (float)(std::clamp(worldX, 0.0, scale - 1.0) / scale * 360.0 - 180.0);
    lat = (float)(180.0 / M_PI * atan(sinh(M_PI * (1.0 - 2.0 * std::clamp(worldY, 0.0, scale - 1.0) / scale))));
}

/**
 * @brief Geographic point currently at the screen center.
 *
 * @details Pan stores the center tile index plus a pixel offset. The viewed point is that
 *          tile origin shifted by the offset that places the screen center, not the tile corner.
 *
 * @param lat Output latitude in degrees.
 * @param lon Output longitude in degrees.
 */
void Maps::viewCenterLatLon(float& lat, float& lon) const
{
    const int32_t gridOffset = (int32_t)(tilesGrid / 2);
    const int32_t relX = (int32_t)tileWidth / 2 - gridOffset * (int32_t)mapTileSize + (int32_t)offsetX;
    const int32_t relY = (int32_t)tileHeight / 2 - gridOffset * (int32_t)mapTileSize + (int32_t)offsetY;
    worldToLatLon((double)currentMapTile.tilex * mapTileSize + relX, (double)currentMapTile.tiley * mapTileSize + relY,
                  zoomLevel, lat, lon);
}

/**
 * @brief Keep a geographic point on the screen center after a zoom change.
 *
 * @details Picks the tile that holds the point and the offset that centres it, moved one tile when the offset would
 *          crop outside the sprite.
 *
 * @param lat Latitude that must stay at the screen center.
 * @param lon Longitude that must stay at the screen center.
 */
void Maps::anchorOffsetAt(float lat, float lon)
{
    const int32_t gridOffset = (int32_t)(tilesGrid / 2);
    const int32_t centerInTileX = (int32_t)tileWidth / 2 - gridOffset * (int32_t)mapTileSize;
    const int32_t centerInTileY = (int32_t)tileHeight / 2 - gridOffset * (int32_t)mapTileSize;
    int32_t tileX = (int32_t)currentMapTile.tilex;
    int32_t tileY = (int32_t)currentMapTile.tiley;
    int32_t offX = (int32_t)lon2posx(lon, zoomLevel, mapTileSize) - centerInTileX;
    int32_t offY = (int32_t)lat2posy(lat, zoomLevel, mapTileSize) - centerInTileY;
    const int32_t limitX = ((int32_t)tileWidth - (int32_t)mapScrWidth) / 2;
    const int32_t limitY = ((int32_t)tileHeight - (int32_t)mapScrHeight) / 2;
    const int32_t maxTile = (int32_t)(1u << zoomLevel) - 1;

    if (offX > limitX && tileX < maxTile)
    {
        tileX++;
        offX -= (int32_t)mapTileSize;
    }
    else if (offX < -limitX && tileX > 0)
    {
        tileX--;
        offX += (int32_t)mapTileSize;
    }
    if (offY > limitY && tileY < maxTile)
    {
        tileY++;
        offY -= (int32_t)mapTileSize;
    }
    else if (offY < -limitY && tileY > 0)
    {
        tileY--;
        offY += (int32_t)mapTileSize;
    }

    currentMapTile.tilex = (uint32_t)tileX;
    currentMapTile.tiley = (uint32_t)tileY;
    currentMapTile.lon = tilex2lon(currentMapTile.tilex, zoomLevel);
    currentMapTile.lat = tiley2lat(currentMapTile.tiley, zoomLevel);
    offsetX = displayOffsetX = (int16_t)std::clamp(offX, -limitX, limitX);
    offsetY = displayOffsetY = (int16_t)std::clamp(offY, -limitY, limitY);
}

/**
 * @brief Generate the map grid
 *
 * @param zoom Zoom level
 */
void Maps::generateMap(uint8_t zoom)
{
    const bool zoomLevelChanged = zoom != Maps::zoomLevel;

    if (zoomLevelChanged && !Maps::followGps)
    {
        float viewLat = 0.0f;
        float viewLon = 0.0f;
        viewCenterLatLon(viewLat, viewLon);
        Maps::zoomLevel = zoom;
        Maps::currentMapTile.zoom = zoom;
        Maps::currentMapTile.lat = viewLat;
        Maps::currentMapTile.lon = viewLon;
        Maps::currentMapTile.tilex = Maps::lon2tilex(viewLon, zoom);
        Maps::currentMapTile.tiley = Maps::lat2tiley(viewLat, zoom);
        resetScrollState();
        anchorOffsetAt(viewLat, viewLon);
    }
    else
    {
        Maps::currentMapTile.lon = Maps::tilex2lon(Maps::currentMapTile.tilex, Maps::currentMapTile.zoom);
        Maps::currentMapTile.lat = Maps::tiley2lat(Maps::currentMapTile.tiley, Maps::currentMapTile.zoom);

        if (zoomLevelChanged)
        {
            Maps::zoomLevel = zoom;
            Maps::currentMapTile.zoom = zoom;
            Maps::currentMapTile.tilex = Maps::lon2tilex(Maps::currentMapTile.lon, zoom);
            Maps::currentMapTile.tiley = Maps::lat2tiley(Maps::currentMapTile.lat, zoom);
            resetScrollState();
        }
    }

    const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
    const float baseLat = Maps::followGps ? gpsSnap.latitude : Maps::currentMapTile.lat;
    const float baseLon = Maps::followGps ? gpsSnap.longitude : Maps::currentMapTile.lon;

    const uint32_t centerTileIdxX = lon2tilex(baseLon, zoom);
    const uint32_t centerTileIdxY = lat2tiley(baseLat, zoom);
    const int32_t tlX = (int32_t)centerTileIdxX - tilesGrid / 2;
    const int32_t tlY = (int32_t)centerTileIdxY - tilesGrid / 2;
    const bool viewChanged = gridStale || zoom != gridZoom || tlX != (int32_t)mapTlX || tlY != (int32_t)mapTlY;

    // A grid still being painted is queued again, but a pan by band keeps the band it queued.
    if (!viewChanged && (source->pansByBand || pendingTiles.empty()))
        return;
    // The view is committed only once its grid is queued, so a lost mutex retries.
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) != pdTRUE)
        return;

    mapTlX = (float)tlX;
    mapTlY = (float)tlY;
    gridZoom = zoom;
    gridStale = false;
    latLonToPixel(destLat, destLon, (int16_t&)wptPosX, (int16_t&)wptPosY);
    isMapFound = true;
    redrawMap = true;
    pendingTiles.clear();
    enqueueTileGrid(centerTileIdxX, centerTileIdxY);
    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Request an asynchronous map regeneration.
 *
 * @details The render task consumes the request, so the GUI never waits for the map mutex during a grid reset and
 *          no request is lost to a timeout.
 *
 * @param zoom Zoom level to generate.
 */
void Maps::requestGenerate(uint8_t zoom)
{
    mapGenerateZoom = zoom;
    mapGeneratePending = true;
}

/**
 * @brief Background task for map rendering.
 *
 * @details Fills the tile pool of each queued tile grid and lets the source release its memory once
 *          the grid is complete. Also consumes generate requests and, on ESP32-S3, the map
 *          composition when the view changed without new tiles.
 *
 * @param pvParameters Pointer to the Maps instance passed to the FreeRTOS task.
 */
void Maps::mapRenderTask(void* pvParameters)
{
    Maps* instance = static_cast<Maps*>(pvParameters);
    uint8_t lastZoom = 0;

    while (1)
    {
        if (instance->renderWorkPending())
        {
            if (xSemaphoreTakeRecursive(instance->mapMutex, pdMS_TO_TICKS(200)) == pdTRUE)
            {
                if (instance->mapGeneratePending)
                {
                    instance->mapGeneratePending = false;
                    instance->generateMap(instance->mapGenerateZoom);
                }
                // Out of the 3D view the 2D tiles it skipped are queued, so a pass paints them and frees its memory.
                if (instance->tiles2DSkipped && instance->pendingTiles.empty() &&
                    !(instance->view3DOn && instance->followGps))
                {
                    const uint32_t gridOffset = instance->tilesGrid / 2;
                    instance->tiles2DSkipped = false;
                    instance->enqueueTileGrid((uint32_t)instance->mapTlX + gridOffset,
                                              (uint32_t)instance->mapTlY + gridOffset);
                }
                const bool zoomChanged = (instance->zoomLevel != lastZoom);
                lastZoom = instance->zoomLevel;

                if (instance->pendingTiles.empty())
                {
                    const bool composed = instance->composePendingView();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    if (composed)
                    {
                        triggerMapRedraw();
                        // Frames slower than the requests chain with no block and starve the idle task.
                        vTaskDelay(1);
                    }
                    continue;
                }

                const int64_t passStartUs = esp_timer_get_time();

                if (zoomChanged || !instance->sourceOpen)
                    instance->restartRenderPass(zoomChanged);

                if (instance->drainPendingTiles())
                {
                    resetPassCounters();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    continue;
                }

                instance->closePass(passStartUs);
                xSemaphoreGiveRecursive(instance->mapMutex);
                ESP_LOGI(TAG,
                         "PASS%s z%u #%u | %.1fms | tpaint %.1fms | slots %u/%u | tiles %u | fillPx %u | linePx %u",
                         instance->source->passTag,
                         (unsigned)instance->zoomLevel,
                         (unsigned)passCounter,
                         totalUs / 1000.0,
                         tpaintUs / 1000.0,
                         (unsigned)slotsPainted,
                         (unsigned)slotsReused,
                         (unsigned)tilesRendered,
                         (unsigned)fillPx,
                         (unsigned)linePx);
                resetPassCounters();
                triggerMapRedraw();
            }
        }
        else
        {
            instance->source->prefetchIdle();
            instance->prefetchTile();
        }
        vTaskDelay(1);
    }
}

/**
 * @brief Tells whether the render task has a map, a composition or tiles waiting.
 *
 * @return True when the loop has work to take the mutex for.
 */
bool Maps::renderWorkPending() const
{
    return !pendingTiles.empty() || mapGeneratePending || mapComposePending;
}

/**
 * @brief Paints the view the GUI asked for and tells it the frame is ready.
 *
 * @details The caller owns the map mutex. Never asked for on ESP32-P4, which composes on the GUI thread.
 *
 * @return False when no view was asked for.
 */
bool Maps::composePendingView()
{
    if (!mapComposePending)
        return false;

    mapComposePending = false;
    composeMap();
    xEventGroupSetBits(mapEventGroup, MAP_EVENT_DONE);
    return true;
}

/**
 * @brief Empties the lists that order the decoded features by layer.
 */
void Maps::clearLayers()
{
    for (int i = 0; i < 16; i++)
    {
        layers[i].clear();
        layersCasing[i].clear();
        layersText[i].clear();
    }
}

/**
 * @brief Forgets the decoded features, the 3D cells included, and what the source keeps for them.
 */
void Maps::clearFeatures()
{
    decoded3DCells = 0;
    featurePool.clear();
    clearLayers();
    source->resetFeatures();
}

/**
 * @brief Drops what the previous pass left and opens the source for this zoom.
 *
 * @details Runs on the first pass of a zoom.
 *
 * @param zoomChanged False when only the source has to be opened: the zoom is the same.
 */
void Maps::restartRenderPass(bool zoomChanged)
{
    xEventGroupClearBits(mapEventGroup, MAP_EVENT_DONE);
    clearFeatures();
    source->openZoom(zoomLevel, zoomChanged);
    sourceOpen = true;
    if (!ensureTilePool())
        ESP_LOGW(TAG, "tile pool did not fit, the viewport stays empty");
}

/**
 * @brief Produces every queued tile, yielding once per tile that was not resident.
 *
 * @return True when the pass has to be dropped because the queue grew again.
 *
 * @details Releases the map mutex around the yield and takes it again, so the
 *          caller still owns it on return. Outside the P4 a pan frame the GUI asked
 *          for is composed before releasing it. While the 3D view follows no 2D tile is painted.
 */
bool Maps::drainPendingTiles()
{
    updateView3D();
    while (!pendingTiles.empty())
    {
        const PendingTile t = pendingTiles.back();
        pendingTiles.pop_back();
        tilesRendered++;
        if (pendingTiles.empty())
            pendingTilesNotEmpty = false;

        bool produced = false;
        if (view3DOn && followGps)
        {
            // The 3D view draws its cells and their labels: the source only has to have the cell at hand.
            tiles2DSkipped = true;
            produced = source->loadCell(t.x, t.y, zoomLevel);
        }
        else
        {
            const bool resident = tilePoolFind(t.x, t.y, zoomLevel) >= 0;
            produced = tileSlot(t.x, t.y, zoomLevel, true, &tpaintUs) >= 0 && !resident;
            if (produced)
                slotsPainted++;
            else if (resident)
                slotsReused++;
        }
        if (!produced)
            continue;

        // A pan asked for now would otherwise show only once the pass ends.
        const bool composed = !followGps && composePendingView();
        xSemaphoreGiveRecursive(mapMutex);
        // Outside the mutex: it takes the LVGL lock, whose holder may be waiting for this one.
        if (composed)
            triggerMapRedraw();
        vTaskDelay(1);
        if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(100)) != pdTRUE ||
            pendingTiles.size() >= (size_t)(tilesGrid * tilesGrid))
            return true;
    }
    return false;
}

/**
 * @brief Hands the memory of the map source to a route search.
 *
 * @details Only without spare PSRAM, and only a source that lends it. Keeps the map mutex until
 *          reclaimRouteMemory(), so nothing is decoded.
 *
 * @return True when the map is held and reclaimRouteMemory() has to follow on the same task.
 */
bool Maps::lendRouteMemory()
{
    if (hasSparePsram() || !source->lendsMemory)
        return false;

    xSemaphoreTakeRecursive(mapMutex, portMAX_DELAY);
    source->releaseMemory(false);
    return true;
}

/**
 * @brief Gives the map back after a route search and asks for a new frame.
 */
void Maps::reclaimRouteMemory()
{
    redrawMap = true;
    xSemaphoreGiveRecursive(mapMutex);
    triggerMapRedraw();
}

/**
 * @brief Publishes the frame of a pass, releases its memory and closes its timing.
 *
 * @details Copies the scroll offset into the displayed one, which is what the GUI reads while the next
 *          pass runs. While the 3D view follows, the source keeps the memory that holds its cells for the
 *          next frame. The caller still owns the map mutex.
 *
 * @param passStartUs Timestamp taken before the first tile was produced.
 */
void Maps::closePass(int64_t passStartUs)
{
    updateView3D();
    placedLabelsCache.clear();
    source->endPass();

    displayOffsetX = offsetX;
    displayOffsetY = offsetY;
    lastTileX = tileX;
    lastTileY = tileY;
    redrawMap = true;
    if (!composePendingView())
        xEventGroupSetBits(mapEventGroup, MAP_EVENT_DONE);

    source->releaseMemory(view3DOn && followGps && decoded3DCells != 0);
    totalUs += (uint32_t)(esp_timer_get_time() - passStartUs);
    passCounter++;
}

/**
 * @brief Number of decoded tiles the window can need at the same time.
 *
 * @details A rotation reads a diagonal band that changes with the heading, so a full turn needs the diagonal of the
 *          window plus the band of a pan step. Never more than the grid.
 *
 * @param wholeTurn True to hold the tiles of a full rotation, false for the straight
 *                  working set alone, which is the fallback when the larger pool does not
 *                  fit in PSRAM.
 * @return Slots to allocate, never zero.
 */
uint8_t Maps::tilePoolNeededSlots(bool wholeTurn) const
{
    const uint32_t tile = mapTileSize;
    const uint32_t scrW = mapScrWidth;
    const uint32_t scrH = mapScrHeight;
    const uint32_t straight = ((scrW + tile - 1) / tile + 1) * ((scrH + tile - 1) / tile + 1);
    const uint32_t diag = (uint32_t)ceilf(sqrtf((float)(scrW * scrW + scrH * scrH)));
    const uint32_t turned = ((diag + tile - 1) / tile + 1) * ((diag + tile - 1) / tile + 1);
    const uint32_t band = 4;
    uint32_t slots = straight + band;
    if (wholeTurn && turned + band > slots)
        slots = turned + band;
    const uint32_t gridSlots = (uint32_t)tilesGrid * tilesGrid;
    if (slots > gridSlots)
        slots = gridSlots;
    if (slots > TILE_POOL_MAX_SLOTS)
        slots = TILE_POOL_MAX_SLOTS;
    return (uint8_t)slots;
}

/**
 * @brief Pixels of one pool slot.
 *
 * @param slot Pool slot.
 * @return Pointer to the first pixel of the slot.
 */
uint8_t* Maps::tilePixels(int8_t slot) const
{
    return tilePoolBuf + kTileBytes * (size_t)slot;
}

/**
 * @brief Allocates the decoded-tile pool on its first use.
 *
 * @details One block, aligned to 128 bytes for the PPA. If it does not fit, it is retried with the slots of the
 *          straight view alone.
 *
 * @return True when the pool is usable.
 */
bool Maps::ensureTilePool()
{
    if (tilePoolBuf != nullptr)
        return true;

    uint8_t slots = tilePoolNeededSlots();
    if (slots == 0)
        return false;

    uint8_t* mem = static_cast<uint8_t*>(heap_caps_aligned_alloc(128, kTileBytes * slots, MALLOC_CAP_SPIRAM));
    if (mem == nullptr)
    {
        const uint8_t fallback = tilePoolNeededSlots(false);
        if (fallback < slots)
        {
            slots = fallback;
            mem = static_cast<uint8_t*>(heap_caps_aligned_alloc(128, kTileBytes * slots, MALLOC_CAP_SPIRAM));
        }
    }
    if (mem == nullptr)
        return false;

    tilePoolBuf = mem;
    tilePoolSlots = slots;
    memset(tilePoolKey, 0, sizeof(tilePoolKey));
    memset(tilePoolUse, 0, sizeof(tilePoolUse));
    memset(tilePoolMissing, 0, sizeof(tilePoolMissing));
    memset(tilePoolNoMap, 0, sizeof(tilePoolNoMap));
    for (uint8_t i = 0; i < TILE_LABEL_SLOTS; i++)
        tileLabels[i].clear();
    tilePoolClock = 0;
    return true;
}

/**
 * @brief Finds a resident tile in the pool and marks it as the most recently used.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom Zoom level of the tile.
 * @return Slot index, or -1 when the tile is not resident or the pool is unusable.
 */
int8_t Maps::tilePoolFind(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    if (tilePoolBuf == nullptr)
        return -1;

    const uint64_t key = tilePoolKeyOf(tileX, tileY, zoom);
    for (uint8_t i = 0; i < tilePoolSlots; i++)
    {
        if (tilePoolKey[i] != key)
            continue;
        tilePoolUse[i] = ++tilePoolClock;
        return (int8_t)i;
    }
    return -1;
}

/**
 * @brief Claims a pool slot for a tile, evicting the least recently used one.
 *
 * @details The slot is keyed but left empty: the caller fills it, whatever the source draws in it.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom Zoom level of the tile.
 * @return Slot index, or -1 when the pool is unusable.
 */
int8_t Maps::tilePoolClaim(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    if (!ensureTilePool())
        return -1;

    uint8_t slot = tilePoolSlots;
    for (uint8_t i = 0; i < tilePoolSlots; i++)
    {
        if (tilePoolKey[i] == 0)
        {
            slot = i;
            break;
        }
    }
    if (slot == tilePoolSlots)
    {
        slot = 0;
        uint32_t oldest = tilePoolUse[0];
        for (uint8_t i = 1; i < tilePoolSlots; i++)
        {
            if (tilePoolUse[i] < oldest)
            {
                oldest = tilePoolUse[i];
                slot = i;
            }
        }
    }

    const uint64_t key = tilePoolKeyOf(tileX, tileY, zoom);
    tilePoolKey[slot] = key;
    tilePoolUse[slot] = ++tilePoolClock;
    tilePoolMissing[slot] = false;
    tilePoolNoMap[slot] = false;
    tileLabels[slot].clear();
    return (int8_t)slot;
}

/**
 * @brief Finds a resident tile, or claims a slot and lets the source fill it.
 *
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param fill    True to produce the tile on a miss, false to only look it up.
 * @param paintUs Accumulator for the layer paint, null outside the render pass.
 * @return Slot index, or -1 when the tile is not resident and fill is false.
 */
int8_t Maps::tileSlot(uint32_t tileX, uint32_t tileY, uint8_t zoom, bool fill, uint32_t* paintUs)
{
    int8_t slot = tilePoolFind(tileX, tileY, zoom);
    if (slot >= 0)
        return slot;
    if (!fill)
        return -1;

    slot = tilePoolClaim(tileX, tileY, zoom);
    if (slot < 0)
        return -1;

    tilePoolMissing[slot] = !source->renderTile(slot, tileX, tileY, zoom, paintUs);
    if (tilePoolMissing[slot])
        fillMissingTile(slot, tileX, tileY, zoom);
    return slot;
}

/**
 * @brief Fills a horizontal run of raw pixels with 32-bit stores.
 *
 * @param row   First pixel of the run.
 * @param count Pixels to write.
 * @param raw   Colour in framebuffer byte order.
 */
static inline void fillSpanRaw(uint16_t* row, int count, uint16_t raw)
{
    typedef uint32_t __attribute__((may_alias)) SpanWord;
    const uint32_t pair = ((uint32_t)raw << 16) | raw;
    uint16_t* end = row + count;
    if (row < end && (((uintptr_t)row) & 3u) != 0u)
        *row++ = raw;
    SpanWord* wide = reinterpret_cast<SpanWord*>(row);
    const int words = (int)((end - row) >> 1);
    for (int i = 0; i < words; i++)
        wide[i] = pair;
    row += words * 2;
    if (row < end)
        *row = raw;
}

/**
 * @brief Paints the slot of a tile that was not drawn: the no-map picture out of the map, plain land inside it.
 *
 * @details The picture is decoded once: while a slot of the pool keeps it, the others copy that slot.
 *
 * @param slot  Claimed pool slot.
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 */
void Maps::fillMissingTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    const bool noMap = !hasAnyMapKind() || source->isOutOfMap(tileX, tileY, zoom);
    for (uint8_t i = 0; noMap && i < tilePoolSlots; i++)
    {
        if (!tilePoolNoMap[i])
            continue;
        memcpy(tilePixels(slot), tilePixels((int8_t)i), kTileBytes);
        tilePoolNoMap[slot] = true;
        return;
    }

    const uint16_t color = noMap ? noMapColor : mapLandColor;
    fillSpanRaw(reinterpret_cast<uint16_t*>(tilePixels(slot)), (int)mapTileSize * mapTileSize,
                (uint16_t)((color >> 8) | (color << 8)));
    if (!noMap)
        return;

    tileDecodeSprite.setBuffer(tilePixels(slot), mapTileSize, mapTileSize, 16);
    tilePoolNoMap[slot] = tileDecodeSprite.drawPngFile(noMapFile, mapTileSize / 2 - 50, mapTileSize / 2 - 50);
}

/**
 * @brief Reads the next vertex of a feature, with a path for the common one-byte pair.
 *
 * @param p   Cursor, advanced past the vertex.
 * @param end End of the payload.
 * @param x   In and out: X of the previous vertex, then of this one, in 1/16 of a tile pixel.
 * @param y   In and out: Y of the previous vertex, then of this one, in 1/16 of a tile pixel.
 * @return True when the vertex was read.
 */
static inline bool readVertex(uint8_t*& p, const uint8_t* end, int32_t& x, int32_t& y)
{
    int32_t dX;
    int32_t dY;
    if (p + 2 <= end && ((p[0] | p[1]) & 0x80) == 0)
    {
        dX = p[0];
        dY = p[1];
        p += 2;
    }
    else if (!readVarint32(p, end, dX) || !readVarint32(p, end, dY))
        return false;
    x += decodeZigZag(dX);
    y += decodeZigZag(dY);
    return true;
}

/**
 * @brief Tells whether a polygon is a plain rectangle that hides the whole tile.
 *
 * @details The vertices are read, not the box: a coast cut in four points fills the box and not the tile.
 *
 * @param ref Polygon feature, with the tile origin at 0,0.
 * @return True when every pixel of the tile lies inside it.
 */
bool Maps::coversWholeTile(const FeatureRef& ref)
{
    if (ref.geomType != VectorGeomType::Polygon || ref.casing || ref.coordCount < 4 || ref.coordCount > 5)
        return false;

    uint8_t* p = ref.ptr;
    const uint8_t* end = ref.ptr + ref.payloadSize;
    int32_t curX = 0;
    int32_t curY = 0;
    uint8_t firstCorner = 0;
    uint8_t lastCorner = 0;
    uint8_t seen = 0;
    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        if (!readVertex(p, end, curX, curY))
            return false;
        const int32_t x = curX >> 4;
        const int32_t y = curY >> 4;
        if ((x > 0 && x < mapTileSize) || (y > 0 && y < mapTileSize))
            return false;
        const uint8_t corner = (uint8_t)((x > 0 ? 1 : 0) | (y > 0 ? 2 : 0));
        const uint8_t turn = corner ^ lastCorner;
        if (i == 0)
            firstCorner = corner;
        else if (i == 4 && corner != firstCorner)
            return false;
        else if (turn != 1 && turn != 2)
            return false;
        lastCorner = corner;
        seen |= (uint8_t)(1u << corner);
    }
    if (seen != 0x0F)
        return false;

    if (end - p < 2)
        return true;
    const uint16_t ringCount = (uint16_t)(p[0] | (p[1] << 8));
    if (ringCount == 0)
        return true;
    return ringCount == 1 && end - p >= 4 && (uint16_t)(p[2] | (p[3] << 8)) == ref.coordCount;
}

/**
 * @brief Starts reading from the SD the next queued tile that is not painted yet.
 *
 * @details Called with the data of the current tile in hand; the source reads it into a buffer the current
 *          tile does not use.
 *
 * @param zoom Zoom level of the pass.
 */
void Maps::readNextTileAhead(uint8_t zoom)
{
    // While the 3D view follows, the queued 2D tiles are skipped.
    if (view3DOn && followGps)
        return;

    for (auto next = pendingTiles.rbegin(); next != pendingTiles.rend(); ++next)
    {
        if (tilePoolFind(next->x, next->y, zoom) >= 0)
            continue;

        source->readNextTile(next->x, next->y, zoom);
        return;
    }
}

/**
 * @brief Paints one vector map tile into its pool slot with local coordinates.
 *
 * @details The origin is 0,0 and everything is cut at the slot edge. Texts are only decoded: the label pass draws
 *          them over the composed view.
 *
 * @param slot    Pool slot to fill.
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param paintUs Accumulator for the layer paint, null outside the render pass.
 * @return True when the archive has the tile and it was painted.
 */
bool Maps::fillVectorTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs)
{
    tileDecodeSprite.setBuffer(tilePixels(slot), mapTileSize, mapTileSize, 16);

    clearFeatures();

    size_t dataSize = 0;
    const uint8_t* data = source->readTile(tileX, tileY, zoom, dataSize);
    if (data == nullptr)
        return false;

    readNextTileAhead(zoom);
    source->decodeTile(data, dataSize, 0, 0, zoom, mapTileSize, mapTileSize);

    uint8_t labelDrops = 0;
    for (uint8_t priority = 0; priority < 16; priority++)
    {
        for (uint16_t idx : layersText[priority])
        {
            TileLabel label = {};
            if (!readTextFeature(featurePool[idx], label))
                continue;
            try
            {
                tileLabels[slot].push_back(label);
            }
            catch (const std::bad_alloc&)
            {
                // Labels are decoration: a zoom change can leave PSRAM with no
                // contiguous room for the vector growth, and the allocator throws
                // where the firmware has no handler.
                if (labelDrops++ == 0)
                    ESP_LOGW(TAG, "label dropped: psram free %u largest %u",
                             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
            }
        }
    }

    // The first thing painted is the ground when it covers the tile: the background takes its colour.
    const bool groundCovers = !layers[0].empty() && coversWholeTile(featurePool[layers[0].front()]);
    const uint16_t groundColor = groundCovers ? featurePool[layers[0].front()].color : mapBackgroundColor;
    fillSpanRaw(reinterpret_cast<uint16_t*>(tilePixels(slot)), (int)mapTileSize * mapTileSize,
                (uint16_t)((groundColor >> 8) | (groundColor << 8)));

    const int64_t paintMarkUs = esp_timer_get_time();
    for (int i = 0; i < 16; i++)
    {
        for (size_t k = (i == 0 && groundCovers) ? 1 : 0; k < layers[i].size(); k++)
        {
            const FeatureRef& feat = featurePool[layers[i][k]];
            if (feat.geomType == VectorGeomType::Polygon)
                renderVectorPolygon(feat, tileDecodeSprite);
            else if (feat.geomType == VectorGeomType::Point)
                renderVectorPoint(feat, tileDecodeSprite);
            else if (feat.geomType == VectorGeomType::LineString)
                renderVectorLine(feat, tileDecodeSprite, feat.casing);
        }
        for (uint16_t idx : layersCasing[i])
            renderVectorLine(featurePool[idx], tileDecodeSprite, false);
    }
    const uint32_t paintTileUs = (uint32_t)(esp_timer_get_time() - paintMarkUs);
    if (paintUs != nullptr)
        *paintUs += paintTileUs;
    return true;
}

/**
 * @brief Tells whether a grid tile can reach the viewport and is worth decoding.
 *
 * @details One test for the grid, the pan band and the composition. A rotated view can also reach tiles outside this
 *          rectangle: prefetchGridTile() or the composition fill them.
 *
 * @param gx    Grid column, 0 at the left edge of the grid.
 * @param gy    Grid row, 0 at the top edge of the grid.
 * @param slack Pixels the tile may fall short of the window and still count; negative for
 *              the half tile the prefetch uses. Zero asks for a strict overlap, and the
 *              pan band goes through tileOverlaps() instead to keep one margin per axis.
 * @return True when the tile, plus slack, overlaps the window.
 */
bool Maps::tileInWindow(int gx, int gy, int16_t slack) const
{
    const int16_t margin = (slack < 0) ? (int16_t)(mapTileSize / 2) : slack;
    return tileOverlaps(gx, gy, margin, margin);
}

/**
 * @brief Geometry of the window test, with one margin per axis.
 *
 * @details A pan moves along one axis, so only that one needs room for the incoming tiles: on both, tiles that never
 *          reach the window would be decoded.
 *
 * @param gx      Grid column, 0 at the left edge of the grid.
 * @param gy      Grid row, 0 at the top edge of the grid.
 * @param marginX Pixels the tile may fall short of the window horizontally.
 * @param marginY Pixels the tile may fall short of the window vertically.
 * @return True when the tile, plus the margins, overlaps the window.
 */
bool Maps::tileOverlaps(int gx, int gy, int16_t marginX, int16_t marginY) const
{
    const int16_t dx = (int16_t)(gx * mapTileSize - (tileWidth - mapScrWidth) / 2 - offsetX);
    const int16_t dy = (int16_t)(gy * mapTileSize - (tileHeight - mapScrHeight) / 2 - offsetY);
    return dx + mapTileSize + marginX > 0 && dx - marginX < mapScrWidth &&
           dy + mapTileSize + marginY > 0 && dy - marginY < mapScrHeight;
}

/**
 * @brief Makes sure a tile is resident in the pool, without painting anything.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return True when the tile is resident and the archive has it.
 */
bool Maps::stageTile(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    const int8_t slot = tileSlot(tileX, tileY, zoom, true);
    return slot >= 0 && !tilePoolMissing[slot];
}

/**
 * @brief Picks the heading that rotates the map.
 *
 * @param gpsHeading Course over ground from the GPS.
 * @return Compass heading when its compensation is enabled, otherwise the GPS one.
 */
uint16_t Maps::resolveMapHeading(uint16_t gpsHeading)
{
    uint16_t mapHeading = 0;
    #ifdef ENABLE_COMPASS
    {
        int sensorHeading = 0;
        if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, pdMS_TO_TICKS(5)) == pdTRUE)
        {
            sensorHeading = globalSensorData.heading;
            xSemaphoreGive(sensorMutex);
        }
        mapHeading = mapSet.mapRotationComp ? (uint16_t)sensorHeading : gpsHeading;
    }
    #else
        mapHeading = gpsHeading;
    #endif
    return mapHeading;
}

/**
 * @brief Builds the grid-to-window mapping the tile composition paints with.
 *
 * @details The paint and the prefetch share it, so both agree on the tiles that reach the window. Following the GPS it
 *          pivots on the fix; with a manual heading, on the centre of the view; otherwise it only shifts.
 *
 * @param view Mapping to fill: either the translation, or the pivot and the rotation.
 * @return True when the view is rotated.
 */
bool Maps::buildViewXform(ViewXform& view)
{
    const int32_t gridW = (int32_t)tileWidth;
    const int32_t gridH = (int32_t)tileHeight;
    const int32_t scrW = (int32_t)mapScrWidth;
    const int32_t scrH = (int32_t)mapScrHeight;
    float angleDeg = 0.0f;

    if (followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        uint16_t mapHeading = resolveMapHeading(gpsSnap.heading);
        navArrowPosition = gpsGridPosition(gpsSnap.longitude, gpsSnap.latitude);
        view.pivX = (float)navArrowPosition.posX;
        view.pivY = (float)navArrowPosition.posY;
        angleDeg = 360.0f - mapHeading;
    }
    else if (manualHeading != 0.0f)
    {
        view.pivX = (float)(gridW / 2 + displayOffsetX);
        view.pivY = (float)(gridH / 2 + displayOffsetY);
        angleDeg = 360.0f - manualHeading;
    }
    else
    {
        view.offX = (int16_t)(-((gridW - scrW) / 2 + displayOffsetX));
        view.offY = (int16_t)(-((gridH - scrH) / 2 + displayOffsetY));
    }

    if (angleDeg != 0.0f)
    {
        view.rotate = true;
        const float rad = angleDeg * (float)M_PI / 180.0f;
        view.cosA = cosf(rad);
        view.sinA = sinf(rad);
    }
    return view.rotate;
}

/**
 * @brief Tells whether a grid tile falls under a rotated viewport.
 *
 * @details Tests the box of the four turned corners, so a tile that only grazes the window counts too.
 *
 * @param view Rotation to project with.
 * @param gx   Grid column, 0 at the left edge of the grid.
 * @param gy   Grid row, 0 at the top edge of the grid.
 * @return True when the tile can reach the window.
 */
bool Maps::tileReachesRotated(const ViewXform& view, int gx, int gy) const
{
    int16_t minX = 0;
    int16_t maxX = 0;
    int16_t minY = 0;
    int16_t maxY = 0;
    for (int corner = 0; corner < 4; corner++)
    {
        const int16_t cx = (int16_t)(gx * mapTileSize + ((corner & 1) ? mapTileSize : 0));
        const int16_t cy = (int16_t)(gy * mapTileSize + ((corner & 2) ? mapTileSize : 0));
        int16_t vx = 0;
        int16_t vy = 0;
        viewPoint(&view, cx, cy, vx, vy);
        if (corner == 0)
        {
            minX = maxX = vx;
            minY = maxY = vy;
        }
        else
        {
            minX = std::min(minX, vx);
            maxX = std::max(maxX, vx);
            minY = std::min(minY, vy);
            maxY = std::max(maxY, vy);
        }
    }
    return !(maxX < 0 || minX >= (int16_t)mapScrWidth || maxY < 0 || minY >= (int16_t)mapScrHeight);
}

/**
 * @brief Reads a decoded text feature into a label, with its anchor in tile pixels.
 *
 * @param feat  Text feature of the pool.
 * @param label Label to fill; its measured size is the one kept in the feature.
 * @return False when the payload holds no usable text.
 */
bool Maps::readTextFeature(const FeatureRef& feat, TileLabel& label) const
{
    if (feat.payloadSize < 5)
        return false;
    const uint8_t textLen = feat.ptr[4];
    if (textLen == 0 || textLen >= sizeof(label.text) || 5u + textLen > feat.payloadSize)
        return false;

    int16_t tx = 0;
    int16_t ty = 0;
    memcpy(&tx, feat.ptr, 2);
    memcpy(&ty, feat.ptr + 2, 2);
    label.x = (int16_t)(tx >> 4);
    label.y = (int16_t)(ty >> 4);
    label.color = feat.color;
    label.width = feat.width;
    label.priority = feat.priority;
    label.textW = (uint16_t)(feat.x1 | (feat.x2 << 8));
    label.textH = feat.y1;
    memcpy(label.text, feat.ptr + 5, textLen);
    label.text[textLen] = '\0';

    // NAV1 breaks the long names in two lines: at a space, which comes back, or after a hyphen
    char* lineBreak = strchr(label.text, '\n');
    if (lineBreak != nullptr)
    {
        const bool inWord = lineBreak - label.text >= 2 && lineBreak[-1] == '-' && lineBreak[-2] != ' ';
        if (inWord)
            memmove(lineBreak, lineBreak + 1, strlen(lineBreak));
        else
            *lineBreak = ' ';
    }
    return true;
}

/**
 * @brief Puts the texts of the decoded 3D cells in grid order inside each priority.
 *
 * @details Cells are decoded as they come into view: a fixed order keeps the same label winning an overlap.
 */
void Maps::sort3DLabels()
{
    auto gridOrder = [this](uint16_t first, uint16_t second)
    {
        const FeatureRef& a = featurePool[first];
        const FeatureRef& b = featurePool[second];
        if (a.tileOffsetY != b.tileOffsetY)
            return a.tileOffsetY < b.tileOffsetY;
        if (a.tileOffsetX != b.tileOffsetX)
            return a.tileOffsetX < b.tileOffsetX;
        return first < second;
    };
    for (int i = 0; i < 16; i++)
        std::sort(layersText[i].begin(), layersText[i].end(), gridOrder);
}

/**
 * @brief Walks every resident tile label once, in priority then grid order.
 *
 * @details Per-slot cursors advance with the priority, so each label is read once per pass
 *          instead of once per priority, in the same order as before.
 *
 * @param visit Called with each label and the grid column and row of its tile.
 */
template <typename VisitFn>
void Maps::forEachTileLabel(VisitFn visit)
{
    uint16_t cursor[TILE_LABEL_SLOTS] = {};
    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;

    for (uint8_t priority = 0; priority < 16; priority++)
    {
        for (int16_t gy = 0; gy < (int16_t)tilesGrid; gy++)
        {
            for (int16_t gx = 0; gx < (int16_t)tilesGrid; gx++)
            {
                const int8_t slot = tilePoolFind((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), zoomLevel);
                if (slot < 0 || tilePoolMissing[slot])
                    continue;

                std::vector<TileLabel, PsramAllocator<TileLabel>>& labels = tileLabels[slot];
                uint16_t& index = cursor[slot];
                while (index < labels.size() && labels[index].priority < priority)
                    index++;
                for (; index < labels.size() && labels[index].priority == priority; index++)
                    visit(labels[index], gx, gy);
            }
        }
    }
}

/**
 * @brief Takes the place of a label box unless it is out of the viewport or overlaps a placed one.
 *
 * @details The top edge is checked by the caller: the 3D drops the labels that reach the sky.
 *
 * @param boxX Left edge of the label box.
 * @param boxY Top edge of the label box.
 * @param boxW Width of the label box.
 * @param boxH Height of the label box.
 * @return True when the label has to be drawn.
 */
bool Maps::placeLabel(int16_t boxX, int16_t boxY, int16_t boxW, int16_t boxH)
{
    if (boxX + boxW < 0 || boxX >= (int16_t)mapScrWidth || boxY >= (int16_t)mapScrHeight)
        return false;
    const int pad = 4;
    for (const auto& placed : placedLabelsCache)
    {
        if (boxX - pad < placed.x + placed.w && boxX + boxW + pad > placed.x &&
            boxY - pad < placed.y + placed.h && boxY + boxH + pad > placed.y)
            return false;
    }
    if (placedLabelsCache.size() < placedLabelsCache.capacity())
        placedLabelsCache.push_back({boxX, boxY, boxW, boxH});
    return true;
}

/**
 * @brief Text scale of a label size class.
 *
 * @param size Size class of the label.
 * @return Scale of the map font.
 */
static inline float labelTextScale(uint8_t size)
{
    return (size == 0) ? 1.0f : (size == 1) ? 1.2f : 1.5f;
}

/**
 * @brief Sets the text size of a tile label and measures it, keeping the size for later passes.
 *
 * @param label Label to measure.
 * @param tw    Text width in pixels.
 * @param th    Text height in pixels.
 * @return True when the label has a drawable size.
 */
bool Maps::measureTileLabel(TileLabel& label, int& tw, int& th)
{
    mapSprite.setTextSize(labelTextScale(label.width));
    tw = label.textW;
    th = label.textH;
    if (tw == 0)
    {
        tw = mapSprite.textWidth(label.text);
        th = mapSprite.fontHeight();
        if (tw > 0 && th > 0)
        {
            label.textW = (uint16_t)tw;
            label.textH = (uint16_t)th;
        }
    }
    return tw > 0 && th > 0;
}

/**
 * @brief Mixes a label colour over one pixel.
 *
 * @param under Pixel in framebuffer byte order.
 * @param color Label colour in native RGB565.
 * @param alpha Coverage from 0 to 64.
 * @return Mixed pixel in framebuffer byte order.
 */
static inline uint16_t blendLabelPixel(uint16_t under, uint16_t color, int32_t alpha)
{
    const uint16_t base = __builtin_bswap16(under);
    const int32_t red = base >> 11;
    const int32_t green = (base >> 5) & 0x3F;
    const int32_t blue = base & 0x1F;
    const int32_t mixedRed = red + (((int32_t)(color >> 11) - red) * alpha + 32) / 64;
    const int32_t mixedGreen = green + (((int32_t)((color >> 5) & 0x3F) - green) * alpha + 32) / 64;
    const int32_t mixedBlue = blue + (((int32_t)(color & 0x1F) - blue) * alpha + 32) / 64;
    return __builtin_bswap16((uint16_t)((mixedRed << 11) | (mixedGreen << 5) | mixedBlue));
}

/**
 * @brief Starts a label pass, which fixes the masks that cannot be evicted during it.
 *
 * @return False when there is no font or no viewport to draw on.
 */
bool Maps::startLabelFrame()
{
    if (Maps::fontData == nullptr)
        Maps::loadMapFont();
    if (Maps::fontData == nullptr || mapSprite.getBuffer() == nullptr)
        return false;

    placedLabelsCache.clear();
    labelMaskKeep = labelMaskFrame;
    labelMaskFrame = labelMaskClock;
    return true;
}

/**
 * @brief Returns the coverage of a label, rendering it once and evicting the least recently used.
 *
 * @details The glyphs are rendered white on black in the label scratch, so the green channel
 *          is the coverage. It does not depend on the colour, the position or the heading.
 *
 * @param label Label to look up.
 * @param tw    Text width in pixels.
 * @param th    Text height in pixels.
 * @return tw by th coverage bytes, or nullptr when the label has to be drawn with the font.
 */
const uint8_t* Maps::labelMask(const TileLabel& label, int tw, int th)
{
    if (tw > LABEL_SPRITE_W || th > LABEL_SPRITE_H || !ensureLabelSprite())
        return nullptr;
    if (labelMasks.empty())
    {
        try
        {
            labelMasks.resize(hasSparePsram() ? LABEL_MASK_SLOTS : LABEL_MASK_SLOTS / 2);
        }
        catch (const std::bad_alloc&)
        {
            return nullptr;
        }
    }

    LabelMask* oldest = &labelMasks[0];
    for (LabelMask& mask : labelMasks)
    {
        if (mask.alpha != nullptr && mask.size == label.width && mask.width == tw && mask.height == th &&
            strcmp(mask.text, label.text) == 0)
        {
            mask.use = ++labelMaskClock;
            return mask.alpha;
        }
        if (mask.use < oldest->use)
            oldest = &mask;
    }

    // A mask used by this pass or the previous one stays: evicting it makes each later label miss in turn.
    if (oldest->use > labelMaskKeep)
        return nullptr;

    const size_t pixels = (size_t)tw * (size_t)th;
    uint8_t* const alpha = static_cast<uint8_t*>(heap_caps_malloc(pixels, MALLOC_CAP_SPIRAM));
    if (alpha == nullptr)
        return nullptr;

    labelSprite.setBuffer(labelSpriteBuf, (int16_t)tw, (int16_t)th, 16);
    labelSprite.fillSprite((uint16_t)TFT_BLACK);
    labelSprite.setTextSize(labelTextScale(label.width));
    labelSprite.setTextColor((uint16_t)TFT_WHITE, (uint16_t)TFT_BLACK);
    labelSprite.setTextDatum(lgfx::top_left);
    labelSprite.drawString(label.text, 0, 0);
    const uint16_t* rendered = reinterpret_cast<const uint16_t*>(labelSpriteBuf);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t green = (uint8_t)((__builtin_bswap16(rendered[i]) >> 5) & 0x3F);
        alpha[i] = (uint8_t)(green + (green >> 5));
    }

    if (oldest->alpha != nullptr)
        heap_caps_free(oldest->alpha);
    oldest->alpha = alpha;
    oldest->use = ++labelMaskClock;
    oldest->width = (uint16_t)tw;
    oldest->height = (uint16_t)th;
    oldest->size = label.width;
    strlcpy(oldest->text, label.text, sizeof(oldest->text));
    return alpha;
}

/**
 * @brief Blends a label coverage straight over the viewport, clipped to it.
 *
 * @param alpha Coverage of the label.
 * @param tw    Width of the coverage.
 * @param th    Height of the coverage.
 * @param x     Left edge in the viewport.
 * @param y     Top edge in the viewport.
 * @param color Label colour in native RGB565.
 */
void Maps::blendLabel(const uint8_t* alpha, int tw, int th, int x, int y, uint16_t color)
{
    uint16_t* const dst = static_cast<uint16_t*>(mapSprite.getBuffer());
    if (dst == nullptr)
        return;
    const int fromX = std::max(0, -x);
    const int toX = std::min(tw, (int)mapScrWidth - x);
    const int fromY = std::max(0, -y);
    const int toY = std::min(th, (int)mapScrHeight - y);
    for (int row = fromY; row < toY; row++)
    {
        const uint8_t* src = alpha + (size_t)row * (size_t)tw;
        uint16_t* line = dst + (size_t)(y + row) * (size_t)mapScrWidth;
        for (int column = fromX; column < toX; column++)
        {
            if (src[column] != 0)
                line[x + column] = blendLabelPixel(line[x + column], color, src[column]);
        }
    }
}

/**
 * @brief Draws a label without rotation, with the font when it has no coverage.
 *
 * @param label   Label to draw; the sprite text size must already be set.
 * @param tw      Text width in pixels.
 * @param th      Text height in pixels.
 * @param centerX Column of the text centre.
 * @param top     Top edge of the text.
 */
void Maps::drawUprightLabel(const TileLabel& label, int tw, int th, int16_t centerX, int16_t top)
{
    const uint8_t* mask = labelMask(label, tw, th);
    if (mask != nullptr)
    {
        blendLabel(mask, tw, th, centerX - tw / 2, top, label.color);
        return;
    }
    mapSprite.setTextColor(label.color);
    mapSprite.setTextDatum(lgfx::top_center);
    mapSprite.drawString(label.text, centerX, top);
}

/**
 * @brief Draws the labels of the visible tiles over the map, skipping overlaps.
 *
 * @details A rotated label that does not fit the scratch sprite is drawn upright. The sprite
 *          is keyed with a neutral colour to avoid a coloured fringe on the glyph edges.
 *
 * @param view View transform applied to the label positions.
 */
void Maps::drawTileLabels(const ViewXform& view)
{
    if (!source->drawsLabels || !startLabelFrame())
        return;
    const float angleDeg = view.rotate ?
                           atan2f(view.sinA, view.cosA) * 180.0f / (float)M_PI : 0.0f;

    forEachTileLabel([&](TileLabel& label, int16_t gx, int16_t gy)
    {
        int16_t vx = 0;
        int16_t vy = 0;
        const int16_t cx = (int16_t)(gx * mapTileSize + label.x);
        const int16_t cy = (int16_t)(gy * mapTileSize + label.y);
        viewPoint(&view, cx, cy, vx, vy);

        int tw = 0;
        int th = 0;
        if (!measureTileLabel(label, tw, th))
            return;

        const bool rotated = view.rotate && ensureLabelSprite() &&
                             tw <= LABEL_SPRITE_W && th <= LABEL_SPRITE_H;
        int16_t boxX = 0;
        int16_t boxY = 0;
        int16_t boxW = 0;
        int16_t boxH = 0;
        if (rotated)
        {
            const float c = fabsf(view.cosA);
            const float s = fabsf(view.sinA);
            boxW = (int16_t)(c * (float)tw + s * (float)th);
            boxH = (int16_t)(s * (float)tw + c * (float)th);
            boxX = (int16_t)(vx - boxW / 2);
            boxY = (int16_t)(vy - th / 2 - boxH / 2);
        }
        else
        {
            boxW = (int16_t)tw;
            boxH = (int16_t)th;
            boxX = (int16_t)(vx - tw / 2);
            boxY = (int16_t)(vy - th);
        }

        if (boxY + boxH < 0 || !placeLabel(boxX, boxY, boxW, boxH))
            return;

        if (rotated)
        {
            const uint8_t* mask = labelMask(label, tw, th);
            const uint16_t luma = (uint16_t)(((label.color >> 11) & 0x1F) * 77 +
                                             ((label.color >> 5) & 0x3F) * 150 +
                                             (label.color & 0x1F) * 29);
            const uint16_t labelKey = (luma > 6368) ? TFT_BLACK : TFT_WHITE;
            labelSprite.setBuffer(labelSpriteBuf, (int16_t)tw, (int16_t)th, 16);
            if (mask != nullptr)
            {
                uint16_t* const keyed = reinterpret_cast<uint16_t*>(labelSpriteBuf);
                for (int i = 0; i < tw * th; i++)
                    keyed[i] = (mask[i] == 0) ? labelKey : blendLabelPixel(labelKey, label.color, mask[i]);
            }
            else
            {
                labelSprite.fillSprite(labelKey);
                labelSprite.setTextSize(labelTextScale(label.width));
                labelSprite.setTextColor(label.color, labelKey);
                labelSprite.setTextDatum(lgfx::top_left);
                labelSprite.drawString(label.text, 0, 0);
            }
            labelSprite.setPivot(tw / 2, th);
            mapSprite.setPivot(vx, vy);
            labelSprite.pushRotated(&mapSprite, angleDeg, labelKey);
        }
        else
            drawUprightLabel(label, tw, th, vx, boxY);
    });

    mapSprite.setTextDatum(lgfx::top_left);
}

/**
 * @brief Finds where the last 2D frame has a place, and which way that frame is turned.
 *
 * @param lat Latitude of the place.
 * @param lon Longitude of the place.
 * @param[out] x Column in the map window.
 * @param[out] y Row in the map window.
 * @param[out] heading Heading at the top of the frame, in degrees.
 * @return False when the place is out of the frame.
 */
bool Maps::framePoint(float lat, float lon, int16_t& x, int16_t& y, int32_t& heading)
{
    portENTER_CRITICAL(&frameMux);
    const FrameView frame = frameView;
    portEXIT_CRITICAL(&frameMux);

    heading = lroundf(-atan2f(frame.view.sinA, frame.view.cosA) * 180.0f / (float)M_PI);
    const double scale = (double)mapTileSize * (double)(1u << frame.zoom);
    const double mercator = asinh(tan((double)lat * M_PI / 180.0)) / M_PI;
    const int32_t gridX = (int32_t)(((double)lon + 180.0) / 360.0 * scale) - frame.tlX * mapTileSize;
    const int32_t gridY = (int32_t)((1.0 - mercator) / 2.0 * scale) - frame.tlY * mapTileSize;
    if (gridX < 0 || gridY < 0 || gridX >= tileWidth || gridY >= tileHeight)
        return false;
    viewPoint(&frame.view, (int16_t)gridX, (int16_t)gridY, x, y);
    return x >= 0 && y >= 0 && x < mapScrWidth && y < mapScrHeight;
}

/**
 * @brief Finds the place under a point of the last 2D frame, the opposite of framePoint().
 *
 * @param x Column in the map window.
 * @param y Row in the map window.
 * @param[out] lat Latitude of the place.
 * @param[out] lon Longitude of the place.
 */
void Maps::framePlace(int16_t x, int16_t y, float& lat, float& lon)
{
    portENTER_CRITICAL(&frameMux);
    const FrameView frame = frameView;
    portEXIT_CRITICAL(&frameMux);

    float gridX = (float)(x - frame.view.offX);
    float gridY = (float)(y - frame.view.offY);
    if (frame.view.rotate)
    {
        const float dx = (float)x - (float)mapScrWidth * 0.5f;
        const float dy = (float)y - (float)mapScrHeight * 0.5f;
        gridX = frame.view.pivX + frame.view.cosA * dx + frame.view.sinA * dy;
        gridY = frame.view.pivY - frame.view.sinA * dx + frame.view.cosA * dy;
    }
    worldToLatLon((double)frame.tlX * mapTileSize + gridX + 0.5, (double)frame.tlY * mapTileSize + gridY + 0.5, frame.zoom, lat, lon);
}

/**
 * @brief Paints the viewport from the tile pool.
 *
 * @details Straight, a row copy per tile; rotated, one inverse-mapped pass over the window.
 */
void Maps::composeTileViewport()
{
    const int16_t scrW = (int16_t)mapScrWidth;
    const int16_t scrH = (int16_t)mapScrHeight;

    // The 2D view covers the sky band, which the 3D pass paints only once: it has to paint it again.
    skyPainted = false;

    ViewXform view;
    buildViewXform(view);
    portENTER_CRITICAL(&frameMux);
    frameView = {view, (int32_t)mapTlX, (int32_t)mapTlY, gridZoom};
    portEXIT_CRITICAL(&frameMux);
    if (view.rotate)
    {
        composeTileRotated(view);
    }
    else
    {
        uint16_t* const dst = static_cast<uint16_t*>(mapSprite.getBuffer());
        const int32_t tlX = (int32_t)mapTlX;
        const int32_t tlY = (int32_t)mapTlY;
        const int16_t gridPx = (int16_t)(tilesGrid * mapTileSize);
        const int16_t gridRight = (int16_t)(view.offX + gridPx);
        const int16_t gridBottom = (int16_t)(view.offY + gridPx);

        // Only what no tile covers is filled; the cells without a tile are filled in the loop.
        if (view.offY > 0)
            mapSprite.fillRect(0, 0, scrW, view.offY, TFT_WHITE);
        if (gridBottom < scrH)
            mapSprite.fillRect(0, gridBottom, scrW, scrH - gridBottom, TFT_WHITE);
        if (view.offX > 0)
            mapSprite.fillRect(0, 0, view.offX, scrH, TFT_WHITE);
        if (gridRight < scrW)
            mapSprite.fillRect(gridRight, 0, scrW - gridRight, scrH, TFT_WHITE);
        for (int gy = 0; gy < tilesGrid; gy++)
        {
            for (int gx = 0; gx < tilesGrid; gx++)
            {
                const int16_t dx = (int16_t)(gx * mapTileSize + view.offX);
                const int16_t dy = (int16_t)(gy * mapTileSize + view.offY);
                if (dx >= scrW || dy >= scrH || dx <= -mapTileSize || dy <= -mapTileSize)
                    continue;

                const int8_t slot = tileSlot((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), zoomLevel, true);
                if (slot < 0)
                {
                    mapSprite.fillRect(dx, dy, mapTileSize, mapTileSize, TFT_WHITE);
                    continue;
                }

                if (dst == nullptr)
                    continue;
                const uint16_t* src = reinterpret_cast<const uint16_t*>(tilePixels(slot));
                int16_t x0 = (dx < 0) ? (int16_t)-dx : 0;
                int16_t y0 = (dy < 0) ? (int16_t)-dy : 0;
                int16_t w = (int16_t)mapTileSize - x0;
                if (dx + x0 + w > scrW)
                    w = (int16_t)(scrW - (dx + x0));
                int16_t h = (int16_t)mapTileSize - y0;
                if (dy + y0 + h > scrH)
                    h = (int16_t)(scrH - (dy + y0));
                if (w <= 0 || h <= 0)
                    continue;
                for (int16_t row = 0; row < h; row++)
                    memcpy(dst + (size_t)(dy + y0 + row) * (size_t)scrW + (dx + x0),
                           src + (size_t)(y0 + row) * (size_t)mapTileSize + x0,
                           (size_t)w * 2);
            }
        }
    }

    drawTileLabels(view);
    drawTrack(mapSprite, &view);
    drawWaypoint(mapSprite, &view);

    int16_t markX = 0;
    int16_t markY = 0;
    int32_t heading = 0;
    if (hasMark && framePoint(markLat, markLon, markX, markY, heading))
        pushWaypointIcon(mapSprite, markX, markY, 0);
}

/**
 * @brief Steps along a fixed-point axis before it leaves the 256 px cell it is in.
 *
 * @details Lets the inner loop run without looking up the tile on every pixel.
 *
 * @param posQ Axis position in 1/65536 px.
 * @param stepQ Axis step in 1/65536 px.
 * @param cellQ Cell size in 1/65536 px, a power of two in pixels.
 * @return Steps until the boundary, INT32_MAX when the axis does not move.
 */
static inline int32_t tileRunToBoundary(int32_t posQ, int32_t stepQ, int32_t cellQ)
{
    const int32_t frac = posQ & (cellQ - 1);
    if (stepQ > 0)
        return (cellQ - frac + stepQ - 1) / stepQ;
    if (stepQ < 0)
        return frac / (-stepQ) + 1;
    return INT32_MAX;
}

/**
 * @brief Paints the rotated viewport, sampling the tile pool once per destination pixel.
 *
 * @details Each destination pixel is mapped back to the grid with a fixed-point step, nearest neighbour. It walks the
 *          window in blocks to keep the tile rows cached, and also paints what the grid does not cover.
 *
 * @param view Rotation the caller built: pivot and the cosine and sine of the angle.
 */
void Maps::composeTileRotated(const ViewXform& view)
{
    const int16_t scrW = (int16_t)mapScrWidth;
    const int16_t scrH = (int16_t)mapScrHeight;
    const int16_t halfW = (int16_t)(scrW / 2);
    const int16_t halfH = (int16_t)(scrH / 2);
    const int32_t gridW = (int32_t)tileWidth;
    const int32_t gridH = (int32_t)tileHeight;
    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;

    uint16_t* const dst = static_cast<uint16_t*>(mapSprite.getBuffer());
    if (dst == nullptr)
        return;

    const uint16_t* cell[TILE_POOL_MAX_SLOTS] = {};
    bool outOfMap = false;

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            if (!tileReachesRotated(view, gx, gy))
                continue;

            const int8_t slot = tileSlot((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), zoomLevel, true);
            if (slot < 0)
                continue;
            cell[gy * tilesGrid + gx] = reinterpret_cast<const uint16_t*>(tilePixels(slot));
            outOfMap |= tilePoolNoMap[slot];
        }
    }

    const int32_t cosQ = (int32_t)lroundf(view.cosA * 65536.0f);
    const int32_t sinQ = (int32_t)lroundf(view.sinA * 65536.0f);
    const int32_t pivotQx = (int32_t)lroundf(view.pivX * 65536.0f);
    const int32_t pivotQy = (int32_t)lroundf(view.pivY * 65536.0f);
    const int32_t centreQx = (cosQ + sinQ) / 2;
    const int32_t centreQy = (cosQ - sinQ) / 2;

    const uint16_t paper = (uint16_t)TFT_WHITE;

    constexpr int32_t blockSide = 32;
    const int32_t originQx = pivotQx - cosQ * halfW + centreQx;
    const int32_t originQy = pivotQy + sinQ * halfW + centreQy;

    for (int32_t top = 0; top < scrH; top += blockSide)
    {
        const int32_t bottom = std::min<int32_t>(top + blockSide, scrH);
        for (int32_t left = 0; left < scrW; left += blockSide)
        {
            const int32_t right = std::min<int32_t>(left + blockSide, scrW);
            for (int32_t y = top; y < bottom; y++)
            {
                const int32_t sy = y - halfH;
                int32_t gx = originQx + sinQ * sy + cosQ * left;
                int32_t gy = originQy + cosQ * sy - sinQ * left;
                uint16_t* const row = dst + (size_t)y * (size_t)scrW;
                int32_t x = left;

                while (x < right)
                {
                    const int32_t px = gx >> 16;
                    const int32_t py = gy >> 16;
                    if (px < 0 || px >= gridW || py < 0 || py >= gridH)
                    {
                        row[x++] = paper;
                        gx += cosQ;
                        gy -= sinQ;
                        continue;
                    }

                    const uint16_t* const tile = cell[(py >> 8) * tilesGrid + (px >> 8)];
                    if (tile == nullptr)
                    {
                        row[x++] = paper;
                        gx += cosQ;
                        gy -= sinQ;
                        continue;
                    }

                    // Most block rows end in the tile they start in, which needs no division.
                    int32_t run = right - x;
                    const int32_t lastX = (gx + cosQ * (run - 1)) >> 16;
                    const int32_t lastY = (gy - sinQ * (run - 1)) >> 16;
                    if ((lastX >> 8) != (px >> 8) || (lastY >> 8) != (py >> 8))
                    {
                        const int32_t runX = tileRunToBoundary(gx, cosQ, 256 << 16);
                        const int32_t runY = tileRunToBoundary(gy, -sinQ, 256 << 16);
                        if (runX < run)
                            run = runX;
                        if (runY < run)
                            run = runY;
                        if (run <= 0)
                            run = 1;
                    }

                    for (int32_t i = 0; i < run; i++)
                    {
                        row[x] = tile[(((uint32_t)(gy >> 16) & 255u) << 8) | ((uint32_t)(gx >> 16) & 255u)];
                        x++;
                        gx += cosQ;
                        gy -= sinQ;
                    }
                }
            }
        }
    }

    if (outOfMap)
        drawUprightNoMap(view);
}

/**
 * @brief Keeps the no-map picture upright over a rotated view.
 *
 * @details Copies the middle of the slot, never turned, over the turned one: it covers the diagonal of the picture and
 *          always fits in its tile.
 *
 * @param view Rotation the viewport was painted with.
 */
void Maps::drawUprightNoMap(const ViewXform& view)
{
    constexpr int32_t side = 142;
    constexpr int32_t inset = (mapTileSize - side) / 2;
    const int32_t scrW = (int32_t)mapScrWidth;
    const int32_t scrH = (int32_t)mapScrHeight;
    uint16_t* const dst = static_cast<uint16_t*>(mapSprite.getBuffer());

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            if (!tileReachesRotated(view, gx, gy))
                continue;
            const int8_t slot = tilePoolFind((uint32_t)mapTlX + gx, (uint32_t)mapTlY + gy, zoomLevel);
            if (slot < 0 || !tilePoolNoMap[slot])
                continue;

            int16_t centreX = 0;
            int16_t centreY = 0;
            viewPoint(&view, (int16_t)(gx * mapTileSize + mapTileSize / 2), (int16_t)(gy * mapTileSize + mapTileSize / 2),
                      centreX, centreY);
            const int32_t left = centreX - side / 2;
            const int32_t top = centreY - side / 2;
            const int32_t firstX = std::max<int32_t>(0, -left);
            const int32_t lastX = std::min<int32_t>(side, scrW - left);
            const int32_t firstY = std::max<int32_t>(0, -top);
            const int32_t lastY = std::min<int32_t>(side, scrH - top);
            if (firstX >= lastX)
                continue;

            const uint16_t* const src = reinterpret_cast<const uint16_t*>(tilePixels(slot));
            for (int32_t y = firstY; y < lastY; y++)
                memcpy(dst + (top + y) * scrW + left + firstX, src + (inset + y) * mapTileSize + inset + firstX,
                       (size_t)(lastX - firstX) * 2);
        }
    }
}

/**
 * @brief Decodes the nearest missing tile of the grid, off the paint.
 *
 * @details One tile per idle call, nearest to the pivot first when rotated and nearest to the window when straight.
 *
 * @param view Mapping the paint is using.
 */
void Maps::prefetchGridTile(const ViewXform& view)
{
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(20)) != pdTRUE)
        return;

    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;
    int bestGx = -1;
    int bestGy = -1;
    int32_t bestDist = INT32_MAX;
    // Grid-canvas point the distances are taken from: the pivot, or the centre of the straight window.
    const float fromX = view.rotate ? view.pivX : (float)(mapScrWidth / 2 - view.offX);
    const float fromY = view.rotate ? view.pivY : (float)(mapScrHeight / 2 - view.offY);

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            const uint32_t tileX = (uint32_t)(tlX + gx);
            const uint32_t tileY = (uint32_t)(tlY + gy);
            if (view.rotate && !tileReachesRotated(view, gx, gy))
                continue;
            if (tileSlot(tileX, tileY, zoomLevel, false) >= 0)
                continue;
            const float centreX = (float)(gx * mapTileSize + mapTileSize / 2);
            const float centreY = (float)(gy * mapTileSize + mapTileSize / 2);
            const float dx = centreX - fromX;
            const float dy = centreY - fromY;
            const int32_t dist = (int32_t)(dx * dx + dy * dy);
            if (dist < bestDist)
            {
                bestDist = dist;
                bestGx = gx;
                bestGy = gy;
            }
        }
    }

    if (bestGx >= 0)
        stageTile((uint32_t)(tlX + bestGx), (uint32_t)(tlY + bestGy), zoomLevel);

    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Fills a missing grid cell of the pool ahead of the frame that needs it.
 *
 * @details A rotated view prepares the tiles it reads; a straight one completes the grid, only with spare PSRAM and a
 *          pool that holds it. It does nothing while the 3D view follows.
 */
void Maps::prefetchTile()
{
    if (!sourceOpen)
        return;
    if (view3DOn && followGps)
        return;
    if (!isMapFound || pendingTilesNotEmpty)
        return;

    ViewXform view;
    const bool rotated = buildViewXform(view);
    const bool fillGrid = !rotated && hasSparePsram() && tilePoolSlots >= tilesGrid * tilesGrid;
    // Panned out of the 3D view only the straight grid fill runs.
    if (view3DOn && !fillGrid)
        return;
    // Only grid cells: a tile outside the grid would evict one of them, painted again inside the next compose.
    if (rotated || fillGrid)
        prefetchGridTile(view);
}

/**
 * @brief Paints the viewport: the tiles in 2D, or the perspective while the 3D view follows.
 *
 * @details The caller owns the map mutex. On ESP32-P4 a 3D frame with the same heading and
 *          arrow position is not projected again.
 */
void Maps::composeMap()
{
    const bool view3D = view3DOn && followGps;
    if (!view3D)
        composeTileViewport();
    else
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        const uint16_t mapHeading = resolveMapHeading(gpsSnap.heading);
        navArrowPosition = gpsGridPosition(gpsSnap.longitude, gpsSnap.latitude);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        const bool still = !redrawMap && mapHeading == lastRenderedHeading &&
                           navArrowPosition.posX == lastRenderedArrowPos.posX &&
                           navArrowPosition.posY == lastRenderedArrowPos.posY;
        lastRenderedHeading = mapHeading;
        lastRenderedArrowPos = navArrowPosition;
        if (!still)
#endif
            apply3DPerspective(mapHeading);
    }
    composed3D = view3D;
}

/**
 * @brief Paints the frame on the GUI thread, or clears it when there is no map.
 *
 * @details On ESP32-S3 the render task composes the frame, so there is nothing to paint here.
 *          ESP32-P4 composes here to avoid the handshake latency.
 *
 * @return False when the map mutex was not taken and nothing was painted, so the caller keeps the redraw pending.
 */
bool Maps::displayMap()
{
    if (!isMapFound)
    {
        mapSprite.fillSprite(TFT_WHITE);
        return true;
    }
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return false;

    mapCanvasParent()->startWrite();
    composeMap();
    redrawMap = false;
    mapCanvasParent()->endWrite();
    xSemaphoreGiveRecursive(mapMutex);
#endif
    return true;
}

/**
 * @brief Set waypoint coordinates
 * 
 * @param wptLat Waypoint latitude
 * @param wptLon Waypoint longitude
 */
void Maps::setWaypoint(float wptLat, float wptLon)
{
    Maps::destLat = wptLat;
    Maps::destLon = wptLon;
    Maps::hasWaypoint = true;
}

/**
 * @brief Removes the destination waypoint from the map.
 */
void Maps::clearWaypoint()
{
    hasWaypoint = false;
}

/**
 * @brief Tells whether the map on the SD card covers a position.
 *
 * @details Looks at the tile of the current zoom and, when it is missing, at the one of the zoom before: a place with
 *          nothing to draw can lack its own tile.
 *
 * @param lat Latitude in degrees.
 * @param lon Longitude in degrees.
 * @return Unknown without a map of the active type, or when it cannot be read.
 */
MapCoverage Maps::coverageAt(float lat, float lon)
{
    if (!isMapKindAvailable(activeMapKind()))
        return MapCoverage::Unknown;

    const uint8_t startZoom = zoom;
    const uint8_t outerZoom = stepMapZoom(startZoom, false);
    xSemaphoreTakeRecursive(mapMutex, portMAX_DELAY);
    MapCoverage coverage = source->tileCoverage(lon2tilex(lon, startZoom), lat2tiley(lat, startZoom), startZoom);
    if (coverage == MapCoverage::Missing && outerZoom != startZoom)
    {
        coverage = source->tileCoverage(lon2tilex(lon, outerZoom), lat2tiley(lat, outerZoom), outerZoom);
        source->openZoom(startZoom, false);
    }
    xSemaphoreGiveRecursive(mapMutex);
    return coverage;
}

/**
 * @brief Returns true when there is an active navigation target (track or waypoint).
 *
 * @return True when a track is loaded or a waypoint is set.
 */
bool Maps::isNavActive() const
{
    if (navCtx.trackData.size() > 0)
        return true;
    if (hasWaypoint)
        return true;
    return false;
}

/**
 * @brief Decides whether the 3D view applies and schedules a sky repaint when it starts.
 */
void Maps::updateView3D()
{
    const bool was3D = view3DOn;
    view3DOn = mapSet.map3D && source->has3D && isNavActive() && !scrolling;
    if (view3DOn && !was3D)
        skyPainted = false;
}

/**
 * @brief Projects a ground-plane point into the pseudo-3D viewport.
 *
 * @details Inverse of the scanline mapping: the point is rotated back to the heading-up frame
 *          and the scanline fraction t is solved from the depth, which gives the row and the scale.
 *
 * @param view  Mapping built by the caller for this pass.
 * @param gx    Ground X in grid-canvas coordinates.
 * @param gy    Ground Y in grid-canvas coordinates.
 * @param[out] px Viewport X.
 * @param[out] py Viewport Y.
 * @param[out] scale Viewport pixels per ground pixel at that point.
 * @return True when the point is in front of the near plane.
 */
bool Maps::project3DPointF(const P3DView& view, float gx, float gy, float& px, float& py,
                           float& scale) const
{
    const float dx = gx - view.gpsX;
    const float dy = gy - view.gpsY;
    const float u = dx * view.cosH + dy * view.sinH;
    const float v = dx * view.sinH - dy * view.cosH;

    const float distance = view.depth + v;
    if (distance <= 0.0f)
        return false;
    const float t = view.depth / distance;

    px = view.halfWidth + u * t / view.cosTilt;
    py = (float)view.horizonY + t * view.spanY;
    px = fmaxf(-30000.0f, fminf(30000.0f, px));
    py = fmaxf(-30000.0f, fminf(30000.0f, py));
    scale = t / view.cosTilt;
    return true;
}

/**
 * @brief Same projection rounded to whole viewport pixels.
 *
 * @param view  Mapping built by the caller for this pass.
 * @param gx    Ground X in grid-canvas coordinates.
 * @param gy    Ground Y in grid-canvas coordinates.
 * @param[out] sx Viewport X.
 * @param[out] sy Viewport Y.
 * @param[out] scale Viewport pixels per ground pixel at that point.
 * @return True when the point is in front of the near plane.
 */
bool Maps::project3DPoint(const P3DView& view, float gx, float gy, int16_t& sx, int16_t& sy,
                          float& scale) const
{
    float px = 0.0f;
    float py = 0.0f;
    if (!project3DPointF(view, gx, gy, px, py, scale))
        return false;

    sx = (int16_t)lroundf(px);
    sy = (int16_t)lroundf(py);
    return true;
}

/**
 * @brief Screen half width of the track, from its ground half width and the local scale.
 *
 * @param groundHalf Half width on the ground.
 * @param scale      Screen pixels per ground pixel at that point.
 * @return Half width in screen pixels, from 0.5 to 7.5.
 */
static float p3dHalfWidth(float groundHalf, float scale)
{
    float half = groundHalf * scale;
    if (half < 0.5f)
        half = 0.5f;
    if (half > 7.5f)
        half = 7.5f;
    return half;
}

/**
 * @brief Sets the normal of a ribbon vertex from the direction of its neighbours.
 *
 * @param v  Vertex to update.
 * @param dx Direction X.
 * @param dy Direction Y.
 */
static void ribbonNormal(RibbonVertex& v, float dx, float dy)
{
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.001f)
    {
        v.nx = 0.0f;
        v.ny = 0.0f;
        return;
    }

    v.nx = -dy / len * v.half;
    v.ny = dx / len * v.half;
}

/**
 * @brief Fills the quad between the two vertices in hand.
 */
static void ribbonEmit()
{
    fillQuadRaw(ribbonBuf, ribbonStride,
                (int16_t)lroundf(ribbonPrev.x + ribbonPrev.nx),
                (int16_t)lroundf(ribbonPrev.y + ribbonPrev.ny),
                (int16_t)lroundf(ribbonCur.x + ribbonCur.nx),
                (int16_t)lroundf(ribbonCur.y + ribbonCur.ny),
                (int16_t)lroundf(ribbonCur.x - ribbonCur.nx),
                (int16_t)lroundf(ribbonCur.y - ribbonCur.ny),
                (int16_t)lroundf(ribbonPrev.x - ribbonPrev.nx),
                (int16_t)lroundf(ribbonPrev.y - ribbonPrev.ny), ribbonColor, ribbonWidth,
                ribbonHeight, ribbonClipTop);
}

/**
 * @brief Points the ribbon emitter at a framebuffer.
 *
 * @details The 2D track and the pseudo-3D one share the emitter; only the mapping that
 *          walks the centreline changes.
 *
 * @param buf      Framebuffer pointer (uint16_t elements).
 * @param stride   Framebuffer stride in uint16_t elements.
 * @param width    Framebuffer width.
 * @param height   Framebuffer height.
 * @param clipTop  First row the fill may write.
 * @param rawColor Color as stored in the framebuffer.
 */
void Maps::ribbonBegin(uint16_t* buf, uint32_t stride, int16_t width, int16_t height,
                       int16_t clipTop, uint16_t rawColor)
{
    ribbonStage = 0;
    ribbonBuf = buf;
    ribbonStride = stride;
    ribbonWidth = width;
    ribbonHeight = height;
    ribbonClipTop = clipTop;
    ribbonColor = rawColor;
}

/**
 * @brief Starts a ribbon run over the pseudo-3D viewport.
 *
 * @details The run spans ground segments; only a discontinuity closes it.
 *
 * @param view     Mapping of the pass.
 * @param rawColor Color as stored in the framebuffer.
 */
void Maps::p3dRibbonBegin(const P3DView& view, uint16_t rawColor)
{
    ribbonBegin(view.buffer, view.stride, view.width, view.height, view.clipTop, rawColor);
}

/**
 * @brief Adds a centreline point and fills the quad that closes at the previous one.
 *
 * @details The normal needs the point after it, so one vertex is kept fixed and one waiting;
 *          sharing it keeps the ribbon continuous through a track vertex.
 *
 * @param x    Viewport X.
 * @param y    Viewport Y.
 * @param half Half width of the track at that point.
 */
void Maps::ribbonAdd(float x, float y, float half)
{
    if (ribbonStage == 1 && fabsf(x - ribbonPrev.x) < 0.05f && fabsf(y - ribbonPrev.y) < 0.05f)
    {
        ribbonPrev.half = half;
        return;
    }
    if (ribbonStage == 2 && fabsf(x - ribbonCur.x) < 0.05f && fabsf(y - ribbonCur.y) < 0.05f)
    {
        ribbonCur.half = half;
        return;
    }

    if (ribbonStage == 0)
    {
        ribbonPrev.x = x;
        ribbonPrev.y = y;
        ribbonPrev.half = half;
        ribbonStage = 1;
        return;
    }

    if (ribbonStage == 1)
    {
        ribbonNormal(ribbonPrev, x - ribbonPrev.x, y - ribbonPrev.y);
        ribbonCur.x = x;
        ribbonCur.y = y;
        ribbonCur.half = half;
        ribbonStage = 2;
        return;
    }

    ribbonNormal(ribbonCur, x - ribbonPrev.x, y - ribbonPrev.y);
    ribbonEmit();
    ribbonPrev = ribbonCur;
    ribbonCur.x = x;
    ribbonCur.y = y;
    ribbonCur.half = half;
}

/**
 * @brief Closes the run with a one-sided cap; a break ends the ribbon instead of joining it.
 */
void Maps::ribbonEnd()
{
    if (ribbonStage == 2)
    {
        ribbonNormal(ribbonCur, ribbonCur.x - ribbonPrev.x, ribbonCur.y - ribbonPrev.y);
        ribbonEmit();
    }

    ribbonStage = 0;
}

/**
 * @brief Draws one ground segment of the track in perspective.
 *
 * @details The segment is clipped against the near plane and split into points of a few pixels,
 *          so the ribbon width follows the depth along it.
 *
 * @param view Mapping of the pass.
 * @param x0   Ground start X in grid-canvas coordinates.
 * @param y0   Ground start Y in grid-canvas coordinates.
 * @param x1   Ground end X in grid-canvas coordinates.
 * @param y1   Ground end Y in grid-canvas coordinates.
 */
void Maps::draw3DGroundLine(const P3DView& view, float x0, float y0, float x1, float y1)
{
    const float nearDepth = -view.depth * 0.75f;
    float v0 = (x0 - view.gpsX) * view.sinH - (y0 - view.gpsY) * view.cosH;
    float v1 = (x1 - view.gpsX) * view.sinH - (y1 - view.gpsY) * view.cosH;

    if (v0 < nearDepth && v1 < nearDepth)
    {
        ribbonEnd();
        return;
    }
    if (v0 < nearDepth)
    {
        const float f = (nearDepth - v0) / (v1 - v0);
        x0 += (x1 - x0) * f;
        y0 += (y1 - y0) * f;
    }
    else if (v1 < nearDepth)
    {
        const float f = (nearDepth - v1) / (v0 - v1);
        x1 += (x0 - x1) * f;
        y1 += (y0 - y1) * f;
    }

    float px0 = 0.0f;
    float py0 = 0.0f;
    float px1 = 0.0f;
    float py1 = 0.0f;
    float scale0 = 0.0f;
    float scale1 = 0.0f;
    if (!project3DPointF(view, x0, y0, px0, py0, scale0) ||
        !project3DPointF(view, x1, y1, px1, py1, scale1))
    {
        ribbonEnd();
        return;
    }

    const float chordX = px1 - px0;
    const float chordY = py1 - py0;
    int steps = (int)(sqrtf(chordX * chordX + chordY * chordY) / 6.0f) + 1;
    if (steps > 64)
        steps = 64;

    ribbonAdd(px0, py0, p3dHalfWidth(view.trackHalf, scale0));
    for (int step = 1; step <= steps; step++)
    {
        float gx;
        float gy;
        if (step == steps)
        {
            gx = x1;
            gy = y1;
        }
        else
        {
            const float f = (float)step / (float)steps;
            gx = x0 + (x1 - x0) * f;
            gy = y0 + (y1 - y0) * f;
        }

        float px = 0.0f;
        float py = 0.0f;
        float scale = 0.0f;
        if (!project3DPointF(view, gx, gy, px, py, scale))
        {
            ribbonEnd();
            break;
        }

        ribbonAdd(px, py, p3dHalfWidth(view.trackHalf, scale));
    }
}

/**
 * @brief Draws the track over the pseudo-3D viewport.
 *
 * @details Shares the segment walk with drawTrack(), with one ribbon for the whole track so the
 *          joins between track points are smooth.
 *
 * @param view Mapping of the pass.
 */
void Maps::draw3DTrack(const P3DView& view)
{
    const uint16_t trackColor = (uint16_t)((0x6298u >> 8) | (0x6298u << 8));

    forEachTrackSegment(
        [&]()
        {
            p3dRibbonBegin(view, trackColor);
        },
        [&]()
        {
            ribbonEnd();
        },
        [&](int16_t ax, int16_t ay, int16_t bx, int16_t by)
        {
            draw3DGroundLine(view, (float)ax, (float)ay, (float)bx, (float)by);
        });
}

/**
 * @brief Stamps the waypoint marker on the pseudo-3D viewport.
 *
 * @details Same marker as the 2D pass, at the projected position, stamped only from the first row
 *          that has map.
 *
 * @param view Mapping of the pass.
 */
void Maps::draw3DWaypoint(const P3DView& view)
{
    if (!hasWaypoint)
        return;
    if (wptPosX >= tileWidth || wptPosY >= tileHeight)
        return;

    int16_t vx = 0;
    int16_t vy = 0;
    float scale = 0.0f;
    if (!project3DPoint(view, (float)wptPosX, (float)wptPosY, vx, vy, scale))
        return;

    pushWaypointIcon(mapSprite, vx, vy, view.clipTop);
}

/**
 * @brief Draws the labels of the decoded 3D cells over the pseudo-3D viewport.
 *
 * @details Same anchors as the 2D pass, projected, upright and resolved against
 *          placedLabelsCache. One whose box reaches the sky band is dropped.
 *
 * @param view Mapping of the pass.
 */
void Maps::draw3DTileLabels(const P3DView& view)
{
    if (!startLabelFrame())
        return;

    TileLabel label = {};
    auto drawLabel = [&](FeatureRef& feat)
    {
        if (!readTextFeature(feat, label))
            return;

        int16_t vx = 0;
        int16_t vy = 0;
        float anchorScale = 0.0f;
        const float cx = (float)(feat.tileOffsetX + label.x);
        const float cy = (float)(feat.tileOffsetY + label.y);
        if (!project3DPoint(view, cx, cy, vx, vy, anchorScale))
            return;

        int tw = 0;
        int th = 0;
        if (!measureTileLabel(label, tw, th))
            return;
        if (feat.y1 == 0 && th <= UINT8_MAX)
        {
            feat.x1 = (uint8_t)(tw & 0xFF);
            feat.x2 = (uint8_t)(tw >> 8);
            feat.y1 = (uint8_t)th;
        }

        const int16_t boxX = (int16_t)(vx - tw / 2);
        const int16_t boxY = (int16_t)(vy - th);
        if (boxY >= view.clipTop && placeLabel(boxX, boxY, (int16_t)tw, (int16_t)th))
            drawUprightLabel(label, tw, th, vx, boxY);
    };
    for (int i = 0; i < 16; i++)
    {
        for (uint16_t idx : layersText[i])
            drawLabel(featurePool[idx]);
    }

    mapSprite.setTextDatum(lgfx::top_left);
}

/**
 * @brief Draws the pseudo-3D view into mapSprite: sky, terrain, labels, track and waypoint.
 *
 * @details The sky is painted once when the view enters 3D. `clipTop` is the first row with map, and the
 *          overlays stop there.
 *
 * @param heading  Current map heading in degrees (0 = north up, 90 = east up).
 */
void Maps::apply3DPerspective(uint16_t heading)
{
    uint16_t* dst = static_cast<uint16_t*>(mapSprite.getBuffer());
    if (dst == nullptr)
        return;

    const int dstW = (int)mapScrWidth;
    const int dstH = (int)mapScrHeight;
    const int dstStride = (int)(mapSprite.bufferLength() / (mapScrHeight * 2));
    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;

    const int gpsTileX = (int)navArrowPosition.posX;
    const int gpsTileY = (int)navArrowPosition.posY;

    int gpsScreenY = dstH * 3 / 4 - mapClimbShift;

    const float headingRad = static_cast<float>(heading) * (static_cast<float>(M_PI) / 180.0f);
    const float cosH = lutInit ? cosLUT(headingRad) : cosf(headingRad);
    const float sinH = lutInit ? sinLUT(headingRad) : sinf(headingRad);

    const int horizonScreenY = dstH / 5;

    const uint16_t skyColor = 0x5DAE;

    const float halfW = static_cast<float>(dstW) * 0.5f;
    const float invSpan = 1.0f / static_cast<float>(gpsScreenY - horizonScreenY);
    const float poolEdge = static_cast<float>(tilesGrid * mapTileSize);
    int firstTerrainRow = -1;

    if (!skyPainted)
    {
        for (int y = 0; y <= horizonScreenY; y++)
        {
            uint16_t* dstRow = dst + y * dstStride;
            for (int x = 0; x < dstW; x++)
                dstRow[x] = skyColor;
        }
    }

    Maps::skyPainted = true;

    P3DView p3d;
    p3d.buffer = dst;
    p3d.stride = (uint32_t)dstStride;
    p3d.width = (int16_t)dstW;
    p3d.height = (int16_t)dstH;

    p3d.horizonY = (int16_t)horizonScreenY;
    p3d.clipTop = (int16_t)(horizonScreenY + 1);
    p3d.spanY = (float)(gpsScreenY - horizonScreenY);
    p3d.halfWidth = halfW;
    p3d.gpsX = (float)gpsTileX;
    p3d.gpsY = (float)gpsTileY;
    p3d.cosH = cosH;
    p3d.sinH = sinH;
    p3d.cosTilt = tiltCos;
    p3d.depth = focalLength * tiltCos;
    p3d.trackHalf = (float)trackWidthPx() * 0.5f * tiltCos;

    if (sourceOpen)
    {
        draw3DVectorTerrain(p3d, tlX, tlY);

        for (int y = horizonScreenY + 1; y < dstH && firstTerrainRow < 0; y++)
        {
            const float t = static_cast<float>(y - horizonScreenY) * invSpan;
            const float ahead = p3d.depth * (1.0f - t) / t;
            const float centreSx = p3d.gpsX + ahead * sinH;
            const float centreSy = p3d.gpsY - ahead * cosH;
            if (centreSx >= 0.0f && centreSx < poolEdge && centreSy >= 0.0f && centreSy < poolEdge)
                firstTerrainRow = y;
        }
    }

    if (firstTerrainRow < 0)
        return;

    if (firstTerrainRow > horizonScreenY + 1)
        p3d.clipTop = (int16_t)firstTerrainRow;

    draw3DTileLabels(p3d);
    draw3DTrack(p3d);
    draw3DWaypoint(p3d);
}

/**
 * @brief Marks the map for a full redraw on the next render cycle.
 *
 * @details Forces the grid to be queued again and refreshes the 3D view state. Called when the map
 *          content needs to be rebuilt (e.g. track or mode changes).
 */
void Maps::updateMap()
{
    gridStale = true;
    updateView3D();
}

/**
 * @brief Panning map by tile offsets
 * 
 * @param dx X scroll offset
 * @param dy Y scroll offset
 */
void Maps::panMap(int8_t dx, int8_t dy)
{
    Maps::currentMapTile.tilex += dx;
    Maps::currentMapTile.tiley += dy;
}

/**
 * @brief Center map on GPS position
 * 
 * @param lat GPS Latitude
 * @param lon GPS Longitude
 */
void Maps::centerOnGps(float lat, float lon)
{
    Maps::followGps = true;
    scrolling = false;
    Maps::currentMapTile.zoom = Maps::zoomLevel;
    Maps::currentMapTile.tilex = Maps::lon2tilex(lon, Maps::currentMapTile.zoom);
    Maps::currentMapTile.tiley = Maps::lat2tiley(lat, Maps::currentMapTile.zoom);
    Maps::currentMapTile.lat = lat;
    Maps::currentMapTile.lon = lon;
    manualHeading = 0.0f;
    resetScrollState();
}

/**
 * @brief Reset all scroll offsets
 */
void Maps::resetScrollState()
{
    tileX = 0;
    tileY = 0;
    lastTileX = 0;
    lastTileY = 0;
    offsetX = 0;
    offsetY = 0;
    displayOffsetX = 0;
    displayOffsetY = 0;
    pendingDx = 0;
    pendingDy = 0;
    velocityX = 0;
    velocityY = 0;
}

/**
 * @brief Moves the viewed tile along one axis while the scroll offset is past the threshold.
 *
 * @param offset    Scroll offset of the axis, in pixels.
 * @param tile      Tiles scrolled along the axis.
 * @param threshold Offset that steps to the next tile.
 * @param tileSize  Pixels of a tile.
 * @return True when any step was taken, even if two of them cancel out.
 */
static bool stepScrollTile(int16_t& offset, int16_t& tile, int16_t threshold, int16_t tileSize)
{
    bool stepped = false;
    while (offset <= -threshold)
    {
        tile--;
        offset += tileSize;
        stepped = true;
    }
    while (offset >= threshold)
    {
        tile++;
        offset -= tileSize;
        stepped = true;
    }
    return stepped;
}

/**
 * @brief Smooth scroll the map
 * 
 * @param dx X scroll offset
 * @param dy Y scroll offset
 */
void Maps::scrollMap(int16_t dx, int16_t dy)
{
    if (manualHeading != 0.0f)
    {
        float rad = manualHeading * (float)M_PI / 180.0f;
        float c = lutInit ? cosLUT(rad) : cosf(rad);
        float s = lutInit ? sinLUT(rad) : sinf(rad);
        float dxR = (float)dx * c - (float)dy * s;
        float dyR = (float)dx * s + (float)dy * c;
        dx = (int16_t)dxR;
        dy = (int16_t)dyR;
    }
    pendingDx += dx;
    pendingDy += dy;
    scrolling = true;

    const int64_t panWaitStartUs = esp_timer_get_time();
    // Long enough to reach the gap between two tiles of a pass: giving up earlier piles the pan up into a jump.
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) != pdTRUE)
    {
        ESP_LOGW(TAG, "PAN starve | pending %d,%d | wait %.1fms",
                 (int)pendingDx, (int)pendingDy,
                 (esp_timer_get_time() - panWaitStartUs) / 1000.0);
        return;
    }
    dx = pendingDx;
    dy = pendingDy;
    pendingDx = 0;
    pendingDy = 0;

    if (dx != 0 || dy != 0)
    {
        // Following leaves the viewed tile behind: the pan has to start where the map is.
        if (Maps::followGps)
        {
            const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
            Maps::currentMapTile.zoom = Maps::zoomLevel;
            Maps::currentMapTile.tilex = Maps::lon2tilex(gpsSnap.longitude, Maps::zoomLevel);
            Maps::currentMapTile.tiley = Maps::lat2tiley(gpsSnap.latitude, Maps::zoomLevel);
            anchorOffsetAt(gpsSnap.latitude, gpsSnap.longitude);
        }
        Maps::offsetX += dx;
        Maps::offsetY += dy;
        Maps::followGps = false;
    }

    const int16_t maxOffsetX = (tileWidth - mapScrWidth) / 2 - 5;
    const int16_t maxOffsetY = (tileHeight - mapScrHeight) / 2 - 5;

    offsetX = std::clamp<int16_t>(offsetX, -maxOffsetX, maxOffsetX);
    offsetY = std::clamp<int16_t>(offsetY, -maxOffsetY, maxOffsetY);

    #ifdef T4_S3
        const int16_t threshold = 160;
    #else
        const int16_t threshold = 128;
    #endif
    const int16_t entryTileX = tileX;
    const int16_t entryTileY = tileY;

    const bool steppedX = stepScrollTile(offsetX, tileX, threshold, mapTileSize);
    const bool steppedY = stepScrollTile(offsetY, tileY, threshold, mapTileSize);

    if (steppedX || steppedY)
    {
        const int8_t deltaTileX = (int8_t)(tileX - entryTileX);
        const int8_t deltaTileY = (int8_t)(tileY - entryTileY);
        Maps::panMap(deltaTileX, deltaTileY);

        if (source->pansByBand)
        {
            const bool singleStep = (abs(deltaTileX) == 1 && deltaTileY == 0) ||
                                    (abs(deltaTileY) == 1 && deltaTileX == 0);
            if (singleStep)
            {
                Maps::preloadTiles(deltaTileX, deltaTileY);
                // The band is queued against the anchor just adopted, so the display keeps the
                // exact offset: lagging until the strip is painted would snap back on publish.
                lastTileX = tileX;
                lastTileY = tileY;
            }
            else
                generateMap(zoomLevel);
        }
        else
        {
            updateMap();
            generateMap(zoomLevel);
        }

        Maps::redrawMap = true;
    }

    if (!source->pansByBand || pendingTiles.empty())
    {
        displayOffsetX = offsetX;
        displayOffsetY = offsetY;
        lastTileX = tileX;
        lastTileY = tileY;
    }
    else
    {
        const int32_t slackX = (int32_t)((tileWidth - mapScrWidth) / 2);
        const int32_t slackY = (int32_t)((tileHeight - mapScrHeight) / 2);
        const int32_t offX = (int32_t)offsetX + (int32_t)(tileX - lastTileX) * mapTileSize;
        const int32_t offY = (int32_t)offsetY + (int32_t)(tileY - lastTileY) * mapTileSize;
        displayOffsetX = (int16_t)std::clamp(offX, -slackX, slackX);
        displayOffsetY = (int16_t)std::clamp(offY, -slackY, slackY);
    }

    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Incrementally scroll the grid by one tile row or column, for a source that pans by band.
 *
 * @details Queues the incoming edge tiles; the render task decodes them off the GUI thread and a
 *          tile already queued is not queued twice. Then advances the anchor (mapTlX/mapTlY)
 *          and repositions the waypoint.
 *
 * @param dirX X pan direction (-1, 0, +1).
 * @param dirY Y pan direction (-1, 0, +1).
 */
void Maps::preloadTiles(int8_t dirX, int8_t dirY)
{
    const int8_t gridOffset = tilesGrid / 2;

    const uint32_t centerTileIdxX = Maps::currentMapTile.tilex;
    const uint32_t centerTileIdxY = Maps::currentMapTile.tiley;
    const int32_t tlX = (int32_t)centerTileIdxX - gridOffset;
    const int32_t tlY = (int32_t)centerTileIdxY - gridOffset;

    mapTlX = (float)tlX;
    mapTlY = (float)tlY;

    const int16_t panSlack = (int16_t)mapTileSize;
    const int16_t crossSlack = (int16_t)(mapTileSize / 2);

    const bool alongX = dirX != 0;
    const int edge = ((alongX ? dirX : dirY) > 0) ? (tilesGrid - 1) : 0;

    for (int i = 0; i < tilesGrid; i++)
    {
        const int gx = alongX ? edge : i;
        const int gy = alongX ? i : edge;
        if (!tileOverlaps(gx, gy, alongX ? panSlack : crossSlack, alongX ? crossSlack : panSlack))
            continue;
        const uint32_t tx = (uint32_t)(tlX + gx);
        const uint32_t ty = (uint32_t)(tlY + gy);
        if (std::any_of(pendingTiles.begin(), pendingTiles.end(),
                        [tx, ty](const PendingTile& queued) { return queued.x == tx && queued.y == ty; }))
            continue;
        pendingTiles.push_back({tx, ty});
        pendingTilesNotEmpty = true;
    }

    latLonToPixel(destLat, destLon, (int16_t&)wptPosX, (int16_t&)wptPosY);

    redrawMap = true;
    xEventGroupSetBits(mapEventGroup, MAP_EVENT_DONE);
}

/**
 * @brief Returns the LOD (Level of Detail) skip threshold in pixels for the given zoom level.
 *
 * @details Used by renderVectorLine() and renderVectorPolygon() to skip coordinate pairs
 *          that are too close together to be visually relevant at the current zoom.
 *
 * @param zoom Current map zoom level.
 * @return Pixel distance threshold below which coordinates are skipped.
 */
static int16_t getLODThreshold(uint8_t zoom)
{
    return (zoom <= 12) ? 3 : (zoom <= 14) ? 2 : 1;
}

/**
 * @brief Darken a color
 * 
 * @param color 
 * @param amount Dark amount
 * @return uint16_t Darken color
 */
uint16_t Maps::darkenRGB565(const uint16_t color, const float amount)
{
    static uint16_t lastInColor = 0;
    static uint16_t lastFactor = 0;
    static uint16_t lastOutColor = 0;

    uint16_t factor = (uint16_t)((int)((1.0f - amount) * 256.0f));

    if (color == lastInColor && factor == lastFactor)
        return lastOutColor;

    uint8_t r = (color >> 11) & 0x1F;
    uint8_t g = (color >> 5) & 0x3F;
    uint8_t b = color & 0x1F;
    r = (uint8_t)((r * factor) >> 8);
    g = (uint8_t)((g * factor) >> 8);
    b = (uint8_t)((b * factor) >> 8);
    
    lastInColor = color;
    lastFactor = factor;
    lastOutColor = ((r << 11) | (g << 5) | b);
    return lastOutColor;
}

/**
 * @brief Fills a polygon (including shapes with holes/rings) using the Scanline AEL algorithm.
 * 
 * @details Handles several rings, holes included. The edges step in 16-bit fixed point.
 * 
 * @param map        Reference to the target MapCanvas where the polygon is rendered.
 * @param px         Array of X-coordinates for the vertices.
 * @param py         Array of Y-coordinates for the vertices.
 * @param numPoints  Total count of vertices across all rings.
 * @param color      16-bit (RGB565) color for the fill.
 * @param ringCount  The number of independent rings (use 0 or 1 for simple polygons).
 * @param ringEnds   Array containing the end indices for each ring in the px/py arrays. 
 * @param clipX0     Left edge the fill may not cross, in canvas pixels.
 * @param clipX1     Right edge the fill may not cross, in canvas pixels.
 * @param clipY0     Top edge the fill may not cross, in canvas pixels.
 * @param clipY1     Bottom edge the fill may not cross, in canvas pixels.
 */
void Maps::fillPolygonGeneral(MapCanvas &map, const int *px, const int *py, const int numPoints, const uint16_t color, uint16_t ringCount, const uint16_t* ringEnds, const int clipX0, const int clipX1, const int clipY0, const int clipY1)
{
    if (numPoints < 3)
        return;

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();
    const uint32_t stride = map.bufferLength() / ((size_t)surfaceH * 2);
    const uint16_t rawColor = (color >> 8) | (color << 8);

    int minY = INT_MAX;
    int maxY = INT_MIN;
    for (int i = 0; i < numPoints; i++)
    {
        if (py[i] < minY)
            minY = py[i];
        if (py[i] > maxY)
            maxY = py[i];
    }

    if (maxY < 0 || minY >= surfaceH)
        return;

    edgePool.clear();
    if (edgePool.capacity() < (size_t)numPoints)
    {
        // The pool is 20 B per edge and internal RAM cannot hold it, so a dense
        // polygon leans on PSRAM. The allocator throws when neither fits and the
        // firmware has no exceptions, which used to reboot the board.
        try
        {
            edgePool.reserve(numPoints);
        }
        catch (const std::bad_alloc&)
        {
            ESP_LOGE(TAG, "polygon dropped, edge pool %u pts: psram free %u largest %u, internal free %u largest %u",
                     (unsigned)numPoints, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            source->logMemory();
            return;
        }
    }
    int clampedMaxY = std::min(maxY, (int)surfaceH - 1);
    int bucketCount = clampedMaxY - minY + 1;
    // resize() only sets the elements it adds: the older ones still index the previous polygon.
    if ((int)edgeBuckets.size() < bucketCount)
        edgeBuckets.resize(bucketCount);
    std::fill(edgeBuckets.begin(), edgeBuckets.begin() + bucketCount, -1);
    uint16_t count = (ringCount == 0) ? 1 : ringCount;
    uint16_t defaultEnds[1] = { (uint16_t)numPoints };
    const uint16_t* ends = (ringEnds == nullptr) ? defaultEnds : ringEnds;
    int ringStart = 0;

    for (uint16_t r = 0; r < count; r++)
    {
        int ringEnd = ends[r];
        if (ringEnd > numPoints)
            ringEnd = numPoints;
        int ringNumPoints = ringEnd - ringStart;
        if (ringNumPoints < 3)
        {
            ringStart = ringEnd;
            continue;
        }
        for (int i = 0; i < ringNumPoints; i++)
        {
            int next = (i + 1) % ringNumPoints;
            int x1 = px[ringStart + i];
            int y1 = py[ringStart + i];
            int x2 = px[ringStart + next];
            int y2 = py[ringStart + next];
            if (y1 == y2)
                continue;
            int startBucketY = (y1 < y2) ? y1 : y2;
            if (startBucketY > clampedMaxY)
                continue;
            Edge e;
            e.nextActive = -1;
            if (y1 < y2)
            {
                e.yMax = y2;
                e.xVal = x1 << 16;
                e.slope = ((x2 - x1) << 16) / (y2 - y1);
                e.nextInBucket = edgeBuckets[y1 - minY];
                edgePool.push_back(e);
                edgeBuckets[y1 - minY] = edgePool.size() - 1;
            }
            else
            {
                e.yMax = y1;
                e.xVal = x2 << 16;
                e.slope = ((x1 - x2) << 16) / (y1 - y2);
                e.nextInBucket = edgeBuckets[y2 - minY];
                edgePool.push_back(e);
                edgeBuckets[y2 - minY] = edgePool.size() - 1;
            }
        }
        ringStart = ringEnd;
    }

    int activeHead = -1;
    auto insertActiveSorted = [&](int eIdx)
    {
        if (activeHead == -1 || edgePool[eIdx].xVal < edgePool[activeHead].xVal)
        {
            edgePool[eIdx].nextActive = activeHead;
            activeHead = eIdx;
        }
        else
        {
            int s = activeHead;
            while (edgePool[s].nextActive != -1 && edgePool[edgePool[s].nextActive].xVal < edgePool[eIdx].xVal)
                s = edgePool[s].nextActive;
            edgePool[eIdx].nextActive = edgePool[s].nextActive;
            edgePool[s].nextActive = eIdx;
        }
    };
    auto fixInversions = [&]()
    {
        int* pCurrIdx = &activeHead;
        while (edgePool[*pCurrIdx].nextActive != -1)
        {
            int nxt = edgePool[*pCurrIdx].nextActive;
            if (edgePool[nxt].xVal < edgePool[*pCurrIdx].xVal)
            {
                edgePool[*pCurrIdx].nextActive = edgePool[nxt].nextActive;
                edgePool[nxt].nextActive = *pCurrIdx;
                *pCurrIdx = nxt;
            }
            pCurrIdx = &(edgePool[*pCurrIdx].nextActive);
        }
    };
    int startY = std::max(std::max(minY, 0), clipY0);
    int endY = std::min(std::min(maxY, (int)surfaceH - 1), clipY1 - 1);
    if (startY > endY)
        return;
    bool inverted = false;

    if (startY > minY)
    {
        for (int y = minY; y < startY; y++)
        {
            int eIdx = edgeBuckets[y - minY];
            while (eIdx != -1)
            {
                int nextIdx = edgePool[eIdx].nextInBucket;
                edgePool[eIdx].xVal += edgePool[eIdx].slope * (startY - y);
                insertActiveSorted(eIdx);
                eIdx = nextIdx;
            }
        }
        int* pCurrIdx = &activeHead;
        while (*pCurrIdx != -1)
        {
            if (edgePool[*pCurrIdx].yMax <= startY)
                *pCurrIdx = edgePool[*pCurrIdx].nextActive;
            else
                pCurrIdx = &(edgePool[*pCurrIdx].nextActive);
        }
    }

    for (int y = startY; y <= endY; y++)
    {
        int* pCurrIdx = &activeHead;
        while (*pCurrIdx != -1)
        {
            if (edgePool[*pCurrIdx].yMax <= y)
                *pCurrIdx = edgePool[*pCurrIdx].nextActive;
            else
                pCurrIdx = &(edgePool[*pCurrIdx].nextActive);
        }
        int eIdx = edgeBuckets[y - minY];
        while (eIdx != -1)
        {
            int nextIdx = edgePool[eIdx].nextInBucket;
            insertActiveSorted(eIdx);
            eIdx = nextIdx;
        }
        if (activeHead == -1)
        {
            inverted = false;
            continue;
        }
        if (inverted)
        {
            fixInversions();
            inverted = false;
        }

        uint16_t* const row = buf + (uint32_t)y * stride;
        int left = activeHead;
        while (left != -1 && edgePool[left].nextActive != -1)
        {
            int right = edgePool[left].nextActive;
            int xStart = edgePool[left].xVal >> 16;
            int xEnd = edgePool[right].xVal >> 16;
            if (xStart < clipX0)
                xStart = clipX0;
            if (xEnd > clipX1)
                xEnd = clipX1;
            if (xStart < 0)
                xStart = 0;
            if (xEnd > (int)surfaceW)
                xEnd = (int)surfaceW;
            if (xEnd > xStart)
            {
                fillPx += (uint32_t)(xEnd - xStart);
                fillSpanRaw(row + xStart, xEnd - xStart, rawColor);
            }
            left = edgePool[right].nextActive;
        }
        int a = activeHead;
        edgePool[a].xVal += edgePool[a].slope;
        int prevX = edgePool[a].xVal;
        while (edgePool[a].nextActive != -1)
        {
            a = edgePool[a].nextActive;
            edgePool[a].xVal += edgePool[a].slope;
            if (edgePool[a].xVal < prevX)
                inverted = true;
            prevX = edgePool[a].xVal;
        }
    }
}

/**
 * @brief Projects geographic coordinates (Latitude/Longitude) to local pixel coordinates.
 *
 * @details Performs a Web Mercator projection to convert WGS84 decimal degrees into pixel
 *          offsets relative to the top-left tile of a viewport.
 *
 * @param lat Latitude in decimal degrees.
 * @param lon Longitude in decimal degrees.
 * @param px  Output horizontal pixel position relative to the viewport.
 * @param py  Output vertical pixel position relative to the viewport.
 */
void Maps::latLonToPixel(float lat, float lon, int16_t& px, int16_t& py)
{
    const float n = static_cast<float>(1u << gridZoom);
    const float tx = (lon + 180.0f) / 360.0f * n;
    const float merc_n = calcMercatorN(lat);
    const float ty = (1.0f - merc_n / static_cast<float>(M_PI)) / 2.0f * n;
    // Saturate instead of wrapping, leaving room for the pan offset and the rotation.
    const float limit = 22000.0f;
    px = static_cast<int16_t>(fmaxf(-limit, fminf(limit, (tx - mapTlX) * 256.0f)));
    py = static_cast<int16_t>(fmaxf(-limit, fminf(limit, (ty - mapTlY) * 256.0f)));
}

/**
 * @brief Clips a segment to a rectangle with a parametric (Cohen-Sutherland) test.
 *
 * @param x0   Segment start X.
 * @param y0   Segment start Y.
 * @param x1   Segment end X.
 * @param y1   Segment end Y.
 * @param xMin Rectangle left.
 * @param yMin Rectangle top.
 * @param xMax Rectangle right.
 * @param yMax Rectangle bottom.
 * @param cx0  Clipped start X.
 * @param cy0  Clipped start Y.
 * @param cx1  Clipped end X.
 * @param cy1  Clipped end Y.
 * @return True when the segment meets the rectangle, false when it misses it.
 */
static bool clipSegmentRaw(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                           int xMin, int yMin, int xMax, int yMax,
                           int& cx0, int& cy0, int& cx1, int& cy1)
{
    int dx = x1 - x0;
    int dy = y1 - y0;
    int u1 = 0;
    int u2 = 1 << 16;
    int p0 = -dx;
    int p1 = dx;
    int p2 = -dy;
    int p3 = dy;
    int q0 = x0 - xMin;
    int q1 = xMax - x0;
    int q2 = y0 - yMin;
    int q3 = yMax - y0;

    for (int i = 0; i < 4; i++)
    {
        int pi;
        int qi;
        switch (i)
        {
            case 0: pi = p0; qi = q0; break;
            case 1: pi = p1; qi = q1; break;
            case 2: pi = p2; qi = q2; break;
            default: pi = p3; qi = q3; break;
        }
        if (pi == 0)
        {
            if (qi < 0)
                return false;
        }
        else
        {
            int32_t r = ((int32_t)qi << 16) / pi;
            if (pi < 0)
            {
                if (r > u2)
                    return false;
                if (r > u1)
                    u1 = r;
            }
            else
            {
                if (r < u1)
                    return false;
                if (r < u2)
                    u2 = r;
            }
        }
    }

    cx0 = x0 + (int)(((int32_t)dx * u1 + 32768) >> 16);
    cy0 = y0 + (int)(((int32_t)dy * u1 + 32768) >> 16);
    cx1 = x0 + (int)(((int32_t)dx * u2 + 32768) >> 16);
    cy1 = y0 + (int)(((int32_t)dy * u2 + 32768) >> 16);
    return true;
}

/**
 * @brief Rasterizes a clipped line directly into the sprite framebuffer.
 *
 * @details Bresenham clipped to the sprite, without a LovyanGFX call per segment.
 *
 * @param buf      Framebuffer pointer (uint16_t elements).
 * @param stride   Framebuffer stride in uint16_t elements.
 * @param x0       Segment start X.
 * @param y0       Segment start Y.
 * @param x1       Segment end X.
 * @param y1       Segment end Y.
 * @param rawColor Color as stored in the framebuffer (byte-swapped RGB565).
 * @param w        Sprite width.
 * @param h        Sprite height.
 */
static void drawLineRaw(uint16_t* buf, uint32_t stride, int16_t x0, int16_t y0,
                        int16_t x1, int16_t y1, uint16_t rawColor, int16_t w, int16_t h)
{
    if (x0 >= 0 && x0 < w && x1 >= 0 && x1 < w &&
        y0 >= 0 && y0 < h && y1 >= 0 && y1 < h)
    {
        int sx = (x0 < x1) ? 1 : -1;
        int sy = (y0 < y1) ? 1 : -1;
        int dx = abs(x1 - x0);
        int dy = -abs(y1 - y0);
        int err = dx + dy;
        linePx += (uint32_t)(std::max(abs(x1 - x0), abs(y1 - y0)) + 1);
        uint16_t* row = buf + (uint32_t)y0 * stride + x0;
        int rowStep = sy * (int)stride;
        while (true)
        {
            *row = rawColor;
            if (x0 == x1 && y0 == y1)
                break;
            int e2 = 2 * err;
            if (e2 >= dy)
            {
                err += dy;
                x0 += sx;
                row += sx;
            }
            if (e2 <= dx)
            {
                err += dx;
                y0 += sy;
                row += rowStep;
            }
        }
        return;
    }

    int xs;
    int ys;
    int xe;
    int ye;
    if (!clipSegmentRaw(x0, y0, x1, y1, 0, 0, w - 1, h - 1, xs, ys, xe, ye))
        return;

    int sx = (xs < xe) ? 1 : -1;
    int sy = (ys < ye) ? 1 : -1;
    int dx = abs(xe - xs);
    int dy = -abs(ye - ys);
    int err = dx + dy;
    linePx += (uint32_t)(std::max(abs(xe - xs), abs(ye - ys)) + 1);
    while (true)
    {
        buf[(uint32_t)ys * stride + xs] = rawColor;
        if (xs == xe && ys == ye)
            break;
        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            xs += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            ys += sy;
        }
    }
}

/**
 * @brief Walks the centre of a clipped segment once and writes the width run at each step.
 *
 * @details The displaced walks shared the centre sequence, so one step covers the same pixels
 *          as the whole set of offsets: a column when the segment dominates X, a row otherwise.
 *
 * @param buf       Framebuffer pointer (uint16_t elements).
 * @param stride    Framebuffer stride in uint16_t elements.
 * @param ax        Clipped start X.
 * @param ay        Clipped start Y.
 * @param bx        Clipped end X.
 * @param by        Clipped end Y.
 * @param half      Half the line width, in pixels.
 * @param offsetIsY True when the run is a column, false when it is a row.
 * @param rawColor  Color as stored in the framebuffer (byte-swapped RGB565).
 * @param w         Sprite width.
 * @param h         Sprite height.
 */
static void drawThickRunRaw(uint16_t* buf, uint32_t stride, int ax, int ay, int bx, int by,
                            int half, bool offsetIsY, uint16_t rawColor, int16_t w, int16_t h)
{
    int sx = (ax < bx) ? 1 : -1;
    int sy = (ay < by) ? 1 : -1;
    int dx = abs(bx - ax);
    int dy = -abs(by - ay);
    int err = dx + dy;
    while (true)
    {
        if (offsetIsY)
        {
            int runY0 = ay - half;
            int runY1 = ay + half;
            if (runY0 < 0)
                runY0 = 0;
            if (runY1 > h - 1)
                runY1 = h - 1;
            uint16_t* p = buf + (uint32_t)runY0 * stride + (uint32_t)ax;
            for (int y = runY0; y <= runY1; y++)
            {
                *p = rawColor;
                p += stride;
            }
            linePx += (uint32_t)(runY1 - runY0 + 1);
        }
        else
        {
            int runX0 = ax - half;
            int runX1 = ax + half;
            if (runX0 < 0)
                runX0 = 0;
            if (runX1 > w - 1)
                runX1 = w - 1;
            uint16_t* p = buf + (uint32_t)ay * stride + (uint32_t)runX0;
            const int runLen = runX1 - runX0 + 1;
            for (int x = 0; x < runLen; x++)
                *p++ = rawColor;
            linePx += (uint32_t)runLen;
        }
        if (ax == bx && ay == by)
            break;
        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            ax += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            ay += sy;
        }
    }
}

/**
 * @brief Draws a thick line directly into the framebuffer, clipping once per segment.
 *
 * @param buf      Framebuffer pointer (uint16_t elements).
 * @param stride   Framebuffer stride in uint16_t elements.
 * @param x0       Segment start X.
 * @param y0       Segment start Y.
 * @param x1       Segment end X.
 * @param y1       Segment end Y.
 * @param width    Line width in pixels.
 * @param rawColor Color as stored in the framebuffer (byte-swapped RGB565).
 * @param w        Sprite width.
 * @param h        Sprite height.
 */
static void drawThickLineRaw(uint16_t* buf, uint32_t stride, int16_t x0, int16_t y0,
                             int16_t x1, int16_t y1, uint8_t width, uint16_t rawColor,
                             int16_t w, int16_t h)
{
    if (width <= 1)
    {
        drawLineRaw(buf, stride, x0, y0, x1, y1, rawColor, w, h);
        return;
    }
    int16_t dx = x1 - x0;
    int16_t dy = y1 - y0;
    int8_t half = (int8_t)(width / 2);

    if (dx == 0 || dy == 0)
    {
        int16_t xa;
        int16_t xb;
        int16_t ya;
        int16_t yb;
        if (dx == 0)
        {
            xa = x0 - half;
            xb = x0 + half;
            ya = (y0 < y1) ? y0 : y1;
            yb = (y0 < y1) ? y1 : y0;
        }
        else
        {
            ya = y0 - half;
            yb = y0 + half;
            xa = (x0 < x1) ? x0 : x1;
            xb = (x0 < x1) ? x1 : x0;
        }
        int16_t cx0 = (xa > 0) ? xa : 0;
        int16_t cx1 = (xb < w - 1) ? xb : (w - 1);
        int16_t cy0 = (ya > 0) ? ya : 0;
        int16_t cy1 = (yb < h - 1) ? yb : (h - 1);
        if (cx0 > cx1 || cy0 > cy1)
            return;
        linePx += (uint32_t)(cx1 - cx0 + 1) * (uint32_t)(cy1 - cy0 + 1);
        for (int16_t yy = cy0; yy <= cy1; yy++)
        {
            uint16_t* p = buf + (uint32_t)yy * stride + cx0;
            for (int16_t xx = cx0; xx <= cx1; xx++)
                *p++ = rawColor;
        }
        return;
    }

    const bool offsetIsY = abs(dx) >= abs(dy);
    const int xMin = 0;
    const int yMin = offsetIsY ? -half : 0;
    const int xMax = offsetIsY ? (w - 1) : (w - 1 + half);
    const int yMax = offsetIsY ? (h - 1 + half) : (h - 1);
    int ax = x0;
    int ay = y0;
    int bx = x1;
    int by = y1;
    const bool centreInside = x0 >= xMin && x0 <= xMax && x1 >= xMin && x1 <= xMax &&
                              y0 >= yMin && y0 <= yMax && y1 >= yMin && y1 <= yMax;
    if (!centreInside)
    {
        if (!clipSegmentRaw(x0, y0, x1, y1, xMin, yMin, xMax, yMax, ax, ay, bx, by))
            return;
    }
    drawThickRunRaw(buf, stride, ax, ay, bx, by, half, offsetIsY, rawColor, w, h);
}

/**
 * @brief Walk state of one quad edge, one rounded X per row.
 */
struct QuadEdge
{
    int first;
    int last;
    int x;
    int error;
    int step;
    int errorStep;
    int denominator;
};

/**
 * @brief Integer division rounded towards minus infinity.
 *
 * @param value   Dividend.
 * @param divisor Positive divisor.
 * @return Floored quotient.
 */
static inline int floorDiv(int value, int divisor)
{
    const int quotient = value / divisor;
    return (value % divisor < 0) ? quotient - 1 : quotient;
}

/**
 * @brief Fills a convex quad clipped to the sprite and to the rows below a top edge.
 *
 * @details Each edge is set up once and stepped with integers; a row spans its leftmost and
 *          rightmost crossing.
 *
 * @param buf      Framebuffer pointer (uint16_t elements).
 * @param stride   Framebuffer stride in uint16_t elements.
 * @param ax       First corner X.
 * @param ay       First corner Y.
 * @param bx       Second corner X.
 * @param by       Second corner Y.
 * @param cx       Third corner X.
 * @param cy       Third corner Y.
 * @param dx       Fourth corner X.
 * @param dy       Fourth corner Y.
 * @param rawColor Color as stored in the framebuffer.
 * @param w        Sprite width.
 * @param h        Sprite height.
 * @param clipTop  First row the fill may write.
 */
static void fillQuadRaw(uint16_t* buf, uint32_t stride, int16_t ax, int16_t ay, int16_t bx,
                        int16_t by, int16_t cx, int16_t cy, int16_t dx, int16_t dy,
                        uint16_t rawColor, int16_t w, int16_t h, int16_t clipTop)
{
    const int16_t xs[4] = {ax, bx, cx, dx};
    const int16_t ys[4] = {ay, by, cy, dy};

    int16_t minX = xs[0];
    int16_t maxX = xs[0];
    int16_t minY = ys[0];
    int16_t maxY = ys[0];
    for (int i = 1; i < 4; i++)
    {
        if (xs[i] < minX)
            minX = xs[i];
        if (xs[i] > maxX)
            maxX = xs[i];
        if (ys[i] < minY)
            minY = ys[i];
        if (ys[i] > maxY)
            maxY = ys[i];
    }

    if (maxX < 0 || minX >= w || maxY < clipTop || minY >= h)
    {
        return;
    }
    if (minY < clipTop)
        minY = clipTop;
    if (maxY > h - 1)
        maxY = h - 1;
    if (minY > maxY)
        return;

    QuadEdge edges[4];
    int count = 0;
    for (int e = 0; e < 4; e++)
    {
        const int next = (e + 1) & 3;
        if (ys[e] == ys[next])
            continue;

        const int top = (ys[e] < ys[next]) ? e : next;
        const int bottom = (top == e) ? next : e;
        QuadEdge& edge = edges[count];
        edge.first = std::max<int>(ys[top], minY);
        edge.last = std::min<int>(ys[bottom], maxY);
        if (edge.first > edge.last)
            continue;

        const int deltaX = xs[bottom] - xs[top];
        const int deltaY = ys[bottom] - ys[top];
        edge.denominator = 2 * deltaY;
        const int start = 2 * deltaX * (edge.first - ys[top]) + deltaY;
        const int offset = floorDiv(start, edge.denominator);
        edge.x = xs[top] + offset;
        edge.error = start - offset * edge.denominator;
        edge.step = floorDiv(2 * deltaX, edge.denominator);
        edge.errorStep = 2 * deltaX - edge.step * edge.denominator;
        count++;
    }

    for (int y = minY; y <= maxY; y++)
    {
        int spanLeft = maxX;
        int spanRight = minX;
        bool crossed = false;
        for (int e = 0; e < count; e++)
        {
            QuadEdge& edge = edges[e];
            if (y < edge.first || y > edge.last)
                continue;

            if (edge.x < spanLeft)
                spanLeft = edge.x;
            if (edge.x > spanRight)
                spanRight = edge.x;
            crossed = true;

            edge.x += edge.step;
            edge.error += edge.errorStep;
            if (edge.error >= edge.denominator)
            {
                edge.x++;
                edge.error -= edge.denominator;
            }
        }

        if (!crossed)
        {
            spanLeft = minX;
            spanRight = maxX;
        }
        if (spanLeft < 0)
            spanLeft = 0;
        if (spanRight > w - 1)
            spanRight = w - 1;
        if (spanLeft > spanRight)
            continue;

        uint16_t* p = buf + (uint32_t)y * stride + (uint32_t)spanLeft;
        for (int x = spanLeft; x <= spanRight; x++)
            *p++ = rawColor;
        linePx += (uint32_t)(spanRight - spanLeft + 1);
    }
}

/**
 * @brief Reads every vertex of a feature into the shared coordinate buffer.
 *
 * @param ref     Feature to read.
 * @param shift   Bits dropped from each coordinate: 4 for tile pixels, 0 for 1/16 of a pixel.
 * @param originX Added to each X after the shift.
 * @param originY Added to each Y after the shift.
 * @return Cursor past the last vertex, or nullptr when they do not fit or the payload is short.
 */
uint8_t* Maps::decodeVertices(const FeatureRef& ref, int shift, int16_t originX, int16_t originY)
{
    if ((size_t)ref.coordCount * 2 > decodedCoords.capacity())
        return nullptr;

    int16_t* out = decodedCoords.data();
    uint8_t* p = ref.ptr;
    const uint8_t* end = ref.ptr + ref.payloadSize;
    int32_t curX = 0;
    int32_t curY = 0;
    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        if (!readVertex(p, end, curX, curY))
            return nullptr;
        *out++ = (int16_t)(originX + (curX >> shift));
        *out++ = (int16_t)(originY + (curY >> shift));
    }
    return p;
}

/**
 * @brief Reads the ring table of a polygon into the shared ring buffer.
 *
 * @param ref   Polygon feature.
 * @param table Cursor past its last vertex.
 * @return Number of rings, or 0 when there is no table or it is not valid.
 */
uint16_t Maps::readRingEnds(const FeatureRef& ref, const uint8_t* table)
{
    const size_t available = ref.payloadSize - (size_t)(table - ref.ptr);
    if (available < 2)
        return 0;
    const uint16_t ringCount = table[0] | (table[1] << 8);
    if (ringCount > ringEndsCache.capacity() || (size_t)(2 + ringCount * 2) > available)
        return 0;

    uint16_t* ends = ringEndsCache.data();
    uint16_t prevEnd = 0;
    for (uint16_t r = 0; r < ringCount; r++)
    {
        table += 2;
        const uint16_t ringEnd = table[0] | (table[1] << 8);
        if (ringEnd <= prevEnd || ringEnd > ref.coordCount)
            return 0;
        ends[r] = ringEnd;
        prevEnd = ringEnd;
    }
    return ringCount;
}

/**
 * @brief Draws the outline of the polygon held in the projection buffers, at high zoom only.
 *
 * @param ref       Polygon feature.
 * @param buf       Framebuffer.
 * @param stride    Framebuffer stride in pixels.
 * @param w         Width of the surface.
 * @param h         Height of the surface.
 * @param clipTop   First row that may be painted.
 * @param ringEnds  End index of each ring.
 * @param ringCount Number of rings.
 */
void Maps::drawPolygonOutline(const FeatureRef& ref, uint16_t* buf, uint32_t stride, int16_t w, int16_t h,
                              int16_t clipTop, const uint16_t* ringEnds, uint16_t ringCount)
{
    if (!ref.casing || gridZoom < 16)
        return;

    const uint16_t color = darkenRGB565(ref.color, 0.18f);
    const uint16_t rawColor = (color >> 8) | (color << 8);
    const int* px = projBuf32X.data();
    const int* py = projBuf32Y.data();
    uint32_t start = 0;
    for (uint16_t r = 0; r < ringCount; r++)
    {
        for (uint32_t i = start; i < ringEnds[r]; i++)
        {
            const uint32_t next = (i + 1 < ringEnds[r]) ? i + 1 : start;
            drawLineRaw(buf + (uint32_t)clipTop * stride, stride, px[i], py[i] - clipTop, px[next], py[next] - clipTop,
                        rawColor, w, h - clipTop);
        }
        start = ringEnds[r];
    }
}

/**
 * @brief Width and colour of a line, or of its outline.
 *
 * @param ref      Line feature.
 * @param isCasing True for the outline: wider and darker.
 * @param rawColor Output: colour in framebuffer byte order.
 * @return Width in pixels, or 0 when the line has no outline.
 */
uint8_t Maps::lineStyle(const FeatureRef& ref, bool isCasing, uint16_t& rawColor)
{
    if (isCasing && ref.priority < 13)
        return 0;

    const uint16_t color = isCasing ? darkenRGB565(ref.color, 0.3f) : ref.color;
    rawColor = (color >> 8) | (color << 8);
    float width = (ref.width == 0 ? 2 : ref.width) / 2.0f;
    if (isCasing)
        width += 1.0f;
    return (width <= 1.1f) ? 1 : (uint8_t)(width + 0.5f);
}

/**
 * @brief Renders a vector line (roads, paths, etc.) onto a sprite.
 *
 * @details The casing is a wider and darker line under the main one. Vertices too close for the zoom are skipped.
 *
 * @param ref Reference to the feature data, including coordinates and style.
 * @param map The target MapCanvas for rendering.
 * @param isCasing  If true, renders the line outline (wider and darkened).
 *                  If false, renders the main line body.
 */
void Maps::renderVectorLine(const FeatureRef& ref, MapCanvas& map, bool isCasing)
{
    if (ref.coordCount < 2)
        return;

    uint16_t rawColor = 0;
    const uint8_t width = lineStyle(ref, isCasing, rawColor);
    if (width == 0)
        return;
    if (decodeVertices(ref, 4, ref.tileOffsetX, ref.tileOffsetY) == nullptr)
        return;

    const int16_t* coords = decodedCoords.data();
    int16_t lastPx = -32768;
    int16_t lastPy = -32768;
    const int16_t w = (int16_t)map.width();
    const int16_t h = (int16_t)map.height();
    const int16_t lodThreshold = getLODThreshold(gridZoom);

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    const uint32_t stride = map.bufferLength() / ((size_t)h * 2);

    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        int16_t px = coords[i * 2];
        int16_t py = coords[i * 2 + 1];

        if (i > 0)
        {
            if (abs(px - lastPx) < lodThreshold && abs(py - lastPy) < lodThreshold)
            {
                if (i < ref.coordCount - 1)
                    continue;
            }

            if (!((px < 0 && lastPx < 0) || (px >= w && lastPx >= w) || (py < 0 && lastPy < 0) || (py >= h && lastPy >= h)))
                drawThickLineRaw(buf, stride, lastPx, lastPy, px, py, width, rawColor, w, h);
        }
        lastPx = px;
        lastPy = py;
    }
}

/**
 * @brief Renders a vector polygon (parks, water, buildings) onto a sprite.
 * 
 * @details Handles several rings, holes included. Only a single ring skips the vertices too close for the zoom. High
 *          zooms add an outline.
 *
 * @param ref  Reference to the feature data, including vertex pointers, 
 *             colors, and styling metadata.
 * @param map  The target MapCanvas where the polygon and its outline will be drawn.
 */
void Maps::renderVectorPolygon(const FeatureRef& ref, MapCanvas& map)
{
    if (ref.coordCount < 3 || ref.coordCount > MAX_POLYGON_POINTS)
        return;

    const uint8_t* table = decodeVertices(ref, 4, ref.tileOffsetX, ref.tileOffsetY);
    if (table == nullptr)
        return;
    const uint16_t ringCount = readRingEnds(ref, table);
    const int16_t* coords = decodedCoords.data();
    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();

    if (ref.coordCount > projBuf32X.capacity())
        return;
    int minPx = INT_MAX;
    int maxPx = INT_MIN;
    int minPy = INT_MAX;
    int maxPy = INT_MIN;
    int16_t lastX = -32768;
    int16_t lastY = -32768;
    uint16_t actualPoints = 0;
    const int16_t lodThreshold = getLODThreshold(gridZoom);

    for (size_t i = 0; i < ref.coordCount; i++)
    {
        int16_t curX = coords[i * 2];
        int16_t curY = coords[i * 2 + 1];
        if (ringCount == 0 && i > 0 && abs(curX - lastX) < lodThreshold && abs(curY - lastY) < lodThreshold && i < ref.coordCount - 1)
            continue;
        projBuf32X[actualPoints] = curX;
        projBuf32Y[actualPoints] = curY;
        if (curX < minPx)
            minPx = curX;
        if (curX > maxPx)
            maxPx = curX;
        if (curY < minPy)
            minPy = curY;
        if (curY > maxPy)
            maxPy = curY;
        lastX = curX;
        lastY = curY;
        actualPoints++;
    }
    if (maxPx < 0 || minPx >= surfaceW || maxPy < 0 || minPy >= surfaceH)
        return;

    const uint16_t* ringEnds = (ringCount > 0) ? ringEndsCache.data() : &actualPoints;
    const uint16_t rings = (ringCount > 0) ? ringCount : 1;
    const int* px = projBuf32X.data();
    const int* py = projBuf32Y.data();
    if (source->clipsAtTileEdge)
        fillPolygonGeneral(map, px, py, actualPoints, ref.color, rings, ringEnds,
                           ref.tileOffsetX, ref.tileOffsetX + mapTileSize,
                           ref.tileOffsetY, ref.tileOffsetY + mapTileSize);
    else
        fillPolygonGeneral(map, px, py, actualPoints, ref.color, rings, ringEnds);

    drawPolygonOutline(ref, static_cast<uint16_t*>(map.getBuffer()), map.bufferLength() / ((size_t)surfaceH * 2),
                       surfaceW, surfaceH, 0, ringEnds, rings);
}

/**
 * @brief Renders a vector point (POI) as a filled circle.
 * 
 * @details Decodes the point's coordinates using ZigZag/VarInt, applies the tile offset, 
 *          and draws a circle at the resulting position if it falls within the tile bounds.
 * 
 * @param ref Reference to the point feature data and styling.
 * @param map The target sprite for rendering.
 */
void Maps::renderVectorPoint(const FeatureRef& ref, MapCanvas& map)
{
    if (ref.coordCount == 0)
        return;
    uint8_t* p = ref.ptr;
    int32_t x = 0;
    int32_t y = 0;
    if (!readVertex(p, ref.ptr + ref.payloadSize, x, y))
        return;
    int16_t px = ref.tileOffsetX + (x >> 4);
    int16_t py = ref.tileOffsetY + (y >> 4);

    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();
    if (px < 0 || px >= surfaceW || py < 0 || py >= surfaceH)
        return;

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    uint32_t stride = map.bufferLength() / ((size_t)surfaceH * 2);
    uint16_t rawColor = (ref.color >> 8) | (ref.color << 8);
    for (int dy = -3; dy <= 3; dy++)
    {
        int rowY = py + dy;
        if (rowY < 0 || rowY >= surfaceH)
            continue;
        int halfW = (int)sqrtf((float)(9 - dy * dy));
        int x0 = px - halfW;
        int x1 = px + halfW;
        if (x0 < 0)
            x0 = 0;
        if (x1 >= surfaceW)
            x1 = surfaceW - 1;
        uint16_t* row = buf + (uint32_t)rowY * stride + x0;
        for (int x = x0; x <= x1; x++)
            *row++ = rawColor;
    }
}


/**
 * @brief Tells whether a ground box can reach the pseudo-3D viewport.
 *
 * @details The footprint of the viewport on the ground is bounded by the bottom row and by two
 *          straight sides, so a box with its four corners past one of them is not drawn.
 *
 * @param view Mapping of the pass.
 * @param x0   Left edge in grid-canvas coordinates.
 * @param y0   Top edge in grid-canvas coordinates.
 * @param x1   Right edge in grid-canvas coordinates.
 * @param y1   Bottom edge in grid-canvas coordinates.
 * @return False when the whole box is outside.
 */
bool Maps::ground3DVisible(const P3DView& view, float x0, float y0, float x1, float y1) const
{
    const float margin = 8.0f;
    const float bottomT = (float)(view.height - 1 - view.horizonY) / view.spanY;
    const float bottomDepth = view.depth / bottomT - view.depth - margin;
    const float sideSlope = view.halfWidth * view.cosTilt / view.depth;
    const float cornerX[4] = {x0, x1, x1, x0};
    const float cornerY[4] = {y0, y0, y1, y1};
    uint8_t behind = 0;
    uint8_t left = 0;
    uint8_t right = 0;

    for (int i = 0; i < 4; i++)
    {
        const float dx = cornerX[i] - view.gpsX;
        const float dy = cornerY[i] - view.gpsY;
        const float u = dx * view.cosH + dy * view.sinH;
        const float v = dx * view.sinH - dy * view.cosH;
        const float side = sideSlope * (v + view.depth) + margin;
        if (v < bottomDepth)
            behind++;
        if (u < -side)
            left++;
        if (u > side)
            right++;
    }

    return behind < 4 && left < 4 && right < 4;
}

/**
 * @brief Per-vertex division of the 3D projection.
 *
 * @details Xtensa calls the library for '/': two Newton steps over recip0.s stay inline.
 *
 * @param num Dividend.
 * @param den Divisor, never zero.
 * @return Quotient.
 */
static inline float projectDivide(float num, float den)
{
#ifdef __XTENSA__
    float r;
    float e;
    asm volatile("recip0.s %0, %2\n"
                 "const.s %1, 1\n"
                 "msub.s %1, %2, %0\n"
                 "madd.s %0, %0, %1\n"
                 "const.s %1, 1\n"
                 "msub.s %1, %2, %0\n"
                 "madd.s %0, %0, %1\n"
                 : "=&f"(r), "=&f"(e) : "f"(den));
    return num * r;
#else
    return num / den;
#endif
}

/**
 * @brief Per-vertex rounding to a pixel of the 3D projection.
 *
 * @details lroundf() is a library call; round.s differs only on exact halves, which go to even.
 *
 * @param x Value in pixels.
 * @return Nearest integer.
 */
static inline int projectRound(float x)
{
#ifdef __XTENSA__
    int r;
    asm volatile("round.s %0, %1, 0" : "=a"(r) : "f"(x));
    return r;
#else
    return (int)lroundf(x);
#endif
}

/**
 * @brief Clips one ring against the near plane and projects it into the polygon buffers.
 *
 * @details Vertices that fall on the pixel of the previous one are dropped.
 *
 * @param view    Mapping of the pass.
 * @param coords  Ring vertices as X, Y pairs in 1/16 of a tile pixel.
 * @param count   Vertices of the ring.
 * @param originX Grid-canvas X of the tile.
 * @param originY Grid-canvas Y of the tile.
 * @param used    Points already in the buffers.
 * @return Points in the buffers, or UINT32_MAX when they do not fit.
 */
uint32_t Maps::project3DRing(const P3DView& view, const int16_t* coords, uint32_t count,
                             float originX, float originY, uint32_t used)
{
    const float nearDepth = -view.depth * 0.75f;
    const float invCos = 1.0f / view.cosTilt;
    const uint32_t first = used;
    const uint32_t limit = (uint32_t)projBuf32X.capacity();
    int* outX = projBuf32X.data();
    int* outY = projBuf32Y.data();
    bool full = false;

    auto emit = [&](float u, float v)
    {
        const float t = projectDivide(view.depth, view.depth + v);
        const int px = projectRound(view.halfWidth + u * t * invCos);
        const int py = projectRound((float)view.horizonY + t * view.spanY);
        if (used > first && outX[used - 1] == px && outY[used - 1] == py)
            return;
        if (used >= limit)
        {
            full = true;
            return;
        }
        outX[used] = px;
        outY[used] = py;
        used++;
    };

    float dx = originX + coords[(count - 1) * 2] * 0.0625f - view.gpsX;
    float dy = originY + coords[(count - 1) * 2 + 1] * 0.0625f - view.gpsY;
    float prevU = dx * view.cosH + dy * view.sinH;
    float prevV = dx * view.sinH - dy * view.cosH;

    for (uint32_t i = 0; i < count; i++)
    {
        dx = originX + coords[i * 2] * 0.0625f - view.gpsX;
        dy = originY + coords[i * 2 + 1] * 0.0625f - view.gpsY;
        const float u = dx * view.cosH + dy * view.sinH;
        const float v = dx * view.sinH - dy * view.cosH;

        if ((prevV >= nearDepth) != (v >= nearDepth))
        {
            const float f = (nearDepth - prevV) / (v - prevV);
            emit(prevU + (u - prevU) * f, nearDepth);
        }
        if (v >= nearDepth)
            emit(u, v);

        prevU = u;
        prevV = v;
    }

    return full ? UINT32_MAX : used;
}

/**
 * @brief Draws one polygon feature in perspective.
 *
 * @param view Mapping of the pass.
 * @param ref  Feature to draw.
 */
void Maps::draw3DVectorPolygon(const P3DView& view, const FeatureRef& ref)
{
    if (ref.coordCount < 3 || ref.coordCount > MAX_POLYGON_POINTS)
        return;

    const uint8_t* table = decodeVertices(ref, 0, 0, 0);
    if (table == nullptr)
        return;
    const uint16_t ringCount = readRingEnds(ref, table);
    const int16_t* coords = decodedCoords.data();

    // The projected ends replace the read ones: a ring never lands ahead of its own entry.
    uint16_t* outEnds = ringEndsCache.data();
    uint16_t outRings = 0;
    uint32_t used = 0;
    uint16_t ringStart = 0;
    const uint16_t rings = (ringCount == 0) ? 1 : ringCount;

    for (uint16_t r = 0; r < rings; r++)
    {
        const uint16_t ringEnd = (ringCount > 0) ? outEnds[r] : ref.coordCount;
        const uint32_t next = project3DRing(view, coords + ringStart * 2, ringEnd - ringStart,
                                            ref.tileOffsetX, ref.tileOffsetY, used);
        if (next == UINT32_MAX)
            return;
        if (next - used >= 3)
        {
            used = next;
            outEnds[outRings] = (uint16_t)used;
            outRings++;
        }
        ringStart = ringEnd;
    }

    if (outRings == 0)
        return;

    fillPolygonGeneral(mapSprite, projBuf32X.data(), projBuf32Y.data(), (int)used, ref.color, outRings, outEnds,
                       0, view.width, view.clipTop, view.height);
    drawPolygonOutline(ref, view.buffer, view.stride, view.width, view.height, view.clipTop, outEnds, outRings);
}

/**
 * @brief Draws one line feature in perspective.
 *
 * @details One pixel lines are plain segments; wider ones are a ribbon whose half width follows
 *          the depth of each vertex.
 *
 * @param view     Mapping of the pass.
 * @param ref      Feature to draw.
 * @param isCasing True to draw the outline of the line.
 */
void Maps::draw3DVectorLine(const P3DView& view, const FeatureRef& ref, bool isCasing)
{
    if (ref.coordCount < 2)
        return;

    uint16_t rawColor = 0;
    const uint8_t groundWidth = lineStyle(ref, isCasing, rawColor);
    if (groundWidth == 0)
        return;
    const bool wide = groundWidth > 1;

    const float nearDepth = -view.depth * 0.75f;
    const float invCos = 1.0f / view.cosTilt;
    float penX = 0.0f;
    float penY = 0.0f;
    bool open = false;

    auto toScreen = [&](float u, float v, float& px, float& py, float& half)
    {
        const float t = projectDivide(view.depth, view.depth + v);
        px = view.halfWidth + u * t * invCos;
        py = (float)view.horizonY + t * view.spanY;
        half = fminf(24.0f, fmaxf(0.5f, groundWidth * 0.5f * t * invCos));
    };
    auto start = [&](float px, float py, float half)
    {
        if (wide)
            ribbonAdd(px, py, half);
        penX = px;
        penY = py;
        open = true;
    };
    auto lineTo = [&](float px, float py, float half)
    {
        if (wide)
        {
            ribbonAdd(px, py, half);
        }
        else
        {
            // The sky above clipTop is painted once, so a thin line must not reach it.
            drawLineRaw(view.buffer + (uint32_t)view.clipTop * view.stride, view.stride,
                        (int16_t)projectRound(penX), (int16_t)(projectRound(penY) - view.clipTop),
                        (int16_t)projectRound(px), (int16_t)(projectRound(py) - view.clipTop),
                        rawColor, view.width, view.height - view.clipTop);
        }
        penX = px;
        penY = py;
    };
    auto close = [&]()
    {
        if (wide)
        {
            ribbonEnd();
        }
        open = false;
    };

    if (wide)
        ribbonBegin(view.buffer, view.stride, view.width, view.height, view.clipTop, rawColor);

    uint8_t* p = ref.ptr;
    const uint8_t* coordEnd = ref.ptr + ref.payloadSize;
    int32_t curX = 0;
    int32_t curY = 0;
    float prevU = 0.0f;
    float prevV = 0.0f;

    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        if (!readVertex(p, coordEnd, curX, curY))
            break;

        const float dx = ref.tileOffsetX + curX * 0.0625f - view.gpsX;
        const float dy = ref.tileOffsetY + curY * 0.0625f - view.gpsY;
        const float u = dx * view.cosH + dy * view.sinH;
        const float v = dx * view.sinH - dy * view.cosH;

        if (i > 0)
        {
            if (prevV < nearDepth && v < nearDepth)
                close();
            else
            {
                float px = 0.0f;
                float py = 0.0f;
                float half = 0.0f;
                if (!open)
                {
                    float fromU = prevU;
                    float fromV = prevV;
                    if (prevV < nearDepth)
                    {
                        const float f = (nearDepth - prevV) / (v - prevV);
                        fromU = prevU + (u - prevU) * f;
                        fromV = nearDepth;
                    }
                    toScreen(fromU, fromV, px, py, half);
                    start(px, py, half);
                }

                if (v < nearDepth)
                {
                    const float f = (nearDepth - prevV) / (v - prevV);
                    toScreen(prevU + (u - prevU) * f, nearDepth, px, py, half);
                    lineTo(px, py, half);
                    close();
                }
                else
                {
                    toScreen(u, v, px, py, half);
                    const bool last = (i == ref.coordCount - 1);
                    if (last || fabsf(px - penX) >= 2.5f || fabsf(py - penY) >= 2.5f)
                        lineTo(px, py, half);
                }
            }
        }

        prevU = u;
        prevV = v;
    }

    close();
}

/**
 * @brief Draws one point feature in perspective.
 *
 * @param view Mapping of the pass.
 * @param ref  Feature to draw.
 */
void Maps::draw3DVectorPoint(const P3DView& view, const FeatureRef& ref)
{
    if (ref.coordCount == 0)
        return;

    uint8_t* p = ref.ptr;
    int32_t x = 0;
    int32_t y = 0;
    if (!readVertex(p, ref.ptr + ref.payloadSize, x, y))
        return;

    int16_t sx = 0;
    int16_t sy = 0;
    float scale = 0.0f;
    if (!project3DPoint(view, ref.tileOffsetX + x * 0.0625f, ref.tileOffsetY + y * 0.0625f, sx, sy, scale))
        return;
    if (sy - 3 < view.clipTop || sy >= view.height)
        return;

    mapSprite.fillCircle(sx, sy, 3, ref.color);
}

#if defined(CONFIG_IDF_TARGET_ESP32P4)
/**
 * @brief Fills whole rows of the 3D buffer with the PPA, when the buffer is not on a cache line.
 *
 * @details The PPA picture has to start on a cache line, so it starts just before the first row and the block ends
 *          short by that distance: the caller writes those pixels. A failure turns it off for the session.
 *
 * @param buffer First pixel of the buffer.
 * @param stride Pixels between rows.
 * @param width  Pixels to fill in each row.
 * @param first  First row wanted.
 * @param last   One past the last row wanted.
 * @param raw    Colour in framebuffer byte order.
 * @param done   Receives the first and the one-past-last row filled, and the pixels left unfilled at the
 *               end of each row; unchanged on failure.
 * @return true if the PPA filled the rows in done.
 */
static bool ppaFillRows(uint16_t* buffer, uint32_t stride, int width, int first, int last, uint16_t raw,
                        int (&done)[3])
{
    static ppa_client_handle_t client = nullptr;
    static bool disabled = false;
    const size_t lineSize = 128;
    const size_t rowBytes = (size_t)stride * sizeof(uint16_t);

    if (disabled || width <= 0 || (uint32_t)width > stride || first >= last)
        return false;

    // The row whose start is closest after a cache line leaves the shortest tail for the CPU.
    int start = first;
    size_t delta = lineSize;
    for (int row = first; row < last && row < first + 2; row++)
    {
        const size_t d = (size_t)((uintptr_t)(buffer + (size_t)row * stride) & (lineSize - 1));
        if (d < delta)
        {
            delta = d;
            start = row;
        }
    }
    int rows = last - start;
    while (rows > 0 && ((size_t)rows * rowBytes & (lineSize - 1)) != 0)
        rows--;
    const int tail = (int)(delta / sizeof(uint16_t));
    const int block = (width < (int)stride - tail) ? width : (int)stride - tail;
    if (rows < 64 || (delta & 1u) != 0u || block < width / 2)
        return false;

    if (client == nullptr)
    {
        ppa_client_config_t clientConfig = {};
        clientConfig.oper_type = PPA_OPERATION_FILL;
        if (ppa_register_client(&clientConfig, &client) != ESP_OK)
        {
            client = nullptr;
            disabled = true;
            return false;
        }
    }

    // The picture starts on the cache line before the first row, which also holds the end of the row
    // above: write it back first so the PPA cannot drop pixels the CPU has not flushed.
    uint8_t* const picture = reinterpret_cast<uint8_t*>(buffer + (size_t)start * stride) - delta;
    esp_cache_msync(picture, lineSize, ESP_CACHE_MSYNC_FLAG_DIR_C2M);

    ppa_fill_oper_config_t fill = {};
    fill.out.buffer = picture;
    fill.out.buffer_size = (size_t)rows * rowBytes;
    fill.out.pic_w = stride;
    fill.out.pic_h = rows;
    fill.out.block_offset_x = (uint32_t)tail;
    fill.out.block_offset_y = 0;
    fill.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
    fill.fill_block_w = block;
    fill.fill_block_h = rows;
    // The PPA reads the fill colour as ARGB8888 and converts it to the RGB565 output: widening each
    // channel of the raw value to 8 bits makes that conversion give back the same bits.
    color_pixel_argb8888_data_t argb = {};
    argb.r = (uint8_t)((raw >> 11) << 3);
    argb.g = (uint8_t)(((raw >> 5) & 0x3F) << 2);
    argb.b = (uint8_t)((raw & 0x1F) << 3);
    argb.a = 0xFF;
    fill.fill_argb_color = argb;
    fill.mode = PPA_TRANS_MODE_BLOCKING;
    const esp_err_t fillErr = ppa_do_fill(client, &fill);
    if (fillErr != ESP_OK)
    {
        disabled = true;
        return false;
    }

    done[0] = start;
    done[1] = start + rows;
    done[2] = width - block;
    return true;
}
#endif

/**
 * @brief Paints sky and map paper below the horizon, writing each pixel once.
 *
 * @details Each row is inverted to the ground, where it is a straight line; the run that falls
 *          inside the tile grid is paper and the rest is sky. On the P4 the PPA fills the paper of the
 *          rows it can reach first and the CPU then writes the sky around it.
 *
 * @param view     Mapping of the pass.
 * @param skyRaw   Sky colour in framebuffer byte order.
 * @param paperRaw Paper colour in framebuffer byte order.
 */
void Maps::draw3DVectorGround(const P3DView& view, uint16_t skyRaw, uint16_t paperRaw)
{
    const float edge = (float)(tilesGrid * mapTileSize);
    int ppaRows[3] = {0, 0, 0};
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    ppaFillRows(view.buffer, view.stride, view.width, view.horizonY + 1, view.height, paperRaw, ppaRows);
#endif

    for (int y = view.horizonY + 1; y < view.height; y++)
    {
        const bool paperDone = y >= ppaRows[0] && y < ppaRows[1];
        const float t = (float)(y - view.horizonY) / view.spanY;
        const float ahead = view.depth / t - view.depth;
        const float step = view.cosTilt / t;
        float first = 0.0f;
        float last = (float)view.width;

        auto clip = [&](float base, float delta)
        {
            if (delta == 0.0f)
            {
                if (base < 0.0f || base >= edge)
                    last = first;
                return;
            }
            const float a = -base / delta;
            const float b = (edge - base) / delta;
            first = fmaxf(first, fminf(a, b));
            last = fminf(last, fmaxf(a, b));
        };

        clip(view.gpsX + ahead * view.sinH - view.halfWidth * step * view.cosH, step * view.cosH);
        clip(view.gpsY - ahead * view.cosH - view.halfWidth * step * view.sinH, step * view.sinH);

        int start = view.width;
        int end = view.width;
        if (first < last)
        {
            start = (int)lroundf(first);
            end = (int)lroundf(last);
        }

        uint16_t* row = view.buffer + (uint32_t)y * view.stride;
        fillSpanRaw(row, start, skyRaw);
        if (!paperDone)
        {
            fillSpanRaw(row + start, end - start, paperRaw);
        }
        else if (ppaRows[2] > 0)
        {
            const int tailFrom = (start > view.width - ppaRows[2]) ? start : view.width - ppaRows[2];
            if (tailFrom < end)
                fillSpanRaw(row + tailFrom, end - tailFrom, paperRaw);
        }
        fillSpanRaw(row + end, view.width - end, skyRaw);
    }
}

/**
 * @brief Draws the pseudo-3D terrain from the geometry of the source.
 *
 * @details The decoded cells are reused while the grid origin and the zoom hold, and a new one is added alone. A tile
 *          the source lacks stays sky. Called under mapMutex.
 *
 * @param view Mapping of the pass.
 * @param tlX  Tile column of the grid origin.
 * @param tlY  Tile row of the grid origin.
 */
void Maps::draw3DVectorTerrain(const P3DView& view, int32_t tlX, int32_t tlY)
{
    const uint16_t skyRaw = 0x5DAE;
    const uint16_t skyColor = (uint16_t)((skyRaw >> 8) | (skyRaw << 8));
    uint32_t wanted = 0;
    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            const float left = (float)(gx * mapTileSize);
            const float top = (float)(gy * mapTileSize);
            if (ground3DVisible(view, left, top, left + mapTileSize, top + mapTileSize))
                wanted |= 1u << (gy * tilesGrid + gx);
        }
    }

    // Crossing into the next tile keeps the cells still in view: re-decoding them was most of the crossing.
    bool shifted = false;
    if (source->shiftsCells && decoded3DCells != 0 && zoomLevel == decoded3DZoom &&
        (tlX != decoded3DTlX || tlY != decoded3DTlY))
    {
        const int32_t dx = tlX - decoded3DTlX;
        const int32_t dy = tlY - decoded3DTlY;
        uint32_t keepCells = 0;
        for (int gy = 0; gy < tilesGrid; gy++)
        {
            for (int gx = 0; gx < tilesGrid; gx++)
            {
                const uint32_t bit = 1u << (gy * tilesGrid + gx);
                const int32_t oldX = gx + dx;
                const int32_t oldY = gy + dy;
                if ((wanted & bit) == 0 || oldX < 0 || oldY < 0 || oldX >= tilesGrid || oldY >= tilesGrid)
                    continue;
                if (decoded3DCells & (1u << (oldY * tilesGrid + oldX)))
                    keepCells |= bit;
            }
        }
        if (keepCells != 0)
        {
            source->shiftCells(dx, dy, keepCells);
            shifted = true;
            decoded3DCells = keepCells;
            decoded3DTlX = tlX;
            decoded3DTlY = tlY;
        }
    }

    const bool sameGrid = decoded3DCells != 0 && tlX == decoded3DTlX && tlY == decoded3DTlY &&
                          zoomLevel == decoded3DZoom;
    const bool reuse = sameGrid && (wanted & ~decoded3DCells) == 0;
    // A cell turning into view adds only itself: re-decoding the grid costs a decode per cell.
    const bool append = sameGrid && !reuse;
    const uint32_t decodeCells = append ? (wanted & ~decoded3DCells) : wanted;

    if (!reuse && !append)
        clearFeatures();

    const int16_t side = (int16_t)(mapTileSize * 16);
    const int16_t square[8] = {0, 0, side, 0, side, side, 0, side};
    uint32_t missingBits = 0;
    const uint32_t baseCells = decoded3DCells;
    const size_t poolBefore = featurePool.size();

    // The cells already decoded are held before a new one is read, and on reuse the cells in view.
    source->holdCells(tlX, tlY, zoomLevel, append ? baseCells : (reuse ? decodeCells : 0));

    auto markCellRanges = [&](int cell, bool atEnd)
    {
        for (int i = 0; i < 16; i++)
        {
            const uint16_t layerSize = (uint16_t)layers[i].size();
            const uint16_t casingSize = (uint16_t)layersCasing[i].size();
            if (atEnd)
            {
                p3dLayerRange[cell][i].end = layerSize;
                p3dCasingRange[cell][i].end = casingSize;
            }
            else
            {
                p3dLayerRange[cell][i].begin = layerSize;
                p3dCasingRange[cell][i].begin = casingSize;
            }
        }
    };

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            const uint32_t bit = 1u << (gy * tilesGrid + gx);
            if (reuse || (decodeCells & bit) == 0)
                continue;

            const int16_t originX = (int16_t)(gx * mapTileSize);
            const int16_t originY = (int16_t)(gy * mapTileSize);
            size_t dataSize = 0;
            const uint8_t* data = source->readTile((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), zoomLevel, dataSize);
            if (data == nullptr)
            {
                missingBits |= bit;
                continue;
            }
            markCellRanges(gy * tilesGrid + gx, false);
            source->decodeTile(data, dataSize, originX, originY, zoomLevel, tileWidth, tileHeight);
            markCellRanges(gy * tilesGrid + gx, true);
        }
    }

    if (shifted || featurePool.size() != poolBefore)
        sort3DLabels();

    if (!reuse)
    {
        // A missing tile is retried alone on the next frame. The cells already decoded were pinned before
        // the loop, so no eviction inside it dropped them.
        decoded3DCells = (baseCells | decodeCells) & ~missingBits;
        decoded3DTlX = tlX;
        decoded3DTlY = tlY;
        decoded3DZoom = zoomLevel;
    }

    // A tile-sized rectangle on layer 0 is the ground colour: painting it over the paper would write
    // the whole ground twice, so the ground takes its colour and the rectangle is skipped.
    auto isGroundRect = [](const FeatureRef& f)
    {
        return f.geomType == VectorGeomType::Polygon && f.coordCount >= 4 && f.coordCount <= 5 && f.x1 <= 1 &&
               f.y1 <= 1 && f.x2 >= 254 && f.y2 >= 254;
    };
    uint32_t rectCount = 0;
    bool rectSameColor = true;
    uint16_t rectColor = 0;
    for (uint16_t idx : layers[0])
    {
        const FeatureRef& f = featurePool[idx];
        if (!isGroundRect(f))
            continue;
        if (rectCount == 0)
            rectColor = f.color;
        else if (f.color != rectColor)
            rectSameColor = false;
        rectCount++;
    }
    // The rectangles come from every decoded tile, which on reuse or append are more than the ones wanted now.
    const bool groundFromRect = rectCount > 0 && rectSameColor &&
                                rectCount == (uint32_t)__builtin_popcount(decoded3DCells);
    const uint16_t groundColor = groundFromRect ? rectColor : mapBackgroundColor;

    draw3DVectorGround(view, skyRaw, (uint16_t)((groundColor >> 8) | (groundColor << 8)));
    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            if ((missingBits & (1u << (gy * tilesGrid + gx))) == 0)
                continue;
            const uint32_t used = project3DRing(view, square, 4, (int16_t)(gx * mapTileSize),
                                                (int16_t)(gy * mapTileSize), 0);
            if (used != UINT32_MAX && used >= 3)
                fillPolygonGeneral(mapSprite, projBuf32X.data(), projBuf32Y.data(), (int)used, skyColor,
                                   1, nullptr, 0, view.width, view.clipTop, view.height);
        }
    }

    auto visible = [&](const FeatureRef& ref)
    {
        return ground3DVisible(view, ref.tileOffsetX + ref.x1, ref.tileOffsetY + ref.y1,
                               ref.tileOffsetX + ref.x2, ref.tileOffsetY + ref.y2);
    };

    auto drawLayerFeature = [&](uint16_t idx, int layer)
    {
        const FeatureRef& feat = featurePool[idx];
        if (groundFromRect && layer == 0 && isGroundRect(feat))
            return;
        if (!visible(feat))
            return;
        if (feat.geomType == VectorGeomType::Polygon)
            draw3DVectorPolygon(view, feat);
        else if (feat.geomType == VectorGeomType::LineString)
            draw3DVectorLine(view, feat, feat.casing);
        else if (feat.geomType == VectorGeomType::Point)
            draw3DVectorPoint(view, feat);
    };
    auto drawCasingFeature = [&](uint16_t idx)
    {
        const FeatureRef& feat = featurePool[idx];
        if (visible(feat))
            draw3DVectorLine(view, feat, false);
    };

    // Cells that stay put are kept decoded while the grid holds, so only the cells in view are walked: a feature
    // lies inside its cell, and a cell out of view has no feature in view. Cells that move lose their ranges.
    const uint32_t drawCells = wanted & decoded3DCells;
    const int cellCount = tilesGrid * tilesGrid;
    for (int i = 0; i < 16; i++)
    {
        if (source->shiftsCells)
        {
            for (uint16_t idx : layers[i])
                drawLayerFeature(idx, i);
            for (uint16_t idx : layersCasing[i])
                drawCasingFeature(idx);
            continue;
        }
        for (int cell = 0; cell < cellCount; cell++)
        {
            if ((drawCells & (1u << cell)) == 0)
                continue;
            for (uint16_t k = p3dLayerRange[cell][i].begin; k < p3dLayerRange[cell][i].end; k++)
                drawLayerFeature(layers[i][k], i);
        }
        for (int cell = 0; cell < cellCount; cell++)
        {
            if ((drawCells & (1u << cell)) == 0)
                continue;
            for (uint16_t k = p3dCasingRange[cell][i].begin; k < p3dCasingRange[cell][i].end; k++)
                drawCasingFeature(layersCasing[i][k]);
        }
    }
}

/**
 * @brief Enqueues all tiles of the viewport grid into pendingTiles.
 *
 * @details A 3x3 grid goes corners first and centre last, so the render task, which takes the last one queued,
 *          paints the centre first. A larger grid goes row by row.
 *
 * @param centerTileIdxX Global X index of the centre tile.
 * @param centerTileIdxY Global Y index of the centre tile.
 */
void Maps::enqueueTileGrid(uint32_t centerTileIdxX, uint32_t centerTileIdxY)
{
    const int8_t gridOffset = tilesGrid / 2;
    auto queueTile = [&](int gx, int gy)
    {
        // The first pass of a source with 3D takes the whole grid.
        if ((!source->has3D || sourceOpen) && !tileInWindow(gx, gy))
            return;
        pendingTiles.push_back({(uint32_t)(centerTileIdxX - gridOffset + gx),
                                (uint32_t)(centerTileIdxY - gridOffset + gy)});
    };
    if (tilesGrid == 3)
    {
        for (int i = 0; i < 9; i++)
            queueTile(GRID_SPIRAL_ORDER[i][0], GRID_SPIRAL_ORDER[i][1]);
    }
    else
    {
        for (int dy = 0; dy < tilesGrid; dy++)
            for (int dx = 0; dx < tilesGrid; dx++)
                queueTile(dx, dy);
    }
    pendingTilesNotEmpty = true;
}
