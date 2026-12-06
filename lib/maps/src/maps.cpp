/**
 * @file maps.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  Maps draw class
 * @version 0.3.3
 * @date 2026-11
 */

#include "maps.hpp"
#include "pmtilesReader.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <cmath>
#include <climits>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>
#include "tasks.hpp"
#include "mainScr.hpp"
#include "navContext.hpp"

#if defined(CONFIG_IDF_TARGET_ESP32P4)
static inline uint32_t rgb565ToArgb8888(uint16_t c)
{
    uint8_t r = ((c >> 11) & 0x1F) * 255 / 31;
    uint8_t g = ((c >> 5) & 0x3F) * 255 / 63;
    uint8_t b = (c & 0x1F) * 255 / 31;
    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static inline uint32_t spriteColorToArgb8888(uint16_t c)
{
    return rgb565ToArgb8888((uint16_t)((c >> 8) | (c << 8)));
}
#endif
#include "../../images/src/waypoint.h"

#ifdef ENABLE_COMPASS
    extern Compass compass;
#endif
extern Gps gps;
extern Storage storage;
static const char* TAG = "MAPS";

// V4 A/B: 1 = 32-bit span stores, 0 = historical 16-bit loop.
// Build the baseline with -DMAPS_FILL_POLY_WRITE32=0.
#ifndef MAPS_FILL_POLY_WRITE32
#define MAPS_FILL_POLY_WRITE32 1
#endif

static uint32_t passCounter = 0;
static uint32_t polyUs = 0;
static uint32_t fillUs = 0;
static uint32_t lineUs = 0;
static uint32_t pointUs = 0;
static uint32_t textUs = 0;
static uint32_t trackUs = 0;
static uint32_t polyCount = 0;
static uint32_t lineCount = 0;
static uint32_t totalUs = 0;
static uint32_t decUs = 0;
static uint32_t tpaintUs = 0;
static uint32_t slotsPainted = 0;
static uint32_t slotsReused = 0;
static uint32_t scrUs = 0;
static uint32_t bkgUs = 0;
static uint32_t tilesRendered = 0;

static uint16_t mapFillColor = mapBackgroundColor;

static uint32_t wrUs = 0;
static uint32_t rstUs = 0;
static uint32_t yldUs = 0;
static uint32_t srmUs = 0;
static uint32_t atomicMaxUs = 0;
static uint32_t yldCount = 0;
static uint32_t yieldProbeCount = 0;
static uint32_t yieldProbeResident = 0;
static uint32_t yieldProbeDelayUs = 0;
static uint32_t yieldProbeWaitUs = 0;
static uint32_t lineProbeUs = 0;
static uint32_t lineProbePx = 0;
static int64_t atomicMarkUs = 0;
static uint32_t fillPx = 0;
static uint32_t fillPxByLayer[16] = {};
static uint32_t fillUsByLayer[16] = {};
static uint32_t polyUsByLayer[16] = {};
static uint32_t polyCntByLayer[16] = {};
static bool passAggressive = false;
static uint32_t linePx = 0;
static uint32_t trkPx = 0;
static uint32_t p3dLabels = 0;
static uint32_t p3dPieces = 0;

static uint32_t cacheHits = 0;
static uint32_t cacheMisses = 0;
static uint32_t cacheLoads = 0;
static uint32_t cacheEvictions = 0;
static uint32_t featureTileMax = 0;
static uint32_t casingTileMax = 0;
static uint32_t textTileMax = 0;
static uint32_t layerTileMax[16] = {};
static uint32_t guiFrames = 0;
static uint32_t guiTiles = 0;
static uint32_t guiFrameUs = 0;
static uint32_t guiFillUs = 0;
static volatile bool guiFrameActive = false;
static uint32_t mvtReadUs = 0;
static uint32_t mvtInflateUs = 0;
static uint32_t mvtDecodeUs = 0;
static uint32_t mvtPaintUs = 0;
static uint32_t mvtTiles = 0;

/**
 * @brief Temporary probe: one vector line, with its time and its pixels.
 */
struct LineProbe
{
    int64_t markUs;
    uint32_t pxBefore;

    LineProbe() : markUs(esp_timer_get_time()), pxBefore(linePx) {}

    ~LineProbe()
    {
        lineProbeUs += (uint32_t)(esp_timer_get_time() - markUs);
        lineProbePx += linePx - pxBefore;
    }
};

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

static uint32_t ppaTiles = 0;
static uint32_t ppaUs = 0;
static uint32_t polyDecUs = 0;
static uint32_t rstFreeUs = 0;
static uint32_t rstOpenUs = 0;
static uint32_t decLoadUs = 0;
static uint32_t decDecUs = 0;
static uint32_t decLoadMaxUs = 0;
static uint32_t yldDelayUs = 0;
static uint32_t yldWaitUs = 0;
static uint32_t yldContend = 0;
static char yldRival[16] = "none";
static const int64_t YLD_CONTENTION_US = 3000;

enum class HoldPhase : uint8_t
{
    Rst = 0,
    Scr,
    Lbl,
    Tile,
    Srm,
    Bkg,
    Paint,
    Trk,
    Tail,
    Count
};

static const char* const holdPhaseName[static_cast<uint8_t>(HoldPhase::Count)] =
{
    "rst", "scr", "lbl", "tile", "srm", "bkg", "paint", "trk", "tail"
};
static uint32_t holdMaxUs = 0;
static int64_t holdPhaseStartUs = 0;
static uint32_t holdUsByPhase[static_cast<uint8_t>(HoldPhase::Count)] = {};
static uint8_t holdPhase = static_cast<uint8_t>(HoldPhase::Rst);
static uint8_t holdMaxPhase = static_cast<uint8_t>(HoldPhase::Rst);

static uint8_t mvtSliverLogs = 0;

static uint8_t* tilePoolBuf = nullptr;
static uint8_t tilePoolSlots = 0;
static constexpr uint8_t TILE_POOL_MAX_SLOTS = Maps::MAX_TILES_GRID * Maps::MAX_TILES_GRID;
static uint64_t tilePoolKey[TILE_POOL_MAX_SLOTS] = {};
static uint32_t tilePoolUse[TILE_POOL_MAX_SLOTS] = {};
static bool tilePoolMissing[TILE_POOL_MAX_SLOTS] = {};
static uint32_t tilePoolClock = 0;

static const uint8_t* p3dCellPtr[TILE_POOL_MAX_SLOTS] = {};
static int8_t p3dCellSlot[TILE_POOL_MAX_SLOTS] = {};
static uint64_t p3dCellKey[TILE_POOL_MAX_SLOTS] = {};
static const uint8_t* p3dCellBuf = nullptr;
static int32_t p3dCellOriginX = 0;
static int32_t p3dCellOriginY = 0;
static uint8_t p3dCellZoom = 0;
static bool p3dCellGap = false;
static bool p3dCellValid = false;

static inline uint64_t tilePoolKeyOf(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    return (uint64_t(zoom + 1) << 58) | (uint64_t(tileX & 0x1FFFFFFF) << 29) | uint64_t(tileY & 0x1FFFFFFF);
}

static inline void resetPassCounters()
{
    totalUs = 0;
    polyUs = 0;
    fillUs = 0;
    lineUs = 0;
    pointUs = 0;
    textUs = 0;
    trackUs = 0;
    polyCount = 0;
    lineCount = 0;
    decUs = 0;
    tpaintUs = 0;
    slotsPainted = 0;
    slotsReused = 0;
    scrUs = 0;
    bkgUs = 0;
    tilesRendered = 0;
    wrUs = 0;
    rstUs = 0;
    yldUs = 0;
    srmUs = 0;
    atomicMaxUs = 0;
    yldCount = 0;
    fillPx = 0;
    for (uint8_t i = 0; i < 16; i++)
    {
        fillPxByLayer[i] = 0;
        fillUsByLayer[i] = 0;
        polyUsByLayer[i] = 0;
        polyCntByLayer[i] = 0;
    }
    passAggressive = false;
    linePx = 0;
    trkPx = 0;
    ppaTiles = 0;
    ppaUs = 0;
    polyDecUs = 0;
    rstFreeUs = 0;
    rstOpenUs = 0;
    decLoadUs = 0;
    decDecUs = 0;
    decLoadMaxUs = 0;
    yldDelayUs = 0;
    yldWaitUs = 0;
    yldContend = 0;
    snprintf(yldRival, sizeof(yldRival), "none");
    holdMaxUs = 0;
    holdMaxPhase = static_cast<uint8_t>(HoldPhase::Rst);
    for (uint8_t i = 0; i < static_cast<uint8_t>(HoldPhase::Count); i++)
        holdUsByPhase[i] = 0;
    mvtSliverLogs = 0;
}

static const uint16_t PREFETCH_MIN_SPEED_KMH = 5;
#if defined(CONFIG_IDF_TARGET_ESP32P4)
static const uint8_t PREFETCH_PIN_FRAMES = 4;
static const uint8_t PREFETCH_MAX_LOAD_PER_PASS = 4;
static const float PREFETCH_DIR_AXIS_RATIO = 2.41421f;
#endif
static const float PREFETCH_MIN_DRAG_VELOCITY = 0.5f;
static const size_t CACHE_BUFFER_CLASSES[] = { 4096, 8192, 16384, 32768, 65536, 131072 };

/**
 * @brief Rounds a tile size up to the cache buffer class it is served by.
 *
 * @details A freed buffer keeps its capacity, so rounding every one to a class lets it serve
 *          the next tile of its size instead of clearing the cache on a size mismatch.
 *
 * @param neededSize Bytes the tile needs.
 * @return Class capacity in bytes, or neededSize when it exceeds the largest class.
 */
static size_t cacheBufferClass(size_t neededSize)
{
    for (uint8_t i = 0; i < sizeof(CACHE_BUFFER_CLASSES) / sizeof(CACHE_BUFFER_CLASSES[0]); i++)
    {
        if (neededSize <= CACHE_BUFFER_CLASSES[i])
            return CACHE_BUFFER_CLASSES[i];
    }

    return neededSize;
}
#if defined(EXTRA_LARGE_SCREEN)
static const float INERTIA_LOD_MIN_VELOCITY = 0.5f;
#endif

static bool aggressiveLod = false;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
static TaskHandle_t srmWaiterHandle = nullptr;

/**
 * @brief PPA SRM completion callback (ISR context).
 *
 *        Clears the in-flight flag so the render task knows the copy has finished,
 *        and wakes that task so it stops polling for it.
 */
static bool ppaSrmDoneCb(ppa_client_handle_t, ppa_event_data_t*, void* user_data)
{
    if (user_data)
        *(volatile bool*)user_data = false;
    BaseType_t woken = pdFALSE;
    if (srmWaiterHandle)
        vTaskNotifyGiveFromISR(srmWaiterHandle, &woken);
    return woken == pdTRUE;
}
#endif

/**
 * @brief Map Class constructor
 */
Maps::Maps() : vectorZoom(0),
               vectorNeedsRender(true),
               mapTlX(-1),
               mapTlY(-1),
               lastRenderedHeading(0xFFFF),
               lastRenderedArrowPos({-32768, -32768}),
               lastRenderedDisplayOffsetX(-32768),
               lastRenderedDisplayOffsetY(-32768),
               mapTilt(60.0f),
               focalLength(300.0f){
    static_assert(Maps::MAX_FEATURE_POOL_SIZE <= 65535U,
        "featurePool index stored as uint16_t — pool size must not exceed 65535");
    }

/**
 * @brief Allocate the PSRAM pools of the vector engine.
 *
 * @details Called from initMap() only in vector mode, so the PNG backend does not keep the
 *          engine's memory reserved. It runs before initResources() starts the render task.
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

    ringEndsCache.reserve(MAX_POLYGON_POINTS);
    placedLabelsCache.reserve(MAX_PLACED_LABELS);
    vectorCache.reserve(NAV_DATA_CACHE_SIZE);
    bufferFreeList.reserve(NAV_DATA_CACHE_SIZE);
}

/**
 * @brief Allocate the sync primitives, the PPA clients and start the render task.
 *
 * @details Split out of the constructor so it runs from setup(), when PSRAM and
 *          the FreeRTOS scheduler are available.
 */
void Maps::initResources()
{
    mapMutex = xSemaphoreCreateRecursiveMutex();
    mapEventGroup = xEventGroupCreate();
    xEventGroupSetBits(mapEventGroup, MAP_EVENT_FREE);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (ppaFillClient == nullptr)
    {
        ppa_client_config_t cfg = {};
        cfg.oper_type = PPA_OPERATION_FILL;
        cfg.max_pending_trans_num = 1;
        ppa_register_client(&cfg, &ppaFillClient);
    }
    if (ppaBlendClient == nullptr)
    {
        ppa_client_config_t cfg = {};
        cfg.oper_type = PPA_OPERATION_BLEND;
        cfg.max_pending_trans_num = 1;
        ppa_register_client(&cfg, &ppaBlendClient);
    }
    if (ppaSrmClient == nullptr)
    {
        ppa_client_config_t cfg = {};
        cfg.oper_type = PPA_OPERATION_SRM;
        cfg.max_pending_trans_num = 1;
        ppa_register_client(&cfg, &ppaSrmClient);
    }
    if (ppaSrmClient != nullptr)
    {
        ppa_event_callbacks_t cbs = {};
        cbs.on_trans_done = ppaSrmDoneCb;
        ppa_client_register_event_callbacks(ppaSrmClient, &cbs);
    }
#endif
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
    snprintf(data.file, sizeof(data.file), mapRenderFolder, zoomLevel, data.tilex, data.tiley);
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
 * @brief Check if coordinates are in map bounds
 * 
 * @param lat Latitude
 * @param lon Longitude
 * @param bound Tile boundaries
 * @return true if coordinates are in map bounds otherwise false
 */
bool Maps::isCoordInBounds(float lat, float lon, tileBounds bound)
{
    if (lat < bound.lat_min)
        return false;
    if (lat > bound.lat_max)
        return false;
    if (lon < bound.lon_min)
        return false;
    if (lon > bound.lon_max)
        return false;
    return true;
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
        if (tileDx < 0)
            tileDx = 0;
        else if (tileDx >= (int32_t)tilesGrid)
            tileDx = (int32_t)tilesGrid - 1;
        if (tileDy < 0)
            tileDy = 0;
        else if (tileDy >= (int32_t)tilesGrid)
            tileDy = (int32_t)tilesGrid - 1;
    }

    pos.posX = (int16_t)(tileDx * mapTileSize + pos.posX);
    pos.posY = (int16_t)(tileDy * mapTileSize + pos.posY);
    return pos;
}

/**
 * @brief Convert coordinates to map pixels
 * 
 * @param lat Latitude
 * @param lon Longitude
 * @param bound Tile boundaries
 * @param pixelX X pixel
 * @param pixelY Y pixel
 */
void Maps::coords2map(float lat, float lon, const tileBounds& bound, uint16_t *pixelX, uint16_t *pixelY)
{
    float lon_ratio = (lon - bound.lon_min) / (bound.lon_max - bound.lon_min);
    float lat_ratio = (bound.lat_max - lat) / (bound.lat_max - bound.lat_min);
    *pixelX = (uint16_t)(lon_ratio * Maps::tileWidth);
    *pixelY = (uint16_t)(lat_ratio * Maps::tileHeight);
}

/**
 * @brief Allocates the grid canvas the canvas backends render into.
 *
 * @details Only PMTiles samples a grid canvas: the vector map, in 2D and in pseudo-3D, and the raster
 *          backend compose the viewport from their 256x256 tile pool instead and never
 *          allocate one. On ESP32-P4 the two aligned PSRAM buffers exist so the incremental
 *          scroll can be done as an out-of-place PPA SRM copy followed by a buffer swap (see
 *          scrollVectorSprite). The font is applied again when the canvas appears after the
 *          map font was loaded, which is the fallback from the native pack to MVT.
 */
void Maps::createMapCanvas()
{
    if (Maps::mapTempSprite.getBuffer() != nullptr)
        return;

    ESP_LOGI(TAG, "CANVAS %ux%u pmtiles %d map3D %d psram %u",
             (unsigned)Maps::tileWidth,
             (unsigned)Maps::tileHeight,
             (int)mapSet.pmtilesMap,
             (int)mapSet.map3D,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    Maps::mapTempSprite.createSprite(Maps::tileWidth, Maps::tileHeight);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    {
        const size_t bufSize = Maps::tileWidth * Maps::tileHeight * 2;
        uint8_t* bufA = static_cast<uint8_t*>(heap_caps_aligned_alloc(128, bufSize, MALLOC_CAP_SPIRAM));
        if (bufA)
        {
            Maps::mapTempSprite.setBuffer(bufA, Maps::tileWidth, Maps::tileHeight);
            if (Maps::mapTempBufs[0] && Maps::mapTempBufs[0] != bufA)
                heap_caps_free(Maps::mapTempBufs[0]);
            Maps::mapTempBufs[0] = bufA;
            uint8_t* bufB = static_cast<uint8_t*>(heap_caps_aligned_alloc(128, bufSize, MALLOC_CAP_SPIRAM));
            if (Maps::mapTempBufs[1] && Maps::mapTempBufs[1] != bufB)
                heap_caps_free(Maps::mapTempBufs[1]);
            Maps::mapTempBufs[1] = bufB;
            if (bufB)
            {
                Maps::mapTempSprite.setBuffer(bufB, Maps::tileWidth, Maps::tileHeight);
                Maps::mapTempSprite.fillSprite(mapBackgroundColor);
                Maps::mapTempSprite.setBuffer(bufA, Maps::tileWidth, Maps::tileHeight);
            }
            Maps::mapTempSprite.fillSprite(mapBackgroundColor);
        }
    }
    Maps::mapDisplayBuf = static_cast<uint8_t*>(Maps::mapTempSprite.getBuffer());
#endif
    Maps::mapTempSprite.setBaseColor(mapBackgroundColor);
    if (Maps::fontData != nullptr)
        Maps::mapTempSprite.loadFont(Maps::fontData);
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

    if (mapSet.vectorMap)
        Maps::reserveVectorPools();
    initResources();
    Maps::mapScrHeight = mapHeight;
    Maps::mapScrWidth = mapWidth;
    constexpr float referenceHeight = 480.0f - statusBarHeight;
    Maps::focalLength = 300.0f * (static_cast<float>(mapHeight) / referenceHeight);
    Maps::tiltCos = cosf(Maps::mapTilt * (static_cast<float>(M_PI) / 180.0f));
    if (Maps::canvasBackendSelected())
        Maps::createMapCanvas();
    Maps::mapSprite.createSprite(mapWidth, mapHeight);
    Maps::mapBuffer = Maps::mapSprite.getBuffer();
    Maps::skyPainted = false;
    Maps::oldMapTile = {};
    Maps::currentMapTile = {};
    Maps::navArrowPosition = {0, 0};
    Maps::totalBounds = {90.0f, -90.0f, 180.0f, -180.0f};
}

/**
 * @brief Load the VLW map font once into PSRAM to avoid per-glyph file access
 */
void Maps::loadMapFont()
{
    if (Maps::fontData)
    {
        return;
    }
    FILE* fontFile = std::fopen("/spiffs/font/font.vlw", "rb");
    if (!fontFile)
    {
        return;
    }
    std::fseek(fontFile, 0, SEEK_END);
    long fileSize = std::ftell(fontFile);
    std::fseek(fontFile, 0, SEEK_SET);
    uint8_t* buffer = nullptr;
    if (fileSize > 0)
    {
        buffer = static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(fileSize), MALLOC_CAP_SPIRAM));
    }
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
    if (Maps::mapTempSprite.getBuffer() != nullptr)
        Maps::mapTempSprite.loadFont(Maps::fontData);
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
 * @brief Delete map sprites
 */
void Maps::deleteMapScrSprites()
{
    VectMapReader::closePack();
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
 * @details Built from the tile bounds of the two opposite grid corners, the same way the
 *          non-vector path derives its overall bounds. Kept in geographic space on purpose: the
 *          pixel space of latLonToPixel() is an int16_t, so a point far from the grid origin wraps
 *          and cannot be used to reject work.
 *
 * @param[out] bounds Geographic bounds of the grid.
 * @return True when the bounds are usable, false when the grid is not set up yet.
 */
bool Maps::trackViewBounds(tileBounds& bounds)
{
    if (tilesGrid < 1)
        return false;
    const tileBounds firstBounds = getTileBounds((uint32_t)mapTlX, (uint32_t)mapTlY, vectorZoom);
    const tileBounds lastBounds = getTileBounds((uint32_t)(mapTlX + tilesGrid - 1),
                                                (uint32_t)(mapTlY + tilesGrid - 1),
                                                vectorZoom);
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

    int index = (int)zoomLevel - 12;
    if (index < 0)
        index = 0;
    if (index > 5)
        index = 5;

    return widths[index];
}

/**
 * @brief Walks the track segments the 2D and the pseudo-3D passes share.
 *
 * @details Culls index segments by geographic bounds —the pixel space of latLonToPixel() wraps
 *          far from the origin, and without an index the whole track is one segment— and hands
 *          each pair of consecutive points to the caller, which only differs in how it maps and
 *          emits it.
 *
 * @param begin   Opens the ribbon.
 * @param end     Closes the ribbon at every break.
 * @param segment Receives one pair of consecutive points, in pixel space.
 */
template <typename BeginFn, typename EndFn, typename SegmentFn>
void Maps::forEachTrackSegment(BeginFn begin, EndFn end, SegmentFn segment)
{
    if (navCtx.trackData.size() < 2)
        return;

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
        latLonToPixel(navCtx.trackData[firstIdx].lat, navCtx.trackData[firstIdx].lon, prevX, prevY);
        const int endIdx = seg.endIdx < lastIdx ? seg.endIdx : lastIdx;
        for (int i = firstIdx + 1; i <= endIdx; i++)
        {
            int16_t curX = 0;
            int16_t curY = 0;
            latLonToPixel(navCtx.trackData[i].lat, navCtx.trackData[i].lon, curX, curY);
            segment(prevX, prevY, curX, curY);
            prevX = curX;
            prevY = curY;
        }
    }

    end();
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
            if ((x0 >= 0 && x0 < trackW && y0 >= 0 && y0 < trackH) ||
                (x1 >= 0 && x1 < trackW && y1 >= 0 && y1 < trackH))
            {
                ribbonAdd((float)x0, (float)y0, trackHalf);
                ribbonAdd((float)x1, (float)y1, trackHalf);
            }
            else
                ribbonEnd();
        });

    const uint32_t trackPxDelta = linePx - linePxStart;
    trkPx += trackPxDelta;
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
    map.pushImage(vx - 8, vy - 8, 16, 16, (uint16_t *)waypoint, TFT_BLACK);
}

/**
 * @brief Request track redraw
 */
void Maps::redrawTrack()
{
    vectorNeedsRender = true;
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
    const double scale = (double)mapTileSize * (double)(1u << zoomLevel);
    double worldX = (double)currentMapTile.tilex * (double)mapTileSize + (double)relX;
    double worldY = (double)currentMapTile.tiley * (double)mapTileSize + (double)relY;
    if (worldX < 0.0)
        worldX = 0.0;
    if (worldY < 0.0)
        worldY = 0.0;
    if (worldX > scale - 1.0)
        worldX = scale - 1.0;
    if (worldY > scale - 1.0)
        worldY = scale - 1.0;

    lon = (float)(worldX / scale * 360.0 - 180.0);
    const double tileYf = worldY / (double)mapTileSize;
    const double n = M_PI * (1.0 - 2.0 * tileYf / (double)(1u << zoomLevel));
    lat = (float)(180.0 / M_PI * atan(sinh(n)));
}

/**
 * @brief Keep a geographic point on the screen center after a zoom change.
 *
 * @details Chooses the center tile that contains the point and the pixel offset that puts
 *          it on the screen center. One tile step pulls an offset that would crop outside
 *          the sprite back into the scroll margin. lat/lon are then the northwest corner of
 *          that tile so later grid rebuilds keep the same center index.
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

    if (offX > limitX)
        offX = limitX;
    if (offX < -limitX)
        offX = -limitX;
    if (offY > limitY)
        offY = limitY;
    if (offY < -limitY)
        offY = -limitY;

    currentMapTile.tilex = (uint32_t)tileX;
    currentMapTile.tiley = (uint32_t)tileY;
    currentMapTile.lon = tilex2lon(currentMapTile.tilex, zoomLevel);
    currentMapTile.lat = tiley2lat(currentMapTile.tiley, zoomLevel);
    offsetX = displayOffsetX = (int16_t)offX;
    offsetY = displayOffsetY = (int16_t)offY;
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

    if (mapSet.vectorMap)
    {
        if (isNavTiled())
        {
            vectorPending = false;
            vectorSteps.clear();
            vectorDeferred = false;
        }

        const uint32_t centerTileIdxX = lon2tilex(baseLon, zoom);
        const uint32_t centerTileIdxY = lat2tiley(baseLat, zoom);
        const int8_t gridOffset = tilesGrid / 2;
        const int32_t currentTlX = (int32_t)centerTileIdxX - gridOffset;
        const int32_t currentTlY = (int32_t)centerTileIdxY - gridOffset;
        bool zoomChanged = (zoom != vectorZoom);
        bool tileChanged = (currentTlX != (int32_t)mapTlX || currentTlY != (int32_t)mapTlY);

        if (zoomChanged)
            vectorNeedsRender = true;

        if (vectorDeferred && !zoomChanged && !vectorNeedsRender)
            return;
        if (vectorPending && !zoomChanged)
            return;

        if (!zoomChanged && !tileChanged && !vectorNeedsRender &&
            pendingTiles.empty() && vectorSteps.empty())
            return;

        if (pendingTiles.size() > (tilesGrid * tilesGrid))
            return;

        if (renderVectorViewport(baseLat, baseLon, zoom))
        {
            Maps::isMapFound = true;
            vectorZoom = zoom;
            vectorNeedsRender = false;
            latLonToPixel(destLat, destLon, (int16_t&)wptPosX, (int16_t&)wptPosY);
        }
        Maps::redrawMap = true;
        return;
    }

    const uint32_t centerTileIdxX = lon2tilex(baseLon, zoom);
    const uint32_t centerTileIdxY = lat2tiley(baseLat, zoom);

    if (centerTileIdxX != Maps::oldMapTile.tilex || centerTileIdxY != Maps::oldMapTile.tiley || zoom != Maps::oldMapTile.zoom)
    {
        Maps::oldMapTile.tilex = centerTileIdxX;
        Maps::oldMapTile.tiley = centerTileIdxY;
        Maps::oldMapTile.zoom = zoom;
        const int8_t gridOffset = tilesGrid / 2;
        const int32_t tlX = (int32_t)centerTileIdxX - gridOffset;
        const int32_t tlY = (int32_t)centerTileIdxY - gridOffset;
        mapTlX = (float)tlX;
        mapTlY = (float)tlY;
        vectorZoom = zoom;
        Maps::isMapFound = true;
        Maps::redrawMap = true;
        if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) == pdTRUE)
        {
            pendingTiles.clear();
            vectorSteps.clear();
            pendingTilesNotEmpty = false;
            enqueueTileGrid(centerTileIdxX, centerTileIdxY, TILE_PNG);
            xSemaphoreGiveRecursive(mapMutex);
        }
    }
}

/**
 * @brief Request an asynchronous map regeneration.
 *
 * @details Non-blocking alternative to generateMap() for the GUI thread: the
 *          request is consumed by the render task under its own mutex hold,
 *          so the GUI never blocks on mapMutex during a full grid reset and
 *          the request is never dropped by a mutex timeout.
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
 * @details Renders full PNG/vector grids and consumes queued vector border steps without rebuilding
 *          the complete grid for each coalesced axial crossing. Also consumes generate requests
 *          and, on ESP32-S3, the map composition (composeMap) when the view changed without new
 *          tiles, gated by the MAP_EVENT_FREE handshake so the GUI can display the previous frame
 *          first.
 *
 * @param pvParameters Pointer to the Maps instance passed to the FreeRTOS task.
 */
void Maps::mapRenderTask(void* pvParameters)
{
    Maps* instance = static_cast<Maps*>(pvParameters);
    uint8_t lastZoom = 0;

    while (1)
    {
        if (!instance->pendingTiles.empty() || !instance->vectorSteps.empty() || instance->mapGeneratePending || instance->mapComposePending)
        {
            if (xSemaphoreTakeRecursive(instance->mapMutex, pdMS_TO_TICKS(200)) == pdTRUE)
            {
                if (instance->canvasBackendSelected() && instance->mapTempSprite.getBuffer() == nullptr)
                {
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    vTaskDelay(pdMS_TO_TICKS(100));
                    continue;
                }
                if (instance->mapGeneratePending)
                {
                    instance->mapGeneratePending = false;
                    instance->generateMap(instance->mapGenerateZoom);
                }
                if (instance->pendingTiles.empty() && !instance->vectorSteps.empty())
                {
                    std::vector<PendingTile> nextTiles;
                    const int8_t nextDirX = instance->vectorSteps.front().dirX;
                    const int8_t nextDirY = instance->vectorSteps.front().dirY;
                    nextTiles.swap(instance->vectorSteps.front().tiles);
                    instance->vectorSteps.erase(instance->vectorSteps.begin());
                    instance->pendingTiles.swap(nextTiles);
                    instance->vectorDirX = nextDirX;
                    instance->vectorDirY = nextDirY;
                    instance->vectorPending = true;
                    instance->pendingTilesNotEmpty = true;
                }
                bool zoomChanged = (instance->zoomLevel != lastZoom);
                const bool navTiledNow = instance->isNavTiled();
                bool fullReset = zoomChanged ||
                                 (mapSet.vectorMap && !instance->vectorBackendOpen) ||
                                 (!navTiledNow && instance->pendingTiles.size() >= (size_t)(instance->tilesGrid * instance->tilesGrid));
                bool vectorRender = mapSet.vectorMap && instance->vectorPending && !fullReset && !navTiledNow;
                instance->gridRebuildInFlight = mapSet.vectorMap && !vectorRender && !instance->pendingTiles.empty();
                lastZoom = instance->zoomLevel;

                if (instance->pendingTiles.empty() && instance->vectorSteps.empty() && !vectorRender)
                {
                    bool composed = false;
#if !defined(CONFIG_IDF_TARGET_ESP32P4)
                    if (instance->mapComposePending)
                    {
                        EventBits_t freeBits = xEventGroupWaitBits(instance->mapEventGroup, MAP_EVENT_FREE, pdFALSE, pdTRUE, pdMS_TO_TICKS(50));
                        if (freeBits & MAP_EVENT_FREE)
                        {
                            instance->mapComposePending = false;
                            instance->composeMap();
                            xEventGroupSetBits(instance->mapEventGroup, MAP_EVENT_DONE);
                            xEventGroupClearBits(instance->mapEventGroup, MAP_EVENT_START);
                            composed = true;
                        }
                    }
#endif
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    if (composed)
                        triggerMapRedraw();
                    continue;
                }

                const int64_t passStartUs = esp_timer_get_time();
                atomicMarkUs = passStartUs;
                holdPhaseStartUs = passStartUs;
                holdPhase = static_cast<uint8_t>(HoldPhase::Rst);

                /** Imputa a su fase el tiempo retenido desde el ultimo corte y reabre el
                 *  tramo en el instante dado. El maximo asi seguido es el de un tramo de fase,
                 *  no el de un tramo de cesion: sigue siendo valido en las pasadas que nunca ceden. */
                auto flushHold = [&](int64_t nowUs)
                {
                    const uint32_t spanUs = (uint32_t)(nowUs - holdPhaseStartUs);
                    holdUsByPhase[holdPhase] += spanUs;
                    if (spanUs > holdMaxUs)
                    {
                        holdMaxUs = spanUs;
                        holdMaxPhase = holdPhase;
                    }
                    holdPhaseStartUs = nowUs;
                };

                auto setHoldPhase = [&](HoldPhase phase)
                {
                    flushHold(esp_timer_get_time());
                    holdPhase = static_cast<uint8_t>(phase);
                };

                const int64_t resetMarkUs = esp_timer_get_time();
                if (fullReset)
                {
                    instance->vectorPending = false;
                    instance->vectorCapped = false;
                    xEventGroupClearBits(instance->mapEventGroup, MAP_EVENT_DONE | MAP_EVENT_ERROR);
                    xEventGroupSetBits(instance->mapEventGroup, MAP_EVENT_START);
                    instance->vectorBandShifted = false;

                    if (zoomChanged)
                    {
                        const int64_t freeMarkUs = esp_timer_get_time();
                        for (auto& entry : instance->vectorCache)
                            heap_caps_free(entry.data);

                        instance->vectorCache.clear();
                        for (auto& freeBuf : instance->bufferFreeList)
                            heap_caps_free(freeBuf.data);

                        instance->bufferFreeList.clear();
                        rstFreeUs += (uint32_t)(esp_timer_get_time() - freeMarkUs);
                    }

                    instance->featurePool.clear();
                    instance->decodedCoords.clear();
                    instance->resetMvtArena();
                    for (int i = 0; i < 16; i++)
                    {
                        instance->layers[i].clear();
                        instance->layersCasing[i].clear();
                        instance->layersText[i].clear();
                    }

                    if (mapSet.vectorMap)
                    {
                        const int64_t openMarkUs = esp_timer_get_time();
                        instance->mvtBackend = false;
                        mapFillColor = mapBackgroundColor;
                        if (instance->mapTempSprite.getBuffer() != nullptr)
                            instance->mapTempSprite.setBaseColor(mapFillColor);

                        if (mapSet.pmtilesMap)
                        {
                            if (PmtilesReader::openPack(instance->zoomLevel))
                            {
                                instance->mvtBackend = true;
                                instance->ensureMvtScratch();
                                VectMapReader::closePack();
                            }
                            else
                            {
                                ESP_LOGW(TAG, "PMTiles z%u not opened (%s), falling back to the native pack",
                                         (unsigned)instance->zoomLevel, PmtilesReader::lastError());
                                VectMapReader::openPack(instance->zoomLevel);
                            }
                        }
                        else
                        {
                            VectMapReader::openPack(instance->zoomLevel);
                            if (VectMapReader::packFile != nullptr)
                                PmtilesReader::closePack();
                            else if (PmtilesReader::openPack(instance->zoomLevel))
                            {
                                instance->mvtBackend = true;
                                instance->ensureMvtScratch();
                            }
                        }
                        rstOpenUs += (uint32_t)(esp_timer_get_time() - openMarkUs);
                    }
                    else if (instance->mapTempSprite.getBuffer())
                    {
                        mapFillColor = mapBackgroundColor;
                        instance->mapTempSprite.setBaseColor(mapFillColor);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
                        uint8_t* buf = static_cast<uint8_t*>(instance->mapTempSprite.getBuffer());
                        if (((uint32_t)buf & 0x7F) == 0)
                        {
                            ppa_fill_oper_config_t cfg = {};
                            cfg.fill_argb_color.val = rgb565ToArgb8888(TFT_WHITE);
                            cfg.out.buffer = buf;
                            cfg.out.buffer_size = instance->tileWidth * instance->tileHeight * 2;
                            cfg.out.pic_w = instance->tileWidth;
                            cfg.out.pic_h = instance->tileHeight;
                            cfg.out.block_offset_x = 0;
                            cfg.out.block_offset_y = 0;
                            cfg.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
                            cfg.fill_block_w = instance->tileWidth;
                            cfg.fill_block_h = instance->tileHeight;
                            cfg.mode = PPA_TRANS_MODE_BLOCKING;
                            ppa_do_fill(instance->ppaFillClient, &cfg);
                            esp_cache_msync(buf, instance->tileWidth * instance->tileHeight * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
                        }
                        else
                        {
                            instance->mapTempSprite.fillSprite(TFT_WHITE);
                        }
#else
                        instance->mapTempSprite.fillSprite(TFT_WHITE);
#endif
                    }
                    instance->vectorBackendOpen = true;
                    if (mapSet.vectorMap)
                        instance->tilePoolReady = instance->ensureTilePool();
                }
                rstUs += (uint32_t)(esp_timer_get_time() - resetMarkUs);

                const bool navTiledPass = instance->isNavTiled();

                int8_t passDirX = 0;
                int8_t passDirY = 0;
                if (vectorRender)
                {
                    passDirX = instance->vectorDirX;
                    passDirY = instance->vectorDirY;
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(EXTRA_LARGE_SCREEN)
                    if (instance->mapDisplayBuf != nullptr &&
                        instance->mapTempSprite.getBuffer() != instance->mapDisplayBuf)
                    {
                        instance->mapTempSprite.setBuffer(instance->mapDisplayBuf, instance->tileWidth, instance->tileHeight);
                        instance->mapTempSprite.setBaseColor(mapFillColor);
                    }
#endif
                    if (!instance->vectorBandShifted)
                    {
                        instance->vectorBandShifted = true;
                        const int16_t shiftX = -instance->vectorDirX * mapTileSize;
                        const int16_t shiftY = -instance->vectorDirY * mapTileSize;
                        setHoldPhase(HoldPhase::Scr);
                        const int64_t scrollMarkUs = esp_timer_get_time();
                        instance->scrollVectorSprite(shiftX, shiftY);
                        scrUs += (uint32_t)(esp_timer_get_time() - scrollMarkUs);
                        setHoldPhase(HoldPhase::Lbl);
                        for (auto& label : instance->placedLabelsCache)
                        {
                            label.x += shiftX;
                            label.y += shiftY;
                        }
                        instance->placedLabelsCache.erase(std::remove_if(instance->placedLabelsCache.begin(), instance->placedLabelsCache.end(),
                                                                          [instance](const LabelRect& label)
                                                                          {
                                                                              return label.x + label.w < 0 || label.y + label.h < 0 ||
                                                                                     label.x >= (int16_t)instance->tileWidth ||
                                                                                     label.y >= (int16_t)instance->tileHeight;
                                                                          }),
                                                           instance->placedLabelsCache.end());
                        instance->featurePool.clear();
                        instance->decodedCoords.clear();
                        instance->resetMvtArena();
                        for (int i = 0; i < 16; i++)
                        {
                            instance->layers[i].clear();
                            instance->layersCasing[i].clear();
                            instance->layersText[i].clear();
                        }
                    }
                }

                /** Cierra el tramo de tenencia del mutex en curso y memoriza el más largo de la pasada.
                 *  El tramo atómico es el techo de latencia de entrada: el render task no suelta
                 *  mapMutex hasta la siguiente cesión, y scrollMap solo la pide con timeout (10 ms,
                 *  200 ms en EXTRA_LARGE_SCREEN), así que el scroll se queda pendiente durante
                 *  ese tramo entero.
                 *  Se llama en cada cesión del mutex y al final de la pasada (para el tramo de cola).
                 *  Reparte el tiempo retenido por fases; el tramo de cesion mas largo lo sigue
                 *  midiendo atomicMaxUs, y holdMax@ del log es el tramo de fase mas largo. */
                auto closeAtomicHold = [&]()
                {
                    const int64_t nowUs = esp_timer_get_time();
                    const uint32_t holdUs = (uint32_t)(nowUs - atomicMarkUs);
                    flushHold(nowUs);
                    if (holdUs > atomicMaxUs)
                        atomicMaxUs = holdUs;
                    atomicMarkUs = nowUs;
                    yldCount++;
                };

                bool stepBehindFinger = false;
                auto yieldTile = [&](bool painted) -> bool
                {
                    if (vectorRender)
                    {
                        const int16_t halfTile = mapTileSize / 2;
                        const bool behindFinger = !instance->vectorSteps.empty() ||
                                                  abs(instance->pendingDx) >= halfTile ||
                                                  abs(instance->pendingDy) >= halfTile;
                        if (!behindFinger)
                            return false;
                        stepBehindFinger = true;
                    }
                    else if (navTiledPass && !painted)
                    {
                        return false;
                    }
                    const int64_t yieldMarkUs = esp_timer_get_time();
                    closeAtomicHold();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    vTaskDelay(1);
                    const int64_t retakeMarkUs = esp_timer_get_time();
                    const TaskHandle_t rivalHandle = xSemaphoreGetMutexHolder(instance->mapMutex);
                    bool shouldAbort = xSemaphoreTakeRecursive(instance->mapMutex, pdMS_TO_TICKS(100)) != pdTRUE;
                    const int64_t retakeEndUs = esp_timer_get_time();
                    const uint32_t waitUs = (uint32_t)(retakeEndUs - retakeMarkUs);
                    yldDelayUs += (uint32_t)(retakeMarkUs - yieldMarkUs);
                    yldWaitUs += waitUs;
                    yldUs += (uint32_t)(retakeEndUs - yieldMarkUs);
                    yieldProbeCount++;
                    if (!painted)
                        yieldProbeResident++;
                    yieldProbeDelayUs += (uint32_t)(retakeMarkUs - yieldMarkUs);
                    yieldProbeWaitUs += waitUs;
                    if (waitUs > (uint32_t)YLD_CONTENTION_US)
                    {
                        yldContend++;
                        snprintf(yldRival, sizeof(yldRival), "%s",
                                 rivalHandle != nullptr ? pcTaskGetName(rivalHandle) : "late");
                    }
                    holdPhaseStartUs = retakeEndUs;
                    if (!shouldAbort)
                    {
                        if (vectorRender)
                        {
                            if (!instance->vectorPending)
                                shouldAbort = true;
                            else if (instance->pendingTiles.size() >= (size_t)(instance->tilesGrid * instance->tilesGrid))
                                shouldAbort = true;
                        }
                        else if (instance->pendingTiles.size() >= (size_t)(instance->tilesGrid * instance->tilesGrid))
                            shouldAbort = true;
                    }
                    return shouldAbort;
                };

                auto yieldFeature = [&]() -> bool
                {
                    instance->mapTempSprite.endWrite();
                    closeAtomicHold();
                    const int64_t featureYieldMarkUs = esp_timer_get_time();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    vTaskDelay(pdMS_TO_TICKS(2));
                    const int64_t featureRetakeMarkUs = esp_timer_get_time();
                    bool shouldAbort = xSemaphoreTakeRecursive(instance->mapMutex, pdMS_TO_TICKS(100)) != pdTRUE;
                    const int64_t featureRetakeEndUs = esp_timer_get_time();
                    yldDelayUs += (uint32_t)(featureRetakeMarkUs - featureYieldMarkUs);
                    yldWaitUs += (uint32_t)(featureRetakeEndUs - featureRetakeMarkUs);
                    yldUs += (uint32_t)(featureRetakeEndUs - featureYieldMarkUs);
                    holdPhaseStartUs = featureRetakeEndUs;
                    if (!shouldAbort)
                    {
                        if (vectorRender)
                        {
                            if (!instance->vectorPending)
                                shouldAbort = true;
                            else if (instance->pendingTiles.size() >= (size_t)(instance->tilesGrid * instance->tilesGrid))
                                shouldAbort = true;
                        }
                        else if (!instance->pendingTiles.empty())
                            shouldAbort = true;
                    }
                    if (!shouldAbort)
                        instance->mapTempSprite.startWrite();
                    return shouldAbort;
                };

                bool aborted = false;
                setHoldPhase(HoldPhase::Tile);
                if (instance->mvtBackend)
                    instance->mapTempSprite.clearClipRect();
                while (!instance->pendingTiles.empty())
                {
                    PendingTile t = instance->pendingTiles.back();
                    instance->pendingTiles.pop_back();
                    tilesRendered++;
                    if (instance->pendingTiles.empty() && instance->vectorSteps.empty())
                    {
                        instance->pendingTilesNotEmpty = false;
                        instance->gridRebuildInFlight = false;
                    }
                    bool painted = true;
                    if (t.type == TILE_NAV)
                    {
                        const int64_t tileMarkUs = esp_timer_get_time();
                        if (navTiledPass)
                        {
                            const bool resident = instance->tilePoolFind(t.x, t.y, instance->zoomLevel) >= 0;
                            const int8_t slot = instance->tileSlot(t.x, t.y, instance->zoomLevel, true, &tpaintUs);
                            if (slot >= 0)
                            {
                                if (resident)
                                    slotsReused++;
                                else
                                    slotsPainted++;
                            }
                            painted = (slot >= 0 && !resident);
                        }
                        else
                            instance->renderVectorTile(t.x, t.y, instance->zoomLevel, t.screenX, t.screenY, instance->mapTempSprite);
                        decUs += (uint32_t)(esp_timer_get_time() - tileMarkUs);
                        if (yieldTile(painted))
                        {
                            aborted = true;
                            break;
                        }
                    }
                    else if (t.type == TILE_PNG)
                    {
                        const int64_t tileMarkUs = esp_timer_get_time();
                        instance->stageTile(t.x, t.y, instance->zoomLevel);
                        decUs += (uint32_t)(esp_timer_get_time() - tileMarkUs);
                        if (yieldTile(painted))
                        {
                            aborted = true;
                            break;
                        }
                    }
                }

                if (aborted)
                {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
                    while (instance->srmInFlight)
                        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
#endif
                    resetPassCounters();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    continue;
                }

#if defined(CONFIG_IDF_TARGET_ESP32P4)
                setHoldPhase(HoldPhase::Srm);
                const int64_t srmMarkUs = esp_timer_get_time();
                while (instance->srmInFlight)
                    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
                srmUs += (uint32_t)(esp_timer_get_time() - srmMarkUs);
#endif

#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(EXTRA_LARGE_SCREEN)
                if (mapSet.vectorMap && !navTiledPass && !vectorRender && instance->mapTempSprite.getBuffer() &&
                    !instance->use3DCache && !instance->followGps &&
                    instance->manualHeading == 0.0f &&
                    instance->mapTempBufs[0] != nullptr && instance->mapTempBufs[1] != nullptr)
                {
                    uint8_t* cur = static_cast<uint8_t*>(instance->mapTempSprite.getBuffer());
                    uint8_t* other = (instance->mapDisplayBuf == instance->mapTempBufs[0]) ?
                                     instance->mapTempBufs[1] : instance->mapTempBufs[0];
                    if (other != cur)
                    {
                        instance->mapTempSprite.setBuffer(other, instance->tileWidth, instance->tileHeight);
                        instance->mapTempSprite.setBaseColor(mapFillColor);
                    }
                }
#endif

                if (mapSet.vectorMap && !navTiledPass && !vectorRender && instance->mapTempSprite.getBuffer())
                {
                    setHoldPhase(HoldPhase::Bkg);
                    const int64_t bkgMarkUs = esp_timer_get_time();
#if defined(CONFIG_IDF_TARGET_ESP32P4)
                    uint8_t* buf = static_cast<uint8_t*>(instance->mapTempSprite.getBuffer());
                    if (((uint32_t)buf & 0x7F) == 0)
                    {
                        ppa_fill_oper_config_t cfg = {};
                        cfg.fill_argb_color.val = spriteColorToArgb8888(mapFillColor);
                        cfg.out.buffer = buf;
                        cfg.out.buffer_size = instance->tileWidth * instance->tileHeight * 2;
                        cfg.out.pic_w = instance->tileWidth;
                        cfg.out.pic_h = instance->tileHeight;
                        cfg.out.block_offset_x = 0;
                        cfg.out.block_offset_y = 0;
                        cfg.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
                        cfg.fill_block_w = instance->tileWidth;
                        cfg.fill_block_h = instance->tileHeight;
                        cfg.mode = PPA_TRANS_MODE_BLOCKING;
                        ppa_do_fill(instance->ppaFillClient, &cfg);
                        esp_cache_msync(buf, instance->tileWidth * instance->tileHeight * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
                    }
                    else
                    {
                        instance->mapTempSprite.fillSprite(mapFillColor);
                    }
#else
                    instance->mapTempSprite.fillSprite(mapFillColor);
#endif
                    bkgUs += (uint32_t)(esp_timer_get_time() - bkgMarkUs);
                }

                if (!mapSet.vectorMap)
                {
                    const int32_t tlX = (int32_t)instance->mapTlX;
                    const int32_t tlY = (int32_t)instance->mapTlY;
                    instance->totalBounds = instance->getTileBounds((uint32_t)tlX, (uint32_t)tlY, instance->zoomLevel);
                    const tileBounds brBounds = instance->getTileBounds((uint32_t)(tlX + instance->tilesGrid - 1),
                                                                        (uint32_t)(tlY + instance->tilesGrid - 1), instance->zoomLevel);
                    if (brBounds.lat_min < instance->totalBounds.lat_min)
                        instance->totalBounds.lat_min = brBounds.lat_min;
                    if (brBounds.lat_max > instance->totalBounds.lat_max)
                        instance->totalBounds.lat_max = brBounds.lat_max;
                    if (brBounds.lon_min < instance->totalBounds.lon_min)
                        instance->totalBounds.lon_min = brBounds.lon_min;
                    if (brBounds.lon_max > instance->totalBounds.lon_max)
                        instance->totalBounds.lon_max = brBounds.lon_max;

                    if (instance->isMapFound && instance->isCoordInBounds(instance->destLat, instance->destLon, instance->totalBounds))
                        instance->coords2map(instance->destLat, instance->destLon, instance->totalBounds, &instance->wptPosX, &instance->wptPosY);
                    else
                    {
                        instance->wptPosX = -1;
                        instance->wptPosY = -1;
                    }

                    instance->displayOffsetX = instance->offsetX;
                    instance->displayOffsetY = instance->offsetY;
                    instance->lastTileX = instance->tileX;
                    instance->lastTileY = instance->tileY;

                    instance->redrawMap = true;
#if !defined(CONFIG_IDF_TARGET_ESP32P4)
                    if (instance->mapComposePending)
                    {
                        EventBits_t freeBits = xEventGroupWaitBits(instance->mapEventGroup, MAP_EVENT_FREE, pdFALSE, pdTRUE, pdMS_TO_TICKS(50));
                        if (freeBits & MAP_EVENT_FREE)
                        {
                            instance->mapComposePending = false;
                            instance->composeMap();
                        }
                    }
#endif
                    xEventGroupSetBits(instance->mapEventGroup, MAP_EVENT_DONE);
                    xEventGroupClearBits(instance->mapEventGroup, MAP_EVENT_START);
                    closeAtomicHold();
                    passCounter++;
                    resetPassCounters();
                    xSemaphoreGiveRecursive(instance->mapMutex);
                    triggerMapRedraw();
                    continue;
                }

                instance->update3DCache();
                if (navTiledPass)
                {
                    for (int i = 0; i < 16; i++)
                    {
                        instance->layers[i].clear();
                        instance->layersCasing[i].clear();
                        instance->layersText[i].clear();
                    }
                }
                if (!vectorRender)
                    instance->placedLabelsCache.clear();
#if defined(EXTRA_LARGE_SCREEN)
                const bool inertiaGlide = instance->inertia &&
                                          (fabsf(instance->velocityX) > INERTIA_LOD_MIN_VELOCITY ||
                                           fabsf(instance->velocityY) > INERTIA_LOD_MIN_VELOCITY);
                aggressiveLod = vectorRender && (stepBehindFinger || inertiaGlide);
#else
                aggressiveLod = vectorRender && stepBehindFinger;
#endif
                passAggressive = aggressiveLod;
                if (aggressiveLod)
                    instance->vectorCapped = true;
#if defined(CONFIG_IDF_TARGET_ESP32P4)
                if (!aggressiveLod && !navTiledPass)
                {
                    const int64_t prio0MarkUs = esp_timer_get_time();
                    ppaTiles += instance->ppaFillPrio0Tiles();
                    const uint32_t prio0Us = (uint32_t)(esp_timer_get_time() - prio0MarkUs);
                    bkgUs += prio0Us;
                    ppaUs += prio0Us;
                }
#endif
                setHoldPhase(HoldPhase::Paint);
                const int64_t writeMarkUs = esp_timer_get_time();
                if (instance->mapTempSprite.getBuffer() != nullptr)
                    instance->mapTempSprite.startWrite();
                uint32_t lastYield = millisIDF();
                uint32_t loopCounter = 0;

                int16_t clipTileX = -32768;
                int16_t clipTileY = -32768;
                auto applyMvtClip = [&](const FeatureRef& feat)
                {
                    if (!instance->mvtBackend)
                        return;
                    if (feat.tileOffsetX == clipTileX && feat.tileOffsetY == clipTileY)
                        return;
                    clipTileX = feat.tileOffsetX;
                    clipTileY = feat.tileOffsetY;
                    instance->mapTempSprite.setClipRect(clipTileX, clipTileY, mapTileSize, mapTileSize);
                };
                for (int i = 0; i < 16 && !aborted; i++)
                {
                    if (aggressiveLod && i > 0 && i < 7)
                        continue;
                    const auto& layer = instance->layers[i];
                    if (layer.empty())
                        continue;

                    for (uint16_t idx : layer)
                    {
                        if ((++loopCounter & 127) == 0)
                        {
                            uint32_t now = millisIDF();
                            if (now - lastYield > 40)
                            {
                                if (yieldFeature()) { aborted = true; break; }
                                lastYield = millisIDF();
                            }
                        }

                        const auto& feat = instance->featurePool[idx];
                        applyMvtClip(feat);
                        if (feat.geomType == NavGeomType::Polygon)
                        {
                            const uint32_t fillPxBefore = fillPx;
                            const uint32_t fillUsBefore = fillUs;
                            const int64_t markUs = esp_timer_get_time();
                            instance->renderVectorPolygon(feat, instance->mapTempSprite);
                            const uint32_t polyDeltaUs = (uint32_t)(esp_timer_get_time() - markUs);
                            polyUs += polyDeltaUs;
                            polyUsByLayer[i] += polyDeltaUs;
                            fillPxByLayer[i] += fillPx - fillPxBefore;
                            fillUsByLayer[i] += fillUs - fillUsBefore;
                            polyCntByLayer[i]++;
                            polyCount++;
                        }
                        else if (feat.geomType == NavGeomType::Point)
                        {
                            const int64_t markUs = esp_timer_get_time();
                            instance->renderVectorPoint(feat, instance->mapTempSprite);
                            pointUs += (uint32_t)(esp_timer_get_time() - markUs);
                        }
                        else if (feat.geomType == NavGeomType::LineString)
                        {
                            const int64_t markUs = esp_timer_get_time();
                            instance->renderVectorLine(feat, instance->mapTempSprite, feat.casing);
                            lineUs += (uint32_t)(esp_timer_get_time() - markUs);
                            lineCount++;
                        }
                    }

                    if (aborted)
                        break;

                    for (uint16_t idx : instance->layersCasing[i])
                    {
                        if ((++loopCounter & 127) == 0)
                        {
                            uint32_t now = millisIDF();
                            if (now - lastYield > 40)
                            {
                                if (yieldFeature()) { aborted = true; break; }
                                lastYield = millisIDF();
                            }
                        }
                        const auto& casingFeat = instance->featurePool[idx];
                        applyMvtClip(casingFeat);
                        const int64_t markUs = esp_timer_get_time();
                        instance->renderVectorLine(casingFeat, instance->mapTempSprite, false);
                        lineUs += (uint32_t)(esp_timer_get_time() - markUs);
                        lineCount++;
                    }

                    if (aborted)
                        break;

                }

                if (instance->mvtBackend)
                    instance->mapTempSprite.clearClipRect();

                if (!aggressiveLod && !navTiledPass)
                {
                    instance->loadMapFont();
                    for (int i = 0; i < 16 && !aborted; i++)
                    {
                        for (uint16_t idx : instance->layersText[i])
                        {
                            if ((++loopCounter & 127) == 0)
                            {
                                uint32_t now = millisIDF();
                                if (now - lastYield > 40)
                                {
                                    if (yieldFeature()) { aborted = true; break; }
                                    lastYield = millisIDF();
                                }
                            }
                            const int64_t markUs = esp_timer_get_time();
                            instance->renderVectorText(instance->featurePool[idx], instance->mapTempSprite, instance->placedLabelsCache);
                            textUs += (uint32_t)(esp_timer_get_time() - markUs);
                        }
                    }
                }

                if (aborted)
                {
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(EXTRA_LARGE_SCREEN)
                    instance->mapTempSprite.endWrite();
                    if (instance->mapDisplayBuf != nullptr &&
                        instance->mapTempSprite.getBuffer() != instance->mapDisplayBuf)
                    {
                        instance->mapTempSprite.setBuffer(instance->mapDisplayBuf, instance->tileWidth, instance->tileHeight);
                        instance->mapTempSprite.setBaseColor(mapFillColor);
                    }
#endif
                    aggressiveLod = false;
                    resetPassCounters();
                    if (xSemaphoreGetMutexHolder(instance->mapMutex) == xTaskGetCurrentTaskHandle())
                        xSemaphoreGiveRecursive(instance->mapMutex);

                    continue;
                }

                if (instance->mapTempSprite.getBuffer() != nullptr)
                    instance->mapTempSprite.endWrite();
                wrUs += (uint32_t)(esp_timer_get_time() - writeMarkUs);
                aggressiveLod = false;
                if (vectorRender)
                    instance->vectorBandShifted = false;
                const bool sequencePending = vectorRender && !instance->vectorSteps.empty();
                if (vectorRender)
                {
                    instance->vectorPending = sequencePending;
                    if (!sequencePending)
                    {
                        instance->vectorDirX = 0;
                        instance->vectorDirY = 0;
                    }
                }
                if (vectorRender && instance->vectorCapped && !sequencePending)
                {
                    instance->vectorCapped = false;
                    instance->enqueueTileGrid(instance->tileX, instance->tileY, TILE_NAV);
                }
                for (auto& entry : instance->vectorCache)
                {
                    if (entry.pinLeft > 0)
                        entry.pinLeft--;
                    else
                        entry.isPinned = false;
                }

                if (vectorRender && (passDirX != 0 || passDirY != 0))
                {
                    instance->lastTileX += passDirX;
                    instance->lastTileY += passDirY;
                    const int32_t slackX = ((int32_t)instance->tileWidth - (int32_t)instance->mapScrWidth) / 2;
                    const int32_t slackY = ((int32_t)instance->tileHeight - (int32_t)instance->mapScrHeight) / 2;
                    int32_t offX = (int32_t)instance->offsetX + ((int32_t)instance->tileX - (int32_t)instance->lastTileX) * (int32_t)instance->mapTileSize;
                    int32_t offY = (int32_t)instance->offsetY + ((int32_t)instance->tileY - (int32_t)instance->lastTileY) * (int32_t)instance->mapTileSize;
                    if (offX > slackX)
                        offX = slackX;
                    else if (offX < -slackX)
                        offX = -slackX;
                    if (offY > slackY)
                        offY = slackY;
                    else if (offY < -slackY)
                        offY = -slackY;
                    instance->displayOffsetX = (int16_t)offX;
                    instance->displayOffsetY = (int16_t)offY;
                }
                else
                {
                    instance->displayOffsetX = instance->offsetX;
                    instance->displayOffsetY = instance->offsetY;
                    instance->lastTileX = instance->tileX;
                    instance->lastTileY = instance->tileY;
                }

                setHoldPhase(HoldPhase::Trk);
                const int64_t trackMarkUs = esp_timer_get_time();
                if (!navTiledPass)
                {
                    instance->drawTrack(instance->mapTempSprite, nullptr);
                    instance->drawWaypoint(instance->mapTempSprite, nullptr);
                }
                trackUs += (uint32_t)(esp_timer_get_time() - trackMarkUs);
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(EXTRA_LARGE_SCREEN)
                if (mapSet.vectorMap && !navTiledPass &&
                    !instance->use3DCache && !instance->followGps &&
                    instance->manualHeading == 0.0f &&
                    instance->mapTempSprite.getBuffer() != instance->mapDisplayBuf)
                    instance->mapDisplayBuf = static_cast<uint8_t*>(instance->mapTempSprite.getBuffer());
#endif
                instance->redrawMap = true;

                bool frameReady = true;
#if !defined(CONFIG_IDF_TARGET_ESP32P4)
                if (instance->mapComposePending && !sequencePending)
                {
                    EventBits_t freeBits = xEventGroupWaitBits(instance->mapEventGroup, MAP_EVENT_FREE, pdFALSE, pdTRUE, pdMS_TO_TICKS(50));
                    if (freeBits & MAP_EVENT_FREE)
                    {
                        instance->mapComposePending = false;
                        instance->composeMap();
                    }
                    else
                        frameReady = false;
                }
#endif

                if (sequencePending)
                {
                    xEventGroupClearBits(instance->mapEventGroup, MAP_EVENT_DONE);
                    xEventGroupSetBits(instance->mapEventGroup, MAP_EVENT_START);
                }
                else if (frameReady)
                {
                    xEventGroupSetBits(instance->mapEventGroup, MAP_EVENT_DONE);
                    xEventGroupClearBits(instance->mapEventGroup, MAP_EVENT_START);
                }
                setHoldPhase(HoldPhase::Tail);
                const bool viewportComplete = !sequencePending;
                if (viewportComplete)
                {
                    if (instance->mvtBackend)
                        instance->releaseMvtBuffers();
                    else
                        instance->releaseMvtMemory();
                }
                const int64_t passEndUs = esp_timer_get_time();
                closeAtomicHold();
                totalUs += (uint32_t)(passEndUs - passStartUs);
                if (viewportComplete)
                    passCounter++;
                const uint32_t passTiles = viewportComplete ? tilesRendered : 0;
                uint32_t repCacheHits = 0;
                uint32_t repCacheMisses = 0;
                uint32_t repCacheLoads = 0;
                uint32_t repCacheEvictions = 0;
                uint32_t repLiveCount = 0;
                uint32_t repLiveBytes = 0;
                uint32_t repFreeCount = 0;
                uint32_t repFreeBytes = 0;
                uint32_t repEdgeBytes = 0;
                uint32_t repFeatureMax = 0;
                uint32_t repCasingMax = 0;
                uint32_t repTextMax = 0;
                uint32_t repLayerMax = 0;
                uint32_t repLayerPriority = 0;
                uint32_t repGuiFrames = 0;
                uint32_t repGuiTiles = 0;
                uint32_t repGuiFrameUs = 0;
                uint32_t repGuiFillUs = 0;
                uint32_t repMvtReadUs = 0;
                uint32_t repMvtInflateUs = 0;
                uint32_t repMvtDecodeUs = 0;
                uint32_t repMvtPaintUs = 0;
                uint32_t repMvtTiles = 0;
                if (viewportComplete)
                {
                    repCacheHits = cacheHits;
                    repCacheMisses = cacheMisses;
                    repCacheLoads = cacheLoads;
                    repCacheEvictions = cacheEvictions;
                    cacheHits = 0;
                    cacheMisses = 0;
                    cacheLoads = 0;
                    cacheEvictions = 0;
                    repGuiFrames = guiFrames;
                    repGuiTiles = guiTiles;
                    repGuiFrameUs = guiFrameUs;
                    repGuiFillUs = guiFillUs;
                    guiFrames = 0;
                    guiTiles = 0;
                    guiFrameUs = 0;
                    guiFillUs = 0;
                    repFeatureMax = featureTileMax;
                    repCasingMax = casingTileMax;
                    repTextMax = textTileMax;
                    for (uint8_t i = 0; i < 16; i++)
                    {
                        if (layerTileMax[i] > repLayerMax)
                        {
                            repLayerMax = layerTileMax[i];
                            repLayerPriority = i;
                        }
                    }
                    repMvtReadUs = mvtReadUs;
                    repMvtInflateUs = mvtInflateUs;
                    repMvtDecodeUs = mvtDecodeUs;
                    repMvtPaintUs = mvtPaintUs;
                    repMvtTiles = mvtTiles;
                    repLiveCount = (uint32_t)instance->vectorCache.size();
                    for (const auto& entry : instance->vectorCache)
                        repLiveBytes += (uint32_t)entry.size;
                    repFreeCount = (uint32_t)instance->bufferFreeList.size();
                    for (const auto& entry : instance->bufferFreeList)
                        repFreeBytes += (uint32_t)entry.capacity;
                    repEdgeBytes = (uint32_t)(instance->edgePool.capacity() * sizeof(Edge));
                    featureTileMax = 0;
                    casingTileMax = 0;
                    textTileMax = 0;
                    for (uint8_t i = 0; i < 16; i++)
                        layerTileMax[i] = 0;
                    mvtReadUs = 0;
                    mvtInflateUs = 0;
                    mvtDecodeUs = 0;
                    mvtPaintUs = 0;
                    mvtTiles = 0;
                }
                xSemaphoreGiveRecursive(instance->mapMutex);
                if (viewportComplete)
                {
                    const uint32_t measuredUs = rstUs + scrUs + decUs + bkgUs + srmUs + wrUs + trackUs + yldUs;
                    const uint32_t restUs = totalUs > measuredUs ? totalUs - measuredUs : 0;
                    ESP_LOGI(TAG,
                             "PASS z%u #%u | %.1fms | rst %.1fms | dec %.1fms | yld %.1fms | atc %.1fms x%u | scr %.1fms | bkg %.1fms | srm %.1fms | wr %.1fms | poly %.1fms (fill %.1fms) | line %.1fms | point %.1fms | text %.1fms | trk %.1fms | tpaint %.1fms | slots %u/%u | tiles %u | ppa %.1fms | polydec %.1fms | fillPx %u | linePx %u | trkPx %u | ppaTiles %u | %up %ul",
                             (unsigned)instance->zoomLevel,
                             (unsigned)passCounter,
                             totalUs / 1000.0,
                             rstUs / 1000.0,
                             decUs / 1000.0,
                             yldUs / 1000.0,
                             atomicMaxUs / 1000.0,
                             (unsigned)yldCount,
                             scrUs / 1000.0,
                             bkgUs / 1000.0,
                             srmUs / 1000.0,
                             wrUs / 1000.0,
                             polyUs / 1000.0,
                             fillUs / 1000.0,
                             lineUs / 1000.0,
                             pointUs / 1000.0,
                             textUs / 1000.0,
                             trackUs / 1000.0,
                             tpaintUs / 1000.0,
                             (unsigned)slotsPainted,
                             (unsigned)slotsReused,
                             (unsigned)passTiles,
                             ppaUs / 1000.0,
                             polyDecUs / 1000.0,
                             (unsigned)fillPx,
                             (unsigned)linePx,
                             (unsigned)trkPx,
                             (unsigned)ppaTiles,
                             (unsigned)polyCount,
                             (unsigned)lineCount);
                    ESP_LOGI(TAG,
                             "PASSDETAIL z%u #%u | rest %.1fms | rst[free %.1fms open %.1fms] | dec[load %.1fms max %.1fms decode %.1fms] | yld[delay %.1fms wait %.1fms contend %u rival %s] | holdmax@%s %.1fms | hold rst %.1f scr %.1f lbl %.1f tile %.1f srm %.1f bkg %.1f paint %.1f trk %.1f tail %.1f",
                             (unsigned)instance->zoomLevel,
                             (unsigned)passCounter,
                             restUs / 1000.0,
                             rstFreeUs / 1000.0,
                             rstOpenUs / 1000.0,
                             decLoadUs / 1000.0,
                             decLoadMaxUs / 1000.0,
                             decDecUs / 1000.0,
                             yldDelayUs / 1000.0,
                             yldWaitUs / 1000.0,
                             (unsigned)yldContend,
                             yldRival,
                             holdPhaseName[holdMaxPhase],
                             holdMaxUs / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Rst)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Scr)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Lbl)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Tile)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Srm)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Bkg)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Paint)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Trk)] / 1000.0,
                             holdUsByPhase[static_cast<uint8_t>(HoldPhase::Tail)] / 1000.0);
                    if (yieldProbeCount > 0)
                    {
                        ESP_LOGI(TAG,
                                 "YIELD z%u #%u | yields %u resident %u | delay %.1fms wait %.1fms | line %.1fms linePx %u",
                                 (unsigned)instance->zoomLevel,
                                 (unsigned)passCounter,
                                 (unsigned)yieldProbeCount,
                                 (unsigned)yieldProbeResident,
                                 yieldProbeDelayUs / 1000.0,
                                 yieldProbeWaitUs / 1000.0,
                                 lineProbeUs / 1000.0,
                                 (unsigned)lineProbePx);
                        yieldProbeCount = 0;
                        yieldProbeResident = 0;
                        yieldProbeDelayUs = 0;
                        yieldProbeWaitUs = 0;
                        lineProbeUs = 0;
                        lineProbePx = 0;
                    }
                    ESP_LOGI(TAG,
                             "CACHE z%u #%u | hit %u miss %u load %u evict %u | live %u %.1fkB free %u %.1fkB | edge %.1fkB | feat max %u | idx max L%u %u | cas max %u | txt max %u | gui[f %u t %u %.1fms fill %.1fms]",
                             (unsigned)instance->zoomLevel,
                             (unsigned)passCounter,
                             (unsigned)repCacheHits,
                             (unsigned)repCacheMisses,
                             (unsigned)repCacheLoads,
                             (unsigned)repCacheEvictions,
                             (unsigned)repLiveCount,
                             repLiveBytes / 1024.0,
                             (unsigned)repFreeCount,
                             repFreeBytes / 1024.0,
                             repEdgeBytes / 1024.0,
                             (unsigned)repFeatureMax,
                             (unsigned)repLayerPriority,
                             (unsigned)repLayerMax,
                             (unsigned)repCasingMax,
                             (unsigned)repTextMax,
                             (unsigned)repGuiFrames,
                             (unsigned)repGuiTiles,
                             repGuiFrameUs / 1000.0,
                             repGuiFillUs / 1000.0);
                    if (instance->mvtBackend)
                    {
                        ESP_LOGI(TAG,
                                 "V15 z%u #%u | read %.1fms inflate %.1fms decode %.1fms paint %.1fms | tiles %u",
                                 (unsigned)instance->zoomLevel,
                                 (unsigned)passCounter,
                                 repMvtReadUs / 1000.0,
                                 repMvtInflateUs / 1000.0,
                                 repMvtDecodeUs / 1000.0,
                                 repMvtPaintUs / 1000.0,
                                 (unsigned)repMvtTiles);
                    }
                    {
                        static char layerLine[448];
                        int off = snprintf(layerLine, sizeof(layerLine), "[LAYER] z%u #%u lod%u px/poly/fill/n",
                                           (unsigned)instance->zoomLevel, (unsigned)passCounter,
                                           (unsigned)passAggressive);
                        for (uint8_t l = 0; l < 16; l++)
                        {
                            if (polyCntByLayer[l] == 0)
                                continue;
                            int n = snprintf(layerLine + off, sizeof(layerLine) - off,
                                             " | L%u %luk %.1f %.1f %u",
                                             (unsigned)l, (unsigned long)(fillPxByLayer[l] / 1000),
                                             polyUsByLayer[l] / 1000.0, fillUsByLayer[l] / 1000.0,
                                             (unsigned)polyCntByLayer[l]);
                            if (n > 0 && off + n < (int)sizeof(layerLine))
                                off += n;
                            else
                                break;
                        }
                        ESP_LOGI(TAG, "%s", layerLine);
                    }
                    resetPassCounters();
                }
                triggerMapRedraw();
            }
        }
        else if (mapSet.vectorMap && instance->isNavTiled())
        {
            instance->prefetchNextTile();
            instance->prefetchTile();
        }
        else if (mapSet.vectorMap && !instance->isNavTiled())
            instance->prefetchNextTile();
        else
            instance->prefetchTile();
        vTaskDelay(1);
    }
}

/**
 * @brief Predictively preloads vector tiles while the render task is idle.
 *
 * @details Runs only when the pending queue is empty (no active render). On ESP32-P4 it
 *          returns before taking the mutex while the zoom, the centre tile and the 45 degree
 *          direction sector stay the same as the last completed ring, so the idle loop does
 *          not rebuild a ring that is already the right one; a ring whose loads failed is not
 *          retried until that key changes. Otherwise it loads the leading border of the next
 *          grid (Chebyshev radius tilesGrid/2 + 1), ordered by dot product with the movement
 *          direction (GPS heading while following, drag velocity otherwise), so a tile
 *          crossing or a 90 degree turn does not stall on an SD read. Loaded tiles stay
 *          pinned for PREFETCH_PIN_FRAMES render cycles. On the other targets the single-tile
 *          heading prefetch is kept unchanged. It stands down on the MVT backend, which
 *          prefetches pool slots with prefetchTile().
 */
void Maps::prefetchNextTile()
{
    if (!mapSet.vectorMap)
        return;
    // The ring loads through the native pack cache; on the MVT backend the idle loop already
    // prefetches pool slots with prefetchTile().
    if (mvtBackend)
        return;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    float dirTileX;
    float dirTileY;
    uint32_t centerTileX;
    uint32_t centerTileY;

    if (Maps::followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        if (gpsSnap.speed < PREFETCH_MIN_SPEED_KMH)
            return;
        const float rad = gpsSnap.heading * (float)M_PI / 180.0f;
        dirTileX = sinf(rad);
        dirTileY = -cosf(rad);
        centerTileX = lon2tilex(gpsSnap.longitude, zoomLevel);
        centerTileY = lat2tiley(gpsSnap.latitude, zoomLevel);
    }
    else
    {
        if (fabsf(velocityX) < PREFETCH_MIN_DRAG_VELOCITY && fabsf(velocityY) < PREFETCH_MIN_DRAG_VELOCITY)
            return;
        dirTileX = velocityX;
        dirTileY = velocityY;
        centerTileX = currentMapTile.tilex;
        centerTileY = currentMapTile.tiley;
    }

    uint8_t dirSector = 0;
    const float absDirX = fabsf(dirTileX);
    const float absDirY = fabsf(dirTileY);
    if (absDirY >= absDirX * PREFETCH_DIR_AXIS_RATIO)
        dirSector = (dirTileY < 0.0f) ? 0 : 4;
    else if (absDirX >= absDirY * PREFETCH_DIR_AXIS_RATIO)
        dirSector = (dirTileX < 0.0f) ? 6 : 2;
    else if (dirTileX < 0.0f)
        dirSector = (dirTileY < 0.0f) ? 7 : 5;
    else
        dirSector = (dirTileY < 0.0f) ? 1 : 3;

    if (prefetchRingValid
        && lastPrefetchRingKey.zoom == (uint32_t)zoomLevel
        && lastPrefetchRingKey.tileX == centerTileX
        && lastPrefetchRingKey.tileY == centerTileY
        && lastPrefetchRingKey.dirSector == dirSector)
        return;

    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    const int16_t radius = (int16_t)tilesGrid / 2 + 1;
    struct Neighbor
    {
        int16_t dx;
        int16_t dy;
        float dot;
    };
    Neighbor ring[64];
    uint8_t n = 0;
    for (int16_t dy = -radius; dy <= radius; dy++)
    {
        for (int16_t dx = -radius; dx <= radius; dx++)
        {
            if (std::abs(dx) < radius && std::abs(dy) < radius)
                continue;
            if (dx == 0 && dy == 0)
                continue;
            const float dot = (float)dx * dirTileX + (float)dy * dirTileY;
            if (dot < 0.0f)
                continue;
            ring[n].dx = dx;
            ring[n].dy = dy;
            ring[n].dot = dot;
            n++;
        }
    }
    std::sort(ring, ring + n, [](const Neighbor& a, const Neighbor& b) { return a.dot > b.dot; });

    uint8_t loadedInPass = 0;
    for (uint8_t i = 0; i < n && loadedInPass < PREFETCH_MAX_LOAD_PER_PASS; i++)
    {
        const uint32_t targetX = centerTileX + ring[i].dx;
        const uint32_t targetY = centerTileY + ring[i].dy;
        const uint64_t targetHash = tilePoolKeyOf(targetX, targetY, zoomLevel);

        bool present = false;
        for (const auto& entry : vectorCache)
        {
            if (entry.tileHash == targetHash)
            {
                present = true;
                break;
            }
        }
        if (present)
            continue;

        size_t dataSize = 0;
        if (!vectorCacheLookupOrLoad(targetX, targetY, zoomLevel, dataSize))
            continue;

        for (auto& entry : vectorCache)
        {
            if (entry.tileHash == targetHash)
            {
                entry.pinLeft = PREFETCH_PIN_FRAMES;
                break;
            }
        }
        loadedInPass++;
    }

    lastPrefetchRingKey.zoom = (uint32_t)zoomLevel;
    lastPrefetchRingKey.tileX = centerTileX;
    lastPrefetchRingKey.tileY = centerTileY;
    lastPrefetchRingKey.dirSector = dirSector;
    prefetchRingValid = true;

    xSemaphoreGiveRecursive(mapMutex);
#else
    if (!Maps::followGps)
        return;

    const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
    if (gpsSnap.speed < PREFETCH_MIN_SPEED_KMH)
        return;

    const uint32_t centerTileX = lon2tilex(gpsSnap.longitude, zoomLevel);
    const uint32_t centerTileY = lat2tiley(gpsSnap.latitude, zoomLevel);

    const uint8_t sector = (uint8_t)(((gpsSnap.heading + 22) % 360) / 45);
    static const int8_t dirX[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int8_t dirY[8] = {-1, -1, 0, 1, 1, 1, 0, -1};

    const uint32_t targetX = centerTileX + dirX[sector];
    const uint32_t targetY = centerTileY + dirY[sector];

    const uint64_t targetHash = tilePoolKeyOf(targetX, targetY, zoomLevel);
    if (targetHash == lastPrefetchHash)
        return;

    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    size_t dataSize = 0;
    vectorCacheLookupOrLoad(targetX, targetY, zoomLevel, dataSize);
    lastPrefetchHash = targetHash;

    for (auto& entry : vectorCache)
    {
        if (entry.tileHash == targetHash)
        {
            entry.isPinned = false;
            break;
        }
    }

    xSemaphoreGiveRecursive(mapMutex);
#endif
}

/**
 * @brief Number of decoded tiles the window can need at the same time.
 *
 * @details The grid is the wrong measure. On the P4-4.3 it holds 25 tiles and the window
 *          reaches 15 straight, but a rotation reads a diagonal band: 17 tiles with the
 *          window at 54 degrees, and 21 different ones over a full turn, because each
 *          corner of the grid comes under the band in turn. Sizing on the peak left the
 *          pool one slot short of a turn, so every sweep evicted a tile it was about to
 *          need and decoded it again inside the frame, at ~32 ms each: that is what a
 *          gesture spent beyond the sampling. The diagonal of the window is what has to
 *          stay resident, and the band sits beside it for the length of a pan step, four
 *          slots being the whole reference row on a 5x5 grid and two thirds of a 3x3 one.
 *          The result is capped by the grid, so a small panel does not pay for tiles it
 *          cannot hold.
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
 * @details As many slots as the window can need at once (see tilePoolNeededSlots), each one
 *          holding a decoded tile, so any tile requested again is served from PSRAM. The
 *          whole pool is one aligned block because the PPA path needs 128-byte aligned tile
 *          buffers. A pool that does not fit in PSRAM is retried at the straight working
 *          set, and only if that fails too the pool stays disabled and every tile decodes
 *          as before.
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
 * @details The slot is keyed and marked as not missing, but left empty: the caller
 *          fills it with the producer of its backend. Keeping the claim separate from
 *          the fill is what lets the same pool hold decoded PNG pixels and painted
 *          vector map geometry.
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
    tileLabels[slot].clear();
    return (int8_t)slot;
}

/**
 * @brief Fills one claimed slot with the producer of the active backend.
 *
 * @details The PNG path decodes the file into the slot and the vector path paints it
 *          through fillNavTile(); isNavTiled() cannot change inside a pass.
 *
 * @param slot    Claimed pool slot.
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param paintUs Accumulator for the layer paint, null outside the render pass.
 * @return True when the archive has the tile and the slot was filled.
 */
bool Maps::produceTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs)
{
    if (isNavTiled())
        return fillNavTile(slot, tileX, tileY, zoom, paintUs);

    char tilePath[128];
    snprintf(tilePath, sizeof(tilePath), mapRenderFolder, zoom, tileX, tileY);
    tileDecodeSprite.setBuffer(tilePixels(slot), mapTileSize, mapTileSize, 16);
    tilePoolMissing[slot] = !tileDecodeSprite.drawPngFile(static_cast<const char*>(tilePath), 0, 0);
    return !tilePoolMissing[slot];
}

/**
 * @brief Finds a resident tile, or claims a slot and lets the backend fill it.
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

    const int64_t produceMarkUs = esp_timer_get_time();
    produceTile(slot, tileX, tileY, zoom, paintUs);
    if (guiFrameActive && isNavTiled())
    {
        guiTiles++;
        guiFillUs += (uint32_t)(esp_timer_get_time() - produceMarkUs);
    }
    return slot;
}

/**
 * @brief Paints one vector map tile into its pool slot with local coordinates.
 *
 * @details Both archives land in the same slot shape: the native pack through
 *          decodeVectorFeatures() and the MVT through decodeVectorFeaturesMvt(), with the
 *          tile origin at 0,0 and the surface extent at 256 px. The feature cull and every
 *          raster clip stop at the slot edge, so a shape that crosses the joint is cut by
 *          its own tile, and the 4 px a MVT tile carries past its border are cut by the
 *          same edge instead of the clip of the canvas fill. Text features are decoded but
 *          not rasterised; the label pass draws them over the composed viewport.
 *
 * @param slot    Pool slot to fill.
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param paintUs Accumulator for the layer paint, null outside the render pass.
 * @return True when the archive has the tile and it was painted.
 */
bool Maps::fillNavTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs)
{
    tileDecodeSprite.setBuffer(tilePixels(slot), mapTileSize, mapTileSize, 16);
    tileDecodeSprite.fillSprite(mapFillColor);

    featurePool.clear();
    decodedCoords.clear();
    for (int i = 0; i < 16; i++)
    {
        layers[i].clear();
        layersCasing[i].clear();
        layersText[i].clear();
    }
    tileLabels[slot].clear();

    size_t dataSize = 0;
    uint32_t mvtRead = 0;
    uint32_t mvtInflate = 0;
    const int64_t loadMarkUs = esp_timer_get_time();
    uint8_t* data = mvtBackend ? loadMvtTile(tileX, tileY, zoom, dataSize, &mvtRead, &mvtInflate) :
                                 vectorCacheLookupOrLoad(tileX, tileY, zoom, dataSize);
    const uint32_t loadUs = (uint32_t)(esp_timer_get_time() - loadMarkUs);
    if (paintUs != nullptr)
    {
        decLoadUs += loadUs;
        if (loadUs > decLoadMaxUs)
            decLoadMaxUs = loadUs;
        if (mvtBackend)
        {
            mvtReadUs += mvtRead;
            mvtInflateUs += mvtInflate;
            mvtTiles++;
        }
    }
    if (!data || (!mvtBackend && dataSize < NAV_TILE_HDR_SIZE))
    {
        tilePoolMissing[slot] = true;
        return false;
    }

    const int64_t decodeMarkUs = esp_timer_get_time();
    if (mvtBackend)
        decodeVectorFeaturesMvt(data, dataSize, 0, 0, zoom);
    else
        decodeVectorFeatures(data, dataSize, 0, 0, zoom, mapTileSize, mapTileSize);
    const uint32_t decodeUs = (uint32_t)(esp_timer_get_time() - decodeMarkUs);
    if (paintUs != nullptr)
    {
        decDecUs += decodeUs;
        if (mvtBackend)
            mvtDecodeUs += decodeUs;
    }
    tilePoolMissing[slot] = false;

    if ((uint32_t)featurePool.size() > featureTileMax)
        featureTileMax = (uint32_t)featurePool.size();
    for (uint8_t i = 0; i < 16; i++)
    {
        if ((uint32_t)layers[i].size() > layerTileMax[i])
            layerTileMax[i] = (uint32_t)layers[i].size();
        if ((uint32_t)layersCasing[i].size() > casingTileMax)
            casingTileMax = (uint32_t)layersCasing[i].size();
        if ((uint32_t)layersText[i].size() > textTileMax)
            textTileMax = (uint32_t)layersText[i].size();
    }

    tileLabels[slot].clear();
    uint8_t labelDrops = 0;
    for (uint8_t priority = 0; priority < 16; priority++)
    {
        for (uint16_t idx : layersText[priority])
        {
            const FeatureRef& feat = featurePool[idx];
            if (feat.payloadSize < 5)
                continue;
            const uint8_t textLen = feat.ptr[4];
            if (textLen == 0 || textLen >= 128)
                continue;
            if (5u + textLen > feat.payloadSize)
                continue;

            TileLabel label = {};
            int16_t tx = 0;
            int16_t ty = 0;
            memcpy(&tx, feat.ptr, 2);
            memcpy(&ty, feat.ptr + 2, 2);
            label.x = (int16_t)(tx >> 4);
            label.y = (int16_t)(ty >> 4);
            label.color = feat.color;
            label.width = feat.width;
            label.priority = priority;
            memcpy(label.text, feat.ptr + 5, textLen);
            label.text[textLen] = '\0';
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

    const int64_t paintMarkUs = esp_timer_get_time();
    for (int i = 0; i < 16; i++)
    {
        for (uint16_t idx : layers[i])
        {
            const FeatureRef& feat = featurePool[idx];
            if (feat.geomType == NavGeomType::Polygon)
                renderVectorPolygon(feat, tileDecodeSprite);
            else if (feat.geomType == NavGeomType::Point)
                renderVectorPoint(feat, tileDecodeSprite);
            else if (feat.geomType == NavGeomType::LineString)
                renderVectorLine(feat, tileDecodeSprite, feat.casing);
        }
        for (uint16_t idx : layersCasing[i])
            renderVectorLine(featurePool[idx], tileDecodeSprite, false);
    }
    const uint32_t paintTileUs = (uint32_t)(esp_timer_get_time() - paintMarkUs);
    if (paintUs != nullptr)
    {
        *paintUs += paintTileUs;
        if (mvtBackend)
            mvtPaintUs += paintTileUs;
    }
    return true;
}

/**
 * @brief Tells whether a grid tile can reach the viewport and is worth decoding.
 *
 * @details One criterion for the cold grid, the pan band and the composition, so none of
 *          them prepares a tile the others consider irrelevant. The viewport is 480x773 on
 *          a 5x5 grid of 256 px tiles, so two of the five columns never reach the window:
 *          they used to be decoded on every pan and thrown away on the next one.
 *          Deliberately conservative, with half a tile of slack, so a scroll offset that
 *          changed between the prefetch and the paint cannot cull a tile that ends up
 *          visible. A rotated view reaches tiles outside this rectangle; those are prepared
 *          by prefetchRotatedTile() and, if one is still missing, decoded by the composition
 *          on the frame it is first needed, so the rectangle is a preference and not a
 *          guarantee.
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
 * @details The band pans along a single axis, so the slack that admits the incoming row
 *          is only owed on that axis. Giving it to both widened the accepted rectangle to
 *          992 px on the 480 px viewport, which on a 5x5 grid admitted the whole incoming
 *          row: five decodes at ~31 ms each on every step, when only three columns can
 *          reach the window.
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
 * @brief Builds the grid-to-window mapping the tile composition paints with.
 *
 * @details One builder for the paint and for the prefetch: if they disagree on which tiles
 *          reach the window, one prepares a set the other never reads. Follow mode pivots on
 *          the GPS position, so the arrow stays on the same pixel; manual heading pivots on
 *          the centre of the grid; with neither, the mapping is a plain translation. The GPS
 *          anchor is measured from mapTlX/mapTlY, the same origin the tiles are keyed to, so
 *          a fix that has crossed into a tile the grid has not adopted yet still lands on the
 *          pixel of that grid instead of on the pixel of its own tile.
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
        uint16_t mapHeading = 0;
        #ifdef ENABLE_COMPASS
        {
            int sensorHeading = 0;
            if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, pdMS_TO_TICKS(5)) == pdTRUE)
            {
                sensorHeading = globalSensorData.heading;
                xSemaphoreGive(sensorMutex);
            }
            mapHeading = mapSet.mapRotationComp ? (uint16_t)sensorHeading : gpsSnap.heading;
        }
        #else
            mapHeading = gpsSnap.heading;
        #endif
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
 * @details Projects the four corners of the tile through the same rotation the paint uses
 *          and keeps the tile when its bounding box touches the window. Conservative, like
 *          the rectangle test: a tile that only grazes the window is still prepared rather
 *          than discovered by the paint, inside the frame, at the price of a decode.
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
 * @brief Draws the vector map labels over the composed viewport.
 *
 * @details Each label keeps its tile-local anchor and style. The pass walks the resident
 *          tiles in priority order and maps every anchor through the same ViewXform as the
 *          tiles, so a label is no longer clipped by a tile joint. Collision stays global
 *          in viewport coordinates. With a rotated view the label is rasterised in a small
 *          PSRAM scratch and rotated around its anchor; if the scratch does not fit, it is
 *          drawn upright instead. The scratch is keyed with a neutral colour, so the
 *          antialiased glyph edges do not pick up a coloured fringe.
 *
 * @param view Grid-to-window mapping used by the composition.
 */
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
 * @brief Tells whether a label box overlaps one already placed in this pass.
 *
 * @param boxX Left edge of the label box.
 * @param boxY Top edge of the label box.
 * @param boxW Width of the label box.
 * @param boxH Height of the label box.
 * @return True when the box collides with a placed label.
 */
bool Maps::labelCollides(int16_t boxX, int16_t boxY, int16_t boxW, int16_t boxH) const
{
    const int pad = 4;
    for (const auto& placed : placedLabelsCache)
    {
        if (boxX - pad < placed.x + placed.w && boxX + boxW + pad > placed.x &&
            boxY - pad < placed.y + placed.h && boxY + boxH + pad > placed.y)
            return true;
    }
    return false;
}

void Maps::drawTileLabels(const ViewXform& view)
{
    if (!isNavTiled())
        return;
    if (Maps::fontData == nullptr)
        Maps::loadMapFont();
    if (Maps::fontData == nullptr)
        return;
    if (mapSprite.getBuffer() == nullptr)
        return;

    placedLabelsCache.clear();
    const float angleDeg = view.rotate ?
                           atan2f(view.sinA, view.cosA) * 180.0f / (float)M_PI : 0.0f;

    forEachTileLabel([&](TileLabel& label, int16_t gx, int16_t gy)
    {
        int16_t vx = 0;
        int16_t vy = 0;
        const int16_t cx = (int16_t)(gx * mapTileSize + label.x);
        const int16_t cy = (int16_t)(gy * mapTileSize + label.y);
        viewPoint(&view, cx, cy, vx, vy);

        const float scale = (label.width == 0) ? 1.0f : (label.width == 1) ? 1.2f : 1.5f;
        mapSprite.setTextSize(scale);
        int tw = label.textW;
        int th = label.textH;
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
        if (tw <= 0 || th <= 0)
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

        if (boxX + boxW < 0 || boxX >= (int16_t)mapScrWidth ||
            boxY + boxH < 0 || boxY >= (int16_t)mapScrHeight)
            return;
        if (labelCollides(boxX, boxY, boxW, boxH))
            return;

        if (rotated)
        {
            const uint16_t luma = (uint16_t)(((label.color >> 11) & 0x1F) * 77 +
                                             ((label.color >> 5) & 0x3F) * 150 +
                                             (label.color & 0x1F) * 29);
            const uint16_t labelKey = (luma > 6368) ? TFT_BLACK : TFT_WHITE;
            labelSprite.setBuffer(labelSpriteBuf, (int16_t)tw, (int16_t)th, 16);
            labelSprite.fillSprite(labelKey);
            labelSprite.setTextSize(scale);
            labelSprite.setTextColor(label.color, labelKey);
            labelSprite.setTextDatum(lgfx::top_left);
            labelSprite.drawString(label.text, 0, 0);
            labelSprite.setPivot(tw / 2, th);
            mapSprite.setPivot(vx, vy);
            labelSprite.pushRotated(&mapSprite, angleDeg, labelKey);
        }
        else
        {
            mapSprite.setTextColor(label.color);
            mapSprite.setTextDatum(lgfx::top_center);
            mapSprite.drawString(label.text, vx, (int16_t)(vy - th));
        }

        if (placedLabelsCache.size() < placedLabelsCache.capacity())
            placedLabelsCache.push_back({boxX, boxY, boxW, boxH});
    });

    mapSprite.setTextDatum(lgfx::top_left);
}

/**
 * @brief Paints the viewport from the tile pool.
 *
 * @details Replaces the grid canvas for the raster backend and for the tiled vector map: the viewport
 *          buffer is painted from the pool slots, by a row copy per tile when the view is
 *          straight and by one inverse-mapped pass over the window when it is rotated. Runs
 *          wherever the composition already ran (GUI thread on ESP32-P4, render task on
 *          ESP32-S3), under the map mutex, and draws the track and the waypoint on top with
 *          the same mapping so they land on the same pixels as before.
 */
void Maps::composeTileViewport()
{
    const int16_t scrW = (int16_t)mapScrWidth;
    const int16_t scrH = (int16_t)mapScrHeight;

    ViewXform view;
    buildViewXform(view);

    if (view.rotate)
        composeTileRotated(view);
    else
    {
        mapSprite.fillSprite(TFT_WHITE);
        uint16_t* const dst = static_cast<uint16_t*>(mapSprite.getBuffer());
        const int32_t tlX = (int32_t)mapTlX;
        const int32_t tlY = (int32_t)mapTlY;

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
                    continue;

                if (tilePoolMissing[slot])
                {
                    if (isNavTiled())
                        continue;
                    mapSprite.fillRect(dx, dy, mapTileSize, mapTileSize, TFT_BLACK);
                    mapSprite.drawPngFile(noMapFile, dx + mapTileSize / 2 - 50,
                                          dy + mapTileSize / 2 - 50);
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
}

/**
 * @brief Steps along a fixed-point axis before it leaves the 256 px cell it is in.
 *
 * @details The sampling advances each axis by a constant in 1/65536 of a pixel, so the
 *          distance to the next tile boundary is arithmetic and not a comparison per sample.
 *          That is what lets the inner loop run without looking up the tile on every pixel.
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
 * @details Replaces the affine LovyanGFX applied per tile. Rendered in place, a rotated
 *          grid cost fifteen `pushImageRotateZoom()` calls per frame, each with its own
 *          matrix, eight integer divisions per destination row and a per-pixel copy through
 *          a function pointer into a PSRAM sprite; the same pixels are cheaper to visit
 *          once. Here every destination pixel is mapped back to grid coordinates with a
 *          fixed-point step, and the tile that owns it is read straight from the pool, with
 *          nearest neighbour, which is what the affine did by truncating the source
 *          coordinates. What the grid does not cover is painted in the same pass, so the
 *          caller does not clear the viewport first.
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

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            if (!tileReachesRotated(view, gx, gy))
                continue;

            const int8_t slot = tileSlot((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), zoomLevel, true);
            if (slot < 0 || tilePoolMissing[slot])
                continue;
            cell[gy * tilesGrid + gx] = reinterpret_cast<const uint16_t*>(tilePixels(slot));
        }
    }

    const int32_t cosQ = (int32_t)lroundf(view.cosA * 65536.0f);
    const int32_t sinQ = (int32_t)lroundf(view.sinA * 65536.0f);
    const int32_t pivotQx = (int32_t)lroundf(view.pivX * 65536.0f);
    const int32_t pivotQy = (int32_t)lroundf(view.pivY * 65536.0f);
    const int32_t centreQx = (cosQ + sinQ) / 2;
    const int32_t centreQy = (cosQ - sinQ) / 2;

    const uint16_t paper = (uint16_t)TFT_WHITE;

    for (int16_t y = 0; y < scrH; y++)
    {
        const int32_t sy = (int32_t)y - halfH;
        int32_t gx = pivotQx - cosQ * halfW + centreQx + sinQ * sy;
        int32_t gy = pivotQy + sinQ * halfW + centreQy + cosQ * sy;
        uint16_t* const row = dst + (size_t)y * (size_t)scrW;
        int16_t x = 0;

        while (x < scrW)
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

            int32_t run = scrW - x;
            const int32_t runX = tileRunToBoundary(gx, cosQ, 256 << 16);
            const int32_t runY = tileRunToBoundary(gy, -sinQ, 256 << 16);
            if (runX < run)
                run = runX;
            if (runY < run)
                run = runY;
            if (run <= 0)
                run = 1;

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

/**
 * @brief Decodes the nearest missing tile under a rotated viewport, off the paint.
 *
 * @details The axis band follows the grid, but a rotated window reads tiles no axis band
 *          ever enters: the footprint is the window turned around the pivot. Those tiles used
 *          to be filled by the composition, inside the frame, one fill each, which is most of
 *          what "the rotation is slow" was. One tile per idle call, nearest to the pivot
 *          first, so a heading that moves two degrees at a time is always ahead of the paint
 *          and the window never waits.
 *
 * @param view Rotation the paint is using.
 * @return True when a tile was prepared.
 */
bool Maps::prefetchRotatedTile(const ViewXform& view)
{
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(20)) != pdTRUE)
        return false;

    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;
    int bestGx = -1;
    int bestGy = -1;
    int32_t bestDist = INT32_MAX;

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            const uint32_t tileX = (uint32_t)(tlX + gx);
            const uint32_t tileY = (uint32_t)(tlY + gy);
            if (!tileReachesRotated(view, gx, gy))
                continue;
            if (tileSlot(tileX, tileY, zoomLevel, false) >= 0)
                continue;
            const float centreX = (float)(gx * mapTileSize + mapTileSize / 2);
            const float centreY = (float)(gy * mapTileSize + mapTileSize / 2);
            const float dx = centreX - view.pivX;
            const float dy = centreY - view.pivY;
            const int32_t dist = (int32_t)(dx * dx + dy * dy);
            if (dist < bestDist)
            {
                bestDist = dist;
                bestGx = gx;
                bestGy = gy;
            }
        }
    }

    const bool staged = (bestGx >= 0) &&
                        stageTile((uint32_t)(tlX + bestGx), (uint32_t)(tlY + bestGy), zoomLevel);

    xSemaphoreGiveRecursive(mapMutex);
    return staged;
}

/**
 * @brief Predictively fills the next tile in the pool.
 *
 * @details Runs only when the render queue is empty. With a rotated view it prepares the
 *          nearest tile of the footprint the rotation reads; straight, it prepares the
 *          leading edge tile of the next grid (Chebyshev radius tilesGrid/2 + 1) in the
 *          movement direction (GPS heading while following, drag velocity otherwise), so
 *          the next scroll crossing paints it from PSRAM instead of reading it from SD.
 *          In the 3D perspective the pool holds exactly the grid the pass samples, so the
 *          leading edge of the next one would evict a cell and force a storage read on the
 *          very next pass, every pass; the prefetch stands down while the 3D cache is
 *          active and a tile crossing is paid once, inside the pass that needs it.
 */
void Maps::prefetchTile()
{
    if (mapSet.vectorMap && !isNavTiled())
        return;
    if (use3DCache)
        return;
    if (!isMapFound || pendingTilesNotEmpty)
        return;

    ViewXform view;
    const bool rotated = buildViewXform(view);
    if (rotated && prefetchRotatedTile(view))
        return;

    float dirTileX = 0.0f;
    float dirTileY = 0.0f;
    uint32_t centerTileX;
    uint32_t centerTileY;

    if (Maps::followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        if (gpsSnap.speed < PREFETCH_MIN_SPEED_KMH)
            return;
        const float rad = gpsSnap.heading * (float)M_PI / 180.0f;
        dirTileX = sinf(rad);
        dirTileY = -cosf(rad);
        centerTileX = lon2tilex(gpsSnap.longitude, zoomLevel);
        centerTileY = lat2tiley(gpsSnap.latitude, zoomLevel);
    }
    else
    {
        if (fabsf(velocityX) < PREFETCH_MIN_DRAG_VELOCITY && fabsf(velocityY) < PREFETCH_MIN_DRAG_VELOCITY)
            return;
        dirTileX = velocityX;
        dirTileY = velocityY;
        centerTileX = currentMapTile.tilex;
        centerTileY = currentMapTile.tiley;
    }

    const int32_t radius = (int32_t)tilesGrid / 2 + 1;
    const int32_t stepX = (dirTileX > 0.0f) ? radius : ((dirTileX < 0.0f) ? -radius : 0);
    const int32_t stepY = (dirTileY > 0.0f) ? radius : ((dirTileY < 0.0f) ? -radius : 0);
    if (stepX == 0 && stepY == 0)
        return;

    const uint32_t maxIdx = (uint32_t(1u) << zoomLevel) - 1u;
    const int64_t txi = (int64_t)centerTileX + stepX;
    const int64_t tyi = (int64_t)centerTileY + stepY;
    const uint32_t targetX = (uint32_t)std::min<int64_t>(std::max<int64_t>(txi, 0), maxIdx);
    const uint32_t targetY = (uint32_t)std::min<int64_t>(std::max<int64_t>(tyi, 0), maxIdx);

    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    if (tileSlot(targetX, targetY, zoomLevel, false) < 0)
        stageTile(targetX, targetY, zoomLevel);

    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Composes the tile sprite into the viewport buffer in the render task.
 *
 * @details Runs in the render task (core 0) under the map mutex, only on
 *          ESP32-S3. Rotates or crops mapTempSprite into mapSprite depending
 *          on the active mode (GPS follow, manual heading or 3D perspective).
 *          The GUI only invalidates the LVGL image once MAP_EVENT_DONE is set,
 *          so the CPU-heavy composition no longer blocks the UI thread. On
 *          ESP32-P4 composition stays on the GUI thread inside displayMap().
 */
void Maps::composeMap()
{
    const bool poolView = isNavTiled() && !use3DCache;
    if (!mapSet.vectorMap || poolView ||
        (mapTempSprite.getBuffer() == nullptr && !use3DCache))
    {
        composeTileViewport();
        return;
    }

    if (Maps::followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();

        uint16_t mapHeading = 0;
        #ifdef ENABLE_COMPASS
        {
            int sensorHeading = 0;
            if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, pdMS_TO_TICKS(5)) == pdTRUE)
            {
                sensorHeading = globalSensorData.heading;
                xSemaphoreGive(sensorMutex);
            }
            mapHeading = mapSet.mapRotationComp ? (uint16_t)sensorHeading : gpsSnap.heading;
        }
        #else
            mapHeading = gpsSnap.heading;
        #endif

        const float lat = gpsSnap.latitude;
        const float lon = gpsSnap.longitude;
        Maps::navArrowPosition = Maps::gpsGridPosition(lon, lat);

        if (use3DCache)
            apply3DPerspective(mapHeading);
        else
        {
            Maps::mapTempSprite.setPivot(Maps::navArrowPosition.posX,
                                         Maps::navArrowPosition.posY);
            Maps::mapSprite.setPivot(mapScrWidth / 2, mapScrHeight / 2);
            Maps::mapTempSprite.pushRotated(&mapSprite, 360 - mapHeading);
        }
    }
    else
    {
        if (mapTempSprite.getBuffer() == nullptr)
            composeTileViewport();
        else if (manualHeading != 0.0f)
        {
            int16_t pivX = tileWidth  / 2 + displayOffsetX;
            int16_t pivY = tileHeight / 2 + displayOffsetY;
            Maps::mapTempSprite.setPivot(pivX, pivY);
            Maps::mapSprite.setPivot(mapScrWidth / 2, mapScrHeight / 2);
            Maps::mapTempSprite.pushRotated(&mapSprite, 360.0f - manualHeading);
        }
        else
        {
            int16_t cropX = (tileWidth  - mapScrWidth)  / 2 + displayOffsetX;
            int16_t cropY = (tileHeight - mapScrHeight) / 2 + displayOffsetY;
            mapTempSprite.pushSprite(&mapSprite, -cropX, -cropY);
        }
    }
}
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(EXTRA_LARGE_SCREEN)

/**
 * @brief Copies the visible map window into the panel canvas with a staged row copy.
 *
 * @details The sprite to sprite blit leaves the fast memcpy path whenever the
 *          destination buffer comes from PSRAM and falls back to a per-pixel
 *          conversion loop, which costs about 57 ns per pixel on every board
 *          (22 ms for the 800x480 window) and does not fit the GUI budget. This
 *          copies the cropped window row by row through a small internal RAM
 *          staging buffer, the same pattern LovyanGFX uses for PSRAM surfaces,
 *          so each row is a plain memcpy and the stored byte order is kept as
 *          is. Pixels outside the rasterized grid are left untouched, matching
 *          the clipping of the blit it replaces.
 *
 * @param viewOffsetX Horizontal display offset inside the grid.
 * @param viewOffsetY Vertical display offset inside the grid.
 * @return true when the window was copied.
 */
bool Maps::composeCropStaged(int16_t viewOffsetX, int16_t viewOffsetY)
{
    uint8_t* src = (mapSet.vectorMap && mapDisplayBuf != nullptr) ? mapDisplayBuf :
                   static_cast<uint8_t*>(mapTempSprite.getBuffer());
    uint8_t* dst = static_cast<uint8_t*>(mapSprite.getBuffer());
    if (src == nullptr || dst == nullptr)
        return false;

    const int32_t gridW = (int32_t)tileWidth;
    const int32_t gridH = (int32_t)tileHeight;
    const int32_t scrW = (int32_t)mapScrWidth;
    const int32_t scrH = (int32_t)mapScrHeight;
    const int32_t srcX = (gridW - scrW) / 2 + viewOffsetX;
    const int32_t srcY = (gridH - scrH) / 2 + viewOffsetY;

    const int32_t firstCol = (srcX < 0) ? -srcX : 0;
    const int32_t lastCol = (srcX + scrW > gridW) ? (gridW - srcX) : scrW;
    const int32_t firstRow = (srcY < 0) ? -srcY : 0;
    const int32_t lastRow = (srcY + scrH > gridH) ? (gridH - srcY) : scrH;
    if (firstCol >= lastCol || firstRow >= lastRow)
        return false;

    const size_t rowBytes = (size_t)(lastCol - firstCol) * 2;
    static uint8_t* stage = nullptr;
    static size_t stageSize = 0;
    if (rowBytes > stageSize)
    {
        if (stage != nullptr)
            heap_caps_free(stage);
        stage = static_cast<uint8_t*>(heap_caps_malloc(rowBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        stageSize = (stage != nullptr) ? rowBytes : 0;
    }
    if (stage == nullptr)
        return false;

    for (int32_t row = firstRow; row < lastRow; row++)
    {
        const uint8_t* srcRow = src + ((size_t)(srcY + row) * (size_t)gridW + (size_t)(srcX + firstCol)) * 2;
        uint8_t* dstRow = dst + ((size_t)row * (size_t)scrW + (size_t)firstCol) * 2;
        memcpy(stage, srcRow, rowBytes);
        memcpy(dstRow, stage, rowBytes);
    }

    return true;
}
#endif

/**
 * @brief Draws the initial placeholder frame until the map is found.
 *
 * @details While no GPS fix is available, pushes mapTempSprite into mapSprite
 *          once. On ESP32-S3 the composition runs in the render task via
 *          composeMap() and displayMap() is a no-op. On ESP32-P4 the compose
 *          stays on the GUI thread to avoid the handshake latency: this method
 *          applies the full rotation / perspective / crop transform under the
 *          map mutex, with hysteresis when nothing changed. The raster backend
 *          hands the frame to composeTileViewport(), which paints the tiles and
 *          the track straight into the viewport buffer (no grid canvas).
 */
void Maps::displayMap()
{
    if (!Maps::isMapFound)
    {
        if (Maps::mapTempSprite.getBuffer() != nullptr)
            Maps::mapTempSprite.pushSprite(&mapSprite, 0, 0);
        else
            Maps::mapSprite.fillSprite(TFT_WHITE);
        return;
    }
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return;

    mapCanvasParent()->startWrite();

    const bool poolView = isNavTiled() && !use3DCache;
    if (!mapSet.vectorMap || poolView ||
        (mapTempSprite.getBuffer() == nullptr && !use3DCache))
    {
        const int64_t guiFrameMarkUs = esp_timer_get_time();
        guiFrames++;
        guiFrameActive = true;
        composeTileViewport();
        guiFrameActive = false;
        guiFrameUs += (uint32_t)(esp_timer_get_time() - guiFrameMarkUs);
        Maps::redrawMap = false;
        mapCanvasParent()->endWrite();
        xSemaphoreGiveRecursive(mapMutex);
        return;
    }

    if (Maps::followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();

        uint16_t mapHeading = 0;
        #ifdef ENABLE_COMPASS
        {
            int sensorHeading = 0;
            if (sensorMutex != NULL && xSemaphoreTake(sensorMutex, pdMS_TO_TICKS(5)) == pdTRUE)
            {
                sensorHeading = globalSensorData.heading;
                xSemaphoreGive(sensorMutex);
            }
            mapHeading = mapSet.mapRotationComp ? (uint16_t)sensorHeading : gpsSnap.heading;
        }
        #else
            mapHeading = gpsSnap.heading;
        #endif

        const float lat = gpsSnap.latitude;
        const float lon = gpsSnap.longitude;
        Maps::navArrowPosition = Maps::gpsGridPosition(lon, lat);

        if (!Maps::redrawMap)
        {
            if (mapHeading == lastRenderedHeading &&
                navArrowPosition.posX == lastRenderedArrowPos.posX &&
                navArrowPosition.posY == lastRenderedArrowPos.posY)
            {
                mapCanvasParent()->endWrite();
                xSemaphoreGiveRecursive(mapMutex);
                return;
            }
        }
        lastRenderedHeading = mapHeading;
        lastRenderedArrowPos = navArrowPosition;

        if (use3DCache)
            apply3DPerspective(mapHeading);
        else
        {
            Maps::mapTempSprite.setPivot(Maps::navArrowPosition.posX,
                                         Maps::navArrowPosition.posY);
            Maps::mapSprite.setPivot(mapScrWidth / 2, mapScrHeight / 2);
            Maps::mapTempSprite.pushRotated(&mapSprite, 360 - mapHeading);
        }
    }
    else if (mapTempSprite.getBuffer() == nullptr)
        composeTileViewport();
    else
    {
        if (!Maps::redrawMap)
        {
            if (displayOffsetX == lastRenderedDisplayOffsetX &&
                displayOffsetY == lastRenderedDisplayOffsetY &&
                manualHeading  == lastRenderedManualHeading)
            {
                mapCanvasParent()->endWrite();
                xSemaphoreGiveRecursive(mapMutex);
                return;
            }
        }
        lastRenderedDisplayOffsetX  = displayOffsetX;
        lastRenderedDisplayOffsetY  = displayOffsetY;
        lastRenderedManualHeading   = manualHeading;

        if (manualHeading != 0.0f)
        {
            int16_t pivX = tileWidth  / 2 + displayOffsetX;
            int16_t pivY = tileHeight / 2 + displayOffsetY;
            Maps::mapTempSprite.setPivot(pivX, pivY);
            Maps::mapSprite.setPivot(mapScrWidth / 2, mapScrHeight / 2);
            Maps::mapTempSprite.pushRotated(&mapSprite, 360.0f - manualHeading);
        }
        else
        {
#if defined(EXTRA_LARGE_SCREEN)
            if (!composeCropStaged(displayOffsetX, displayOffsetY))
            {
                int16_t cropX = (tileWidth  - mapScrWidth)  / 2 + displayOffsetX;
                int16_t cropY = (tileHeight - mapScrHeight) / 2 + displayOffsetY;
                mapTempSprite.pushSprite(&mapSprite, -cropX, -cropY);
            }
#else
            int16_t cropX = (tileWidth  - mapScrWidth)  / 2 + displayOffsetX;
            int16_t cropY = (tileHeight - mapScrHeight) / 2 + displayOffsetY;
            mapTempSprite.pushSprite(&mapSprite, -cropX, -cropY);
#endif
        }
    }

    Maps::redrawMap = false;
    mapCanvasParent()->endWrite();
    xSemaphoreGiveRecursive(mapMutex);
#endif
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
 * @brief Tells whether the selected settings give the map a grid canvas.
 *
 * @details No backend samples the canvas any more. The native pack and the MVT both compose
 *          the viewport from the tile pool, in 2D and in pseudo-3D, so the canvas keeps only
 *          the removal left for the closing step. The creation in initMap() goes through this
 *          predicate, so an empty answer is all it takes to stop allocating it.
 *
 * @return Always false: no backend needs the grid canvas.
 */
bool Maps::canvasBackendSelected() const
{
    return false;
}

/**
 * @brief Tells whether the vector map paints into the tile pool instead of the grid canvas.
 *
 * @details The pool is the only path of the vector map, in 2D and in pseudo-3D, for the native
 *          pack and for the MVT alike, so the result of the allocation is the whole
 *          decision: a pool that does not fit leaves the window empty instead of taking a
 *          canvas path no backend owns. The gate on vectorBackendOpen keeps the first
 *          enqueue from being filtered by the tile path before the packs of the zoom are
 *          chosen, which is what an MVT view needs to fill its whole grid.
 *
 * @return True when the tiled vector map path is active.
 */
bool Maps::isNavTiled() const
{
    return mapSet.vectorMap && vectorBackendOpen && tilePoolReady;
}

void Maps::update3DCache()
{
    const bool was3D = use3DCache;
    use3DCache = mapSet.map3D && mapSet.vectorMap && isNavActive() && !scrolling;
    if (use3DCache && !was3D)
        skyPainted = false;
}

/**
 * @brief Tells whether the cached perspective cell table still belongs to this grid.
 *
 * @details Only the table header is compared, so the pass decides in a handful of
 *          instructions whether it has to resolve the grid again. The pool buffer is part
 *          of the header because a reallocated pool moves every tile address.
 *
 * @param tlX Tile column of the grid origin.
 * @param tlY Tile row of the grid origin.
 * @return True when the cached pointers address this grid and this pool.
 */
bool Maps::p3dCellTableMatches(int32_t tlX, int32_t tlY) const
{
    return p3dCellValid && p3dCellBuf == static_cast<const uint8_t*>(tilePoolBuf) &&
           p3dCellOriginX == tlX && p3dCellOriginY == tlY && p3dCellZoom == zoomLevel;
}

/**
 * @brief Tells whether every cached slot still holds the tile the table claims.
 *
 * @details The pool is shared with the pan staging and with the composition of the other
 *          backends, so a slot can be taken by another tile while the grid origin stays
 *          put; the keys are compared before the table is trusted for another pass. A slot
 *          whose fill failed is not a tile either, so it rejects the table as well.
 *
 * @return True when the table is complete and every key matches.
 */
bool Maps::p3dCellTableHoldsKeys() const
{
    if (p3dCellGap)
        return false;

    for (int gy = 0; gy < tilesGrid; gy++)
    {
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            const int index = gy * tilesGrid + gx;
            const int8_t slot = p3dCellSlot[index];
            if (slot < 0 || tilePoolMissing[slot])
                return false;
            if (tilePoolKey[slot] != p3dCellKey[index])
                return false;
        }
    }

    return true;
}

/**
 * @brief Resolves the pool tile of every grid cell into the perspective cell table.
 *
 * @details One lookup per cell with the producer of the active backend, keeping the slot,
 *          the tile address and the pool key of each one. A cell whose tile the archive
 *          does not have is left empty and flags a gap, so the next pass tries the grid
 *          again instead of drawing the hole forever. The pool is the size of the grid, so
 *          a fill can evict a slot an earlier cell already resolved; the resolved cells are
 *          compared against the pool once the pass is complete and the stale ones are
 *          resolved again before the table is handed out.
 *
 * @param tlX Tile column of the grid origin.
 * @param tlY Tile row of the grid origin.
 */
void Maps::build3DCellTable(int32_t tlX, int32_t tlY)
{
    const uint8_t zoom = (uint8_t)zoomLevel;

    p3dCellBuf = static_cast<const uint8_t*>(tilePoolBuf);
    p3dCellOriginX = tlX;
    p3dCellOriginY = tlY;
    p3dCellZoom = zoom;
    p3dCellGap = false;

    auto resolveCell = [&](int index, int gx, int gy)
    {
        const uint32_t tileX = (uint32_t)(tlX + gx);
        const uint32_t tileY = (uint32_t)(tlY + gy);
        const int8_t slot = tileSlot(tileX, tileY, zoom, true);

        p3dCellPtr[index] = nullptr;
        p3dCellSlot[index] = -1;
        p3dCellKey[index] = 0;

        if (slot < 0 || tilePoolMissing[slot])
        {
            p3dCellGap = true;
            return;
        }

        p3dCellPtr[index] = tilePixels(slot);
        p3dCellSlot[index] = slot;
        p3dCellKey[index] = tilePoolKeyOf(tileX, tileY, zoom);
    };

    for (int gy = 0; gy < tilesGrid; gy++)
        for (int gx = 0; gx < tilesGrid; gx++)
            resolveCell(gy * tilesGrid + gx, gx, gy);

    for (int round = 0; round < 2; round++)
    {
        bool stale = false;
        for (int gy = 0; gy < tilesGrid; gy++)
        {
            for (int gx = 0; gx < tilesGrid; gx++)
            {
                const int index = gy * tilesGrid + gx;
                const int8_t slot = p3dCellSlot[index];
                if (slot < 0)
                    continue;
                if (tilePoolKey[slot] == p3dCellKey[index] && !tilePoolMissing[slot])
                    continue;

                stale = true;
                resolveCell(index, gx, gy);
            }
        }
        if (!stale)
            break;
    }

    p3dCellValid = true;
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

    float t = 1.0f;
    if (v > 0.001f || v < -0.001f)
    {
        const float disc = view.depth * view.depth + 4.0f * view.depth * v;
        if (disc < 0.0f)
            return false;
        t = (-view.depth + sqrtf(disc)) / (2.0f * v);
    }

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
    p3dPieces++;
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
 * @details The mapping is not a homography: the segment is clipped against the near plane and
 *          split into points of a few pixels, which feed the caller's ribbon.
 *
 * @param view Mapping of the pass.
 * @param x0   Ground start X in grid-canvas coordinates.
 * @param y0   Ground start Y in grid-canvas coordinates.
 * @param x1   Ground end X in grid-canvas coordinates.
 * @param y1   Ground end Y in grid-canvas coordinates.
 */
void Maps::draw3DGroundLine(const P3DView& view, float x0, float y0, float x1, float y1)
{
    const float nearDepth = -view.depth * 0.249f;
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

    const int16_t bandTop = view.clipTop;
    const int16_t iconTop = (int16_t)(vy - 8);
    if (iconTop + 16 <= bandTop)
        return;
    if (iconTop >= bandTop)
    {
        mapSprite.pushImage(vx - 8, iconTop, 16, 16, (uint16_t *)waypoint, TFT_BLACK);
        return;
    }

    const int16_t rowOffset = (int16_t)(bandTop - iconTop);
    mapSprite.pushImage(vx - 8, bandTop, 16, (int16_t)(16 - rowOffset),
                        (uint16_t *)(waypoint + rowOffset * 32), TFT_BLACK);
}

/**
 * @brief Draws the tile labels over the pseudo-3D viewport.
 *
 * @details Same anchors as the 2D pass, projected, upright and resolved against
 *          placedLabelsCache. One whose box reaches the sky band is dropped.
 *
 * @param view Mapping of the pass.
 */
void Maps::draw3DTileLabels(const P3DView& view)
{
    if (Maps::fontData == nullptr)
        Maps::loadMapFont();
    if (Maps::fontData == nullptr)
        return;
    if (view.buffer == nullptr)
        return;

    placedLabelsCache.clear();
    const int16_t bandTop = view.clipTop;

    forEachTileLabel([&](TileLabel& label, int16_t gx, int16_t gy)
    {
        int16_t vx = 0;
        int16_t vy = 0;
        float anchorScale = 0.0f;
        const float cx = (float)(gx * mapTileSize + label.x);
        const float cy = (float)(gy * mapTileSize + label.y);
        if (!project3DPoint(view, cx, cy, vx, vy, anchorScale))
            return;

        const float textScale = (label.width == 0) ? 1.0f : (label.width == 1) ? 1.2f : 1.5f;
        mapSprite.setTextSize(textScale);
        int tw = label.textW;
        int th = label.textH;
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
        if (tw <= 0 || th <= 0)
            return;

        const int16_t boxX = (int16_t)(vx - tw / 2);
        const int16_t boxY = (int16_t)(vy - th);
        if (boxY < bandTop || boxY >= (int16_t)mapScrHeight)
            return;
        if (boxX + tw < 0 || boxX >= (int16_t)mapScrWidth)
            return;
        if (labelCollides(boxX, boxY, (int16_t)tw, (int16_t)th))
            return;

        mapSprite.setTextColor(label.color);
        mapSprite.setTextDatum(lgfx::top_center);
        mapSprite.drawString(label.text, vx, boxY);
        p3dLabels++;

        if (placedLabelsCache.size() < placedLabelsCache.capacity())
            placedLabelsCache.push_back({boxX, boxY, (int16_t)tw, (int16_t)th});
    });

    mapSprite.setTextDatum(lgfx::top_left);
}

/**
 * @brief Applies a perspective scanline transform from the map surface to mapSprite.
 *
 * @details Samples the grid canvas when the backend owns one and the resident pool tiles
 *          otherwise, applying heading rotation and perspective projection in a single
 *          scanline pass and writing directly into mapSprite (the viewport buffer). The GPS
 *          position is placed at the lower third of the viewport. For each output scanline Y,
 *          the corresponding ground-plane Y is computed via inverse perspective, then each
 *          pixel X is sampled by rotating back from heading-up screen space to tile space.
 *          The pool path keeps the pointer of the tile under the last sample and only goes
 *          back to the cell table when the sample crosses into another one. The sky is a
 *          constant band above a fixed horizon, so it is painted once when the pass enters
 *          3D and left alone while the viewport keeps its size. `clipTop` is the first row the
 *          pass has map for, and the overlays stop there so nothing floats over that band.
 *          The tile pointers are kept in a table built once per grid origin: the pass checks
 *          it and copies it, and the grid is resolved again when the origin, the zoom or the
 *          pool moves, or when a slot no longer holds the tile it did.
 *
 * @param heading  Current map heading in degrees (0 = north up, 90 = east up).
 */
void Maps::apply3DPerspective(uint16_t heading)
{
    uint16_t* dst = static_cast<uint16_t*>(mapSprite.getBuffer());
    if (dst == nullptr)
        return;

    const int64_t p3dStartUs = esp_timer_get_time();
    const uint16_t* src = reinterpret_cast<const uint16_t*>(mapTempSprite.getBuffer());
    const int srcW = (int)tileWidth;
    const int srcH = (int)tileHeight;
    const int dstW = (int)mapScrWidth;
    const int dstH = (int)mapScrHeight;
    const int dstStride = (int)(mapSprite.bufferLength() / (mapScrHeight * 2));
    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;

    const uint8_t* cell[TILE_POOL_MAX_SLOTS] = {};
    const int64_t cellsMarkUs = esp_timer_get_time();
    if (src == nullptr)
    {
        if (!p3dCellTableMatches(tlX, tlY) || !p3dCellTableHoldsKeys())
            build3DCellTable(tlX, tlY);
        for (int i = 0; i < tilesGrid * tilesGrid; i++)
            cell[i] = p3dCellPtr[i];
    }
    const uint32_t cellsUs = (uint32_t)(esp_timer_get_time() - cellsMarkUs);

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

    const int64_t loopStartUs = esp_timer_get_time();
    for (int y = 0; y < dstH; y++)
    {
        uint16_t* dstRow = dst + y * dstStride;

        if (y <= horizonScreenY)
        {
            if (!skyPainted)
            {
                for (int x = 0; x < dstW; x++)
                    dstRow[x] = skyColor;
            }
            continue;
        }

        float t = static_cast<float>(y - horizonScreenY) * invSpan;

        const float invScale = tiltCos / t;

        float srcRelY = (focalLength * invScale) * (1.0f - t) / t;

        const float dsxF = invScale * cosH;
        const float dsyF = invScale * sinH;

        const float sxStart = static_cast<float>(gpsTileX) + (-halfW * invScale) * cosH + srcRelY * sinH;
        const float syStart = static_cast<float>(gpsTileY) - ((halfW * invScale) * sinH + srcRelY * cosH);

        if (firstTerrainRow < 0 && src == nullptr)
        {
            const float centreSx = sxStart + dsxF * halfW;
            const float centreSy = syStart + dsyF * halfW;
            if (centreSx >= 0.0f && centreSx < poolEdge && centreSy >= 0.0f && centreSy < poolEdge)
                firstTerrainRow = y;
        }

        const float CLAMP = 30000.0f;
        float sxC = fmaxf(-CLAMP, fminf(CLAMP, sxStart));
        float syC = fmaxf(-CLAMP, fminf(CLAMP, syStart));

        int32_t sxFix = static_cast<int32_t>(sxC * 65536.0f);
        int32_t syFix = static_cast<int32_t>(syC * 65536.0f);
        const int32_t dsxFix = static_cast<int32_t>(dsxF * 65536.0f);
        const int32_t dsyFix = static_cast<int32_t>(dsyF * 65536.0f);

        if (src != nullptr)
        {
            for (int x = 0; x < dstW; x++)
            {
                const int sx = sxFix >> 16;
                const int sy = syFix >> 16;

                if ((uint32_t)sx < (uint32_t)srcW && (uint32_t)sy < (uint32_t)srcH)
                    dstRow[x] = src[sy * srcW + sx];
                else
                    dstRow[x] = skyColor;

                sxFix += dsxFix;
                syFix += dsyFix;
            }
            continue;
        }

        const uint16_t* tilePx = nullptr;
        int32_t tileIdx = -1;
        for (int x = 0; x < dstW; x++)
        {
            const int32_t px = sxFix >> 16;
            const int32_t py = syFix >> 16;
            if ((uint32_t)px >= (uint32_t)srcW || (uint32_t)py >= (uint32_t)srcH)
            {
                dstRow[x] = skyColor;
                sxFix += dsxFix;
                syFix += dsyFix;
                continue;
            }

            const int32_t idx = (py >> 8) * tilesGrid + (px >> 8);
            if (idx != tileIdx)
            {
                tileIdx = idx;
                const uint8_t* const slot = cell[idx];
                tilePx = (slot != nullptr) ? reinterpret_cast<const uint16_t*>(slot) : nullptr;
            }
            if (tilePx == nullptr)
            {
                dstRow[x] = skyColor;
                sxFix += dsxFix;
                syFix += dsyFix;
                continue;
            }

            dstRow[x] = tilePx[(((uint32_t)py & 255u) << 8) | ((uint32_t)px & 255u)];
            sxFix += dsxFix;
            syFix += dsyFix;
        }
    }

    const int64_t samplingEndUs = esp_timer_get_time();

    Maps::skyPainted = true;

    if (src != nullptr)
        return;

    if (firstTerrainRow < 0)
        return;

    P3DView p3d;
    p3d.buffer = dst;
    p3d.stride = (uint32_t)dstStride;
    p3d.width = (int16_t)dstW;
    p3d.height = (int16_t)dstH;

    p3d.horizonY = (int16_t)horizonScreenY;
    p3d.clipTop = (int16_t)((firstTerrainRow > horizonScreenY + 1) ? firstTerrainRow
                                                                  : horizonScreenY + 1);
    p3d.spanY = (float)(gpsScreenY - horizonScreenY);
    p3d.halfWidth = halfW;
    p3d.gpsX = (float)gpsTileX;
    p3d.gpsY = (float)gpsTileY;
    p3d.cosH = cosH;
    p3d.sinH = sinH;
    p3d.cosTilt = tiltCos;
    p3d.depth = focalLength * tiltCos;
    p3d.trackHalf = (float)trackWidthPx() * 0.5f * tiltCos;

    p3dLabels = 0;
    p3dPieces = 0;
    const int64_t labelMarkUs = esp_timer_get_time();
    draw3DTileLabels(p3d);
    const int64_t trackMarkUs = esp_timer_get_time();
    draw3DTrack(p3d);
    const int64_t waypointMarkUs = esp_timer_get_time();
    draw3DWaypoint(p3d);
    const int64_t overlayEndUs = esp_timer_get_time();

    ESP_LOGI(TAG,
             "P3D z%u | tot %.1fms | smp %.1fms | ovl %.1fms (lbl %.1f trk %.1f wpt %.1f) | lbl %u | trk %u",
             (unsigned)zoomLevel,
             (float)(overlayEndUs - p3dStartUs) / 1000.0f,
             (float)(samplingEndUs - loopStartUs) / 1000.0f,
             (float)(overlayEndUs - labelMarkUs) / 1000.0f,
             (float)(trackMarkUs - labelMarkUs) / 1000.0f,
             (float)(waypointMarkUs - trackMarkUs) / 1000.0f,
             (float)(overlayEndUs - waypointMarkUs) / 1000.0f,
             (unsigned)p3dLabels,
             (unsigned)p3dPieces);
    ESP_LOGI(TAG,
             "P3DDETAIL z%u | cells %.1fms x%u | grid %u",
             (unsigned)zoomLevel,
             (float)cellsUs / 1000.0f,
             (unsigned)(tilesGrid * tilesGrid),
             (unsigned)tilesGrid);
}

/**
 * @brief Marks the map for a full redraw on the next render cycle.
 *
 * @details Clears the cached tile reference, forces the vector layers to
 *          re-render and refreshes the 3D cache state. Called when the map
 *          content needs to be rebuilt (e.g. track or mode changes).
 */
void Maps::updateMap()
{
    Maps::oldMapTile = {};
    vectorNeedsRender = true;
    update3DCache();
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
    lastRenderedManualHeading = 0.0f;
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
    vectorDeferred = false;
    vectorPending = false;
    vectorBandShifted = false;
    vectorSteps.clear();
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

#if defined(EXTRA_LARGE_SCREEN)
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) != pdTRUE)
        return;
#else
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(10)) != pdTRUE)
    {
        return;
    }
#endif

    dx = pendingDx;
    dy = pendingDy;
    pendingDx = 0;
    pendingDy = 0;

    const bool navTiledScroll = isNavTiled();

    if (dx != 0 || dy != 0)
    {
        const int16_t threshold = 128;
        float factorX = 1.0f;
        float factorY = 1.0f;
        
        if (!navTiledScroll)
        {
            if (abs(Maps::offsetX) > threshold / 2)
                factorX = 1.0f - (float)abs(Maps::offsetX) / (float)tileWidth;
            if (abs(Maps::offsetY) > threshold / 2)
                factorY = 1.0f - (float)abs(Maps::offsetY) / (float)tileHeight;
        }

        int32_t stepX = (int32_t)((float)dx * factorX);
        int32_t stepY = (int32_t)((float)dy * factorY);
        if (gridRebuildInFlight && !navTiledScroll)
        {
            const int32_t slackX = ((int32_t)tileWidth - (int32_t)mapScrWidth) / 2;
            const int32_t slackY = ((int32_t)tileHeight - (int32_t)mapScrHeight) / 2;
            const int32_t virtX = (int32_t)offsetX + ((int32_t)tileX - (int32_t)lastTileX) * (int32_t)mapTileSize;
            const int32_t virtY = (int32_t)offsetY + ((int32_t)tileY - (int32_t)lastTileY) * (int32_t)mapTileSize;
            if (virtX + stepX > slackX || virtX + stepX < -slackX)
                stepX = 0;
            if (virtY + stepY > slackY || virtY + stepY < -slackY)
                stepY = 0;
        }
        Maps::offsetX += (int16_t)stepX;
        Maps::offsetY += (int16_t)stepY;
        Maps::followGps = false;
    }

    const int16_t maxOffsetX = (tileWidth - mapScrWidth) / 2 - 5;
    const int16_t maxOffsetY = (tileHeight - mapScrHeight) / 2 - 5;

    if (Maps::offsetX > maxOffsetX)
        Maps::offsetX = maxOffsetX;
    if (Maps::offsetX < -maxOffsetX)
        Maps::offsetX = -maxOffsetX;
    if (Maps::offsetY > maxOffsetY)
        Maps::offsetY = maxOffsetY;
    if (Maps::offsetY < -maxOffsetY)
        Maps::offsetY = -maxOffsetY;

    scrollUpdated = false;
    #ifdef T4_S3
        const int16_t threshold = 160;
    #else
        const int16_t threshold = 128;
    #endif
    const int16_t tileSize = Maps::mapTileSize;
    const int16_t entryTileX = tileX;
    const int16_t entryTileY = tileY;

    while (Maps::offsetX <= -threshold)
    {
        tileX--;
        Maps::offsetX += tileSize;
        scrollUpdated = true;
    }
    while (Maps::offsetX >= threshold)
    {
        tileX++;
        Maps::offsetX -= tileSize;
        scrollUpdated = true;
    }

    while (Maps::offsetY <= -threshold)
    {
        tileY--;
        Maps::offsetY += tileSize;
        scrollUpdated = true;
    }
    while (Maps::offsetY >= threshold)
    {
        tileY++;
        Maps::offsetY -= tileSize;
        scrollUpdated = true;
    }

    if (scrollUpdated)
    {
        const int8_t deltaTileX = (int8_t)(tileX - entryTileX);
        const int8_t deltaTileY = (int8_t)(tileY - entryTileY);
        Maps::panMap(deltaTileX, deltaTileY);

        if (!mapSet.vectorMap)
        {
            const bool singleStep = (abs(deltaTileX) == 1 && deltaTileY == 0) ||
                                    (abs(deltaTileY) == 1 && deltaTileX == 0);
            if (singleStep && pendingTiles.empty())
                Maps::preloadTiles(deltaTileX, deltaTileY);
            else
                generateMap(zoomLevel);
        }
        else if (isNavTiled())
        {
            vectorPending = false;
            vectorSteps.clear();
            vectorDeferred = false;
            updateMap();
            generateMap(zoomLevel);
        }
        else
        {
            const bool axial = (deltaTileX == 0) != (deltaTileY == 0);
            const int8_t stepDirX = deltaTileX > 0 ? 1 : (deltaTileX < 0 ? -1 : 0);
            const int8_t stepDirY = deltaTileY > 0 ? 1 : (deltaTileY < 0 ? -1 : 0);
            const uint8_t stepCount = (uint8_t)(abs(deltaTileX) + abs(deltaTileY));
            const bool sequenceBusy = vectorPending ||
                                       !pendingTiles.empty() ||
                                       !vectorSteps.empty();
            const bool sameDirection = !sequenceBusy ||
                                       (vectorDirX == stepDirX &&
                                        vectorDirY == stepDirY);
            if (axial && stepCount > 0 && !inertia && !followGps && sameDirection)
            {
                Maps::preloadVectorTiles(stepDirX, stepDirY, stepCount);
            }
            else
            {
                const int16_t marginX = (tileWidth - mapScrWidth) / 2 - threshold;
                const int16_t marginY = (tileHeight - mapScrHeight) / 2 - threshold;
                const int16_t deferredX = offsetX + (tileX - lastTileX) * mapTileSize;
                const int16_t deferredY = offsetY + (tileY - lastTileY) * mapTileSize;
                const bool exceedsMargin = abs(deferredX) > marginX || abs(deferredY) > marginY;

                if (scrolling && (inertia || !exceedsMargin))
                    vectorDeferred = true;
                else
                {
                    vectorPending = false;
                    vectorSteps.clear();
                    pendingTiles.clear();
                    pendingTilesNotEmpty = false;
                    vectorDeferred = false;
                    updateMap();
                    generateMap(zoomLevel);
                }
            }
        }

        Maps::redrawMap = true;
    }

    if (navTiledScroll)
    {
        displayOffsetX = offsetX;
        displayOffsetY = offsetY;
        lastTileX = tileX;
        lastTileY = tileY;
    }
    else if (pendingTiles.empty() && vectorSteps.empty() && !vectorDeferred)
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
        int32_t offX = (int32_t)offsetX + (int32_t)(tileX - lastTileX) * mapTileSize;
        int32_t offY = (int32_t)offsetY + (int32_t)(tileY - lastTileY) * mapTileSize;
        if (offX > slackX)
            offX = slackX;
        else if (offX < -slackX)
            offX = -slackX;
        if (offY > slackY)
            offY = slackY;
        else if (offY < -slackY)
            offY = -slackY;
        displayOffsetX = (int16_t)offX;
        displayOffsetY = (int16_t)offY;
    }

    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Flush a deferred vector re-render once the gesture settles.
 *
 * @details During an active drag or inertia, scrollMap() postpones the vector grid re-render and
 *          keeps showing the already rasterized sprite shifted via displayOffset. This consolidates
 *          the pending re-render at the new center once the movement stops (release or inertia end).
 */
void Maps::commitScroll()
{
    scrolling = false;

    if (!vectorDeferred)
        return;

    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) != pdTRUE)
        return;

    if (vectorPending || !vectorSteps.empty())
    {
        vectorPending = false;
        vectorSteps.clear();
        pendingTiles.clear();
        pendingTilesNotEmpty = false;
    }
    vectorDeferred = false;
    updateMap();
    generateMap(zoomLevel);
    Maps::redrawMap = true;

    xSemaphoreGiveRecursive(mapMutex);
}

/**
 * @brief Shifts the vector map sprite by one tile in one axis.
 *
 * @details On the ESP32-P4 the carry-over region is copied out-of-place into a
 *          second PSRAM buffer with a single non-blocking PPA SRM transaction
 *          (no overlap, so it is safe). The copy runs on the PPA's own DMA while
 *          the render task decodes the incoming band, so the transfer is hidden
 *          behind the CPU-bound work instead of adding to the step. The vacated
 *          border is cleared with a PPA fill, the sprite is switched to the
 *          second buffer, and the caller waits for the SRM before painting over
 *          the copied region. Falls back to the LGFX scroll on the other targets
 *          or whenever the second buffer or the SRM client is unavailable.
 *
 * @param shiftX Pixel shift in X (0 for a vertical scroll).
 * @param shiftY Pixel shift in Y (0 for a horizontal scroll).
 */
void Maps::scrollVectorSprite(int16_t shiftX, int16_t shiftY)
{
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    uint8_t* cur = static_cast<uint8_t*>(mapTempSprite.getBuffer());
    uint8_t* dst = nullptr;
    if (mapTempBufs[0] && mapTempBufs[1])
    {
        if (cur == mapTempBufs[0])
            dst = mapTempBufs[1];
        else if (cur == mapTempBufs[1])
            dst = mapTempBufs[0];
    }
    if (dst && ppaSrmClient)
    {
        while (srmInFlight)
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));

        const int16_t w = (int16_t)tileWidth;
        const int16_t h = (int16_t)tileHeight;
        const int16_t ts = (int16_t)mapTileSize;
        int16_t srcX = 0, srcY = 0, dstX = 0, dstY = 0;
        uint32_t copyW = 0, copyH = 0;
        if (shiftX != 0)
        {
            copyW = (uint32_t)(w - abs(shiftX));
            copyH = (uint32_t)h;
            srcX = (shiftX < 0) ? (int16_t)(-shiftX) : 0;
            dstX = (shiftX < 0) ? 0 : shiftX;
        }
        else
        {
            copyH = (uint32_t)(h - abs(shiftY));
            copyW = (uint32_t)w;
            srcY = (shiftY < 0) ? (int16_t)(-shiftY) : 0;
            dstY = (shiftY < 0) ? 0 : shiftY;
        }

        ppa_srm_oper_config_t srm = {};
        srm.in.buffer = cur;
        srm.in.pic_w = (uint32_t)w;
        srm.in.pic_h = (uint32_t)h;
        srm.in.block_w = copyW;
        srm.in.block_h = copyH;
        srm.in.block_offset_x = (uint32_t)srcX;
        srm.in.block_offset_y = (uint32_t)srcY;
        srm.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        srm.out.buffer = dst;
        srm.out.buffer_size = (uint32_t)w * (uint32_t)h * 2;
        srm.out.pic_w = (uint32_t)w;
        srm.out.pic_h = (uint32_t)h;
        srm.out.block_offset_x = (uint32_t)dstX;
        srm.out.block_offset_y = (uint32_t)dstY;
        srm.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        srm.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
        srm.scale_x = 1.0f;
        srm.scale_y = 1.0f;
        srm.mode = PPA_TRANS_MODE_NON_BLOCKING;
        srm.user_data = (void*)&srmInFlight;
        esp_cache_msync(cur + (size_t)srcY * (size_t)w * 2, (size_t)copyH * (size_t)w * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
        esp_cache_msync(dst, (uint32_t)w * (uint32_t)h * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
        srmWaiterHandle = xTaskGetCurrentTaskHandle();
        srmInFlight = true;
        if (ppa_do_scale_rotate_mirror(ppaSrmClient, &srm) == ESP_OK)
        {
            ppa_fill_oper_config_t fill = {};
            fill.fill_argb_color.val = spriteColorToArgb8888(mapFillColor);
            fill.out.buffer = dst;
            fill.out.buffer_size = (uint32_t)w * (uint32_t)h * 2;
            fill.out.pic_w = (uint32_t)w;
            fill.out.pic_h = (uint32_t)h;
            fill.out.block_offset_x = (shiftX != 0) ? ((shiftX < 0) ? (uint32_t)(w - ts) : 0) : 0;
            fill.out.block_offset_y = (shiftY != 0) ? ((shiftY < 0) ? (uint32_t)(h - ts) : 0) : 0;
            fill.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
            fill.fill_block_w = (shiftX != 0) ? (uint32_t)ts : (uint32_t)w;
            fill.fill_block_h = (shiftY != 0) ? (uint32_t)ts : (uint32_t)h;
            fill.mode = PPA_TRANS_MODE_BLOCKING;
            ppa_do_fill(ppaFillClient, &fill);

            mapTempSprite.setBuffer(dst, w, h);
#if defined(EXTRA_LARGE_SCREEN)
            if (!mapSet.vectorMap || use3DCache || followGps || manualHeading != 0.0f)
                mapDisplayBuf = dst;
#else
            mapDisplayBuf = dst;
#endif
            return;
        }
        srmInFlight = false;
    }
#endif
    if (shiftX != 0)
        mapTempSprite.scroll(shiftX, 0);
    else
        mapTempSprite.scroll(0, shiftY);
}

/**
 * @brief Queue one incoming vector-map border for incremental rendering.
 *
 * @param centerTileIdxX Center tile X after the incremental step.
 * @param centerTileIdxY Center tile Y after the incremental step.
 * @param dirX X pan direction (-1, 0, +1).
 * @param dirY Y pan direction (-1, 0, +1).
 */
void Maps::queueVectorStep(uint32_t centerTileIdxX, uint32_t centerTileIdxY,
                           int8_t dirX, int8_t dirY)
{
    const int16_t tileSize = mapTileSize;
    const int8_t gridOffset = tilesGrid / 2;
    const int32_t tlX = (int32_t)centerTileIdxX - gridOffset;
    const int32_t tlY = (int32_t)centerTileIdxY - gridOffset;
    VectorStep step;
    step.dirX = dirX;
    step.dirY = dirY;
    step.tiles.reserve(tilesGrid);

    if (dirX != 0)
    {
        const int gx = (dirX > 0) ? (tilesGrid - 1) : 0;
        const uint32_t tx = (uint32_t)(tlX + gx);
        for (int gy = 0; gy < tilesGrid; gy++)
            step.tiles.push_back({tx, (uint32_t)(tlY + gy),
                                  (int16_t)(gx * tileSize), (int16_t)(gy * tileSize), TILE_NAV});
    }
    else
    {
        const int gy = (dirY > 0) ? (tilesGrid - 1) : 0;
        const uint32_t ty = (uint32_t)(tlY + gy);
        for (int gx = 0; gx < tilesGrid; gx++)
            step.tiles.push_back({(uint32_t)(tlX + gx), ty,
                                  (int16_t)(gx * tileSize), (int16_t)(gy * tileSize), TILE_NAV});
    }

    vectorSteps.push_back(std::move(step));
}

/**
 * @brief Queue one or more axial vector-map steps.
 *
 * @details Keeps the already rasterized map pixels and queues only the incoming border of each
 *          step. The same incremental path is shared by P4 and S3.
 *
 * @param dirX X pan direction (-1, 0, +1).
 * @param dirY Y pan direction (-1, 0, +1).
 * @param stepCount Number of consecutive steps to queue.
 */
void Maps::preloadVectorTiles(int8_t dirX, int8_t dirY, uint8_t stepCount)
{
    const int8_t gridOffset = tilesGrid / 2;
    const uint32_t centerTileIdxX = Maps::currentMapTile.tilex;
    const uint32_t centerTileIdxY = Maps::currentMapTile.tiley;
    const int32_t tlX = (int32_t)centerTileIdxX - gridOffset;
    const int32_t tlY = (int32_t)centerTileIdxY - gridOffset;
    mapTlX = (float)tlX;
    mapTlY = (float)tlY;
    Maps::oldMapTile.tilex = centerTileIdxX;
    Maps::oldMapTile.tiley = centerTileIdxY;
    Maps::oldMapTile.zoom  = Maps::zoomLevel;

    Maps::totalBounds = getTileBounds((uint32_t)tlX, (uint32_t)tlY, Maps::zoomLevel);
    const tileBounds brBounds = getTileBounds((uint32_t)(tlX + tilesGrid - 1),
                                               (uint32_t)(tlY + tilesGrid - 1), Maps::zoomLevel);
    if (brBounds.lat_min < totalBounds.lat_min)
        totalBounds.lat_min = brBounds.lat_min;
    if (brBounds.lat_max > totalBounds.lat_max)
        totalBounds.lat_max = brBounds.lat_max;
    if (brBounds.lon_min < totalBounds.lon_min)
        totalBounds.lon_min = brBounds.lon_min;
    if (brBounds.lon_max > totalBounds.lon_max)
        totalBounds.lon_max = brBounds.lon_max;

    if (Maps::isMapFound && Maps::isCoordInBounds(Maps::destLat, Maps::destLon, Maps::totalBounds))
        Maps::coords2map(Maps::destLat, Maps::destLon, Maps::totalBounds, &wptPosX, &wptPosY);
    else
    {
        Maps::wptPosX = -1;
        Maps::wptPosY = -1;
    }

    const int32_t firstCenterX = (int32_t)centerTileIdxX - dirX * stepCount;
    const int32_t firstCenterY = (int32_t)centerTileIdxY - dirY * stepCount;
    for (uint8_t step = 1; step <= stepCount; step++)
    {
        const uint32_t stepCenterX = (uint32_t)(firstCenterX + dirX * step);
        const uint32_t stepCenterY = (uint32_t)(firstCenterY + dirY * step);
        queueVectorStep(stepCenterX, stepCenterY, dirX, dirY);
    }

    vectorDirX = dirX;
    vectorDirY = dirY;
    vectorPending = true;
    pendingTilesNotEmpty = true;
    vectorDeferred = false;
    redrawMap = true;
    xEventGroupClearBits(mapEventGroup, MAP_EVENT_DONE | MAP_EVENT_ERROR);
    xEventGroupSetBits(mapEventGroup, MAP_EVENT_START);
}

/**
 * @brief Incrementally scroll the PNG grid by one tile row or column.
 *
 * @details Decodes only the incoming edge tiles into the pool instead of re-reading the
 *          whole grid: the viewport is composed from the pool on every frame, so the tiles
 *          already resident cost nothing. Advances the grid anchor (mapTlX/mapTlY,
 *          oldMapTile) to the new top-left, recomputes totalBounds from the grid corners
 *          and repositions the waypoint; the track and the marker are painted by the
 *          composition, on top of the tiles.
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
    Maps::oldMapTile.tilex = centerTileIdxX;
    Maps::oldMapTile.tiley = centerTileIdxY;
    Maps::oldMapTile.zoom  = Maps::zoomLevel;

    const int16_t panSlack = (int16_t)mapTileSize;
    const int16_t crossSlack = (int16_t)(mapTileSize / 2);

    if (dirX != 0)
    {
        const int gx = (dirX > 0) ? (tilesGrid - 1) : 0;
        for (int gy = 0; gy < tilesGrid; gy++)
        {
            if (!tileOverlaps(gx, gy, panSlack, crossSlack))
                continue;
            stageTile((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), Maps::zoomLevel);
        }
    }
    else if (dirY != 0)
    {
        const int gy = (dirY > 0) ? (tilesGrid - 1) : 0;
        for (int gx = 0; gx < tilesGrid; gx++)
        {
            if (!tileOverlaps(gx, gy, crossSlack, panSlack))
                continue;
            stageTile((uint32_t)(tlX + gx), (uint32_t)(tlY + gy), Maps::zoomLevel);
        }
    }

    Maps::totalBounds = getTileBounds((uint32_t)tlX, (uint32_t)tlY, Maps::zoomLevel);
    const tileBounds brBounds = getTileBounds((uint32_t)(tlX + tilesGrid - 1), (uint32_t)(tlY + tilesGrid - 1), Maps::zoomLevel);
    if (brBounds.lat_min < totalBounds.lat_min)
        totalBounds.lat_min = brBounds.lat_min;
    if (brBounds.lat_max > totalBounds.lat_max)
        totalBounds.lat_max = brBounds.lat_max;
    if (brBounds.lon_min < totalBounds.lon_min)
        totalBounds.lon_min = brBounds.lon_min;
    if (brBounds.lon_max > totalBounds.lon_max)
        totalBounds.lon_max = brBounds.lon_max;

    if (Maps::isMapFound && Maps::isCoordInBounds(Maps::destLat, Maps::destLon, Maps::totalBounds))
        Maps::coords2map(Maps::destLat, Maps::destLon, Maps::totalBounds, &wptPosX, &wptPosY);
    else
    {
        Maps::wptPosX = -1;
        Maps::wptPosY = -1;
    }

    redrawMap = true;
    xEventGroupSetBits(mapEventGroup, MAP_EVENT_DONE);
}

/**
 * @brief Returns the LOD (Level of Detail) skip threshold in pixels for the given zoom level.
 *
 * @details Used by renderVectorLine() and renderVectorPolygon() to skip coordinate pairs
 *          that are too close together to be visually relevant at the current zoom. While the
 *          renderer is behind the finger during a fast drag (aggressiveLod) the threshold is
 *          roughly doubled so fewer vertices are painted.
 *
 * @param zoom Current map zoom level.
 * @return Pixel distance threshold below which coordinates are skipped.
 */
static int16_t getLODThreshold(uint8_t zoom)
{
    const int16_t base = (zoom <= 12) ? 3 : (zoom <= 14) ? 2 : 1;
    return aggressiveLod ? base * 2 + 1 : base;
}

static uint32_t getPolygonAreaCullThreshold(uint8_t zoom)
{
    if (zoom <= 12)
        return 256;
    if (zoom <= 15)
        return 64;
    return 0;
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
 * @details This function implements the Active Edge List (AEL) algorithm to rasterize convex, 
 *          concave, or complex polygons composed of multiple rings. It utilizes 16-bit 
 *          fixed-point arithmetic for edge slopes and sub-pixel X-coordinate precision 
 *          to ensure smooth transitions between scanlines.
 * 
 * @param map        Reference to the target MapCanvas where the polygon is rendered.
 * @param px         Array of X-coordinates for the vertices.
 * @param py         Array of Y-coordinates for the vertices.
 * @param numPoints  Total count of vertices across all rings.
 * @param color      16-bit (RGB565) color for the fill.
 * @param xOffset    Horizontal translation applied to the final drawing coordinates.
 * @param yOffset    Vertical translation applied to the final drawing coordinates.
 * @param ringCount  The number of independent rings (use 0 or 1 for simple polygons).
 * @param ringEnds   Array containing the end indices for each ring in the px/py arrays. 
 * @param clipX0     Left edge the fill may not cross, in canvas pixels.
 * @param clipX1     Right edge the fill may not cross, in canvas pixels.
 * @param clipY0     Top edge the fill may not cross, in canvas pixels.
 * @param clipY1     Bottom edge the fill may not cross, in canvas pixels.
 */
void Maps::fillPolygonGeneral(MapCanvas &map, const int *px, const int *py, const int numPoints, const uint16_t color, const int xOffset, const int yOffset, uint16_t ringCount, const uint16_t* ringEnds, const int clipX0, const int clipX1, const int clipY0, const int clipY1)
{
    if (numPoints < 3)
        return;

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();
    uint32_t stride = 0;
    uint16_t rawColor = (color >> 8) | (color << 8);
    if (buf)
        stride = map.bufferLength() / ((size_t)surfaceH * 2);
    else
        ESP_LOGE(TAG, "fillPoly FALLBACK buf=null");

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
            ESP_LOGE(TAG, "polygon dropped, edge pool %u pts: psram free %u largest %u, internal free %u largest %u, arena %u of %u B in %u blocks",
                     (unsigned)numPoints, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)mvtArenaUsed, (unsigned)mvtArenaSize, (unsigned)mvtBlockCount);
            return;
        }
    }
    int clampedMaxY = std::min(maxY, (int)surfaceH - 1);
    int bucketCount = clampedMaxY - minY + 1;
    if ((int)edgeBuckets.size() < bucketCount)
        edgeBuckets.resize(bucketCount, -1);
    else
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
    int startY = std::max(std::max(minY, -yOffset), clipY0 - yOffset);
    int endY = std::min(std::min(maxY, (int)surfaceH - 1 - yOffset), clipY1 - 1 - yOffset);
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

        int yy = y + yOffset;
        int left = activeHead;
        while (left != -1 && edgePool[left].nextActive != -1)
        {
            int right = edgePool[left].nextActive;
            int xStart = (edgePool[left].xVal >> 16) + xOffset;
            int xEnd = (edgePool[right].xVal >> 16) + xOffset;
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
                if (buf && yy >= 0 && yy < (int)surfaceH)
                {
                    uint16_t* row = buf + (uint32_t)yy * stride + xStart;
                    int len = xEnd - xStart;
#if MAPS_FILL_POLY_WRITE32
                    // The row base is only 2-byte aligned: one leading 16-bit store
                    // aligns the row, and the odd tail closes it inside the span.
                    typedef uint32_t __attribute__((may_alias)) SpanWord;
                    const uint32_t pairColor = ((uint32_t)rawColor << 16) | rawColor;
                    uint16_t* p = row;
                    uint16_t* pEnd = row + len;
                    if (p < pEnd && (((uintptr_t)p) & 3u) != 0u)
                        *p++ = rawColor;
                    SpanWord* wide = reinterpret_cast<SpanWord*>(p);
                    const int wideCount = (int)((pEnd - p) >> 1);
                    for (int w = 0; w < wideCount; w++)
                        wide[w] = pairColor;
                    p += wideCount * 2;
                    if (p < pEnd)
                        *p = rawColor;
#else
                    uint16_t* end = row + len;
                    while (row < end)
                        *row++ = rawColor;
#endif
                }
                else
                    map.drawFastHLine(xStart, yy, xEnd - xStart, color);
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
    const float n = static_cast<float>(1u << vectorZoom);
    const float tx = (lon + 180.0f) / 360.0f * n;
    const float merc_n = calcMercatorN(lat);
    const float ty = (1.0f - merc_n / static_cast<float>(M_PI)) / 2.0f * n;
    px = static_cast<int16_t>((tx - mapTlX) * 256.0f);
    py = static_cast<int16_t>((ty - mapTlY) * 256.0f);
}

/**
 * @brief Draws a thick line using parallel Bresenham lines offset perpendicular to the segment.
 *
 * @details Faster than drawWideLine (no floating-point per segment) at the cost of
 *          no anti-aliasing and minor gap artefacts at sharp corners.
 *          Offsets in Y for near-horizontal segments, in X for near-vertical ones.
 *
 * @param map   Target sprite.
 * @param x0    Start X.
 * @param y0    Start Y.
 * @param x1    End X.
 * @param y1    End Y.
 * @param width Line width in pixels.
 * @param color RGB565 color.
 */
void Maps::drawThickLine(MapCanvas& map, int16_t x0, int16_t y0,
                          int16_t x1, int16_t y1, uint8_t width, uint16_t color)
{
    if (width <= 1)
    {
        map.drawLine(x0, y0, x1, y1, color);
        return;
    }
    int16_t dx = x1 - x0;
    int16_t dy = y1 - y0;
    int8_t half = (int8_t)(width / 2);
    if (abs(dx) >= abs(dy))
    {
        for (int8_t i = -half; i <= half; i++)
            map.drawLine(x0, y0 + i, x1, y1 + i, color);
    }
    else
    {
        for (int8_t i = -half; i <= half; i++)
            map.drawLine(x0 + i, y0, x1 + i, y1, color);
    }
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
 * @details Bresenham line clipped to the sprite bounds with a parametric
 *          (Cohen-Sutherland) clip, writing RGB565 pixels straight into PSRAM the
 *          same way the polygon scanline does, avoiding the per-segment LGFX
 *          draw call overhead.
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
 * @brief Walks an already clipped segment displaced on one axis, writing the pixels inside the sprite.
 *
 * @param buf       Framebuffer pointer (uint16_t elements).
 * @param stride    Framebuffer stride in uint16_t elements.
 * @param ax        Clipped start X.
 * @param ay        Clipped start Y.
 * @param bx        Clipped end X.
 * @param by        Clipped end Y.
 * @param offset    Displacement in pixels along the chosen axis.
 * @param offsetIsY True to displace Y, false to displace X.
 * @param rawColor  Color as stored in the framebuffer (byte-swapped RGB565).
 * @param w         Sprite width.
 * @param h         Sprite height.
 */
static void drawOffsetWalkRaw(uint16_t* buf, uint32_t stride, int ax, int ay, int bx, int by,
                              int offset, bool offsetIsY, uint16_t rawColor, int16_t w, int16_t h)
{
    int sx = (ax < bx) ? 1 : -1;
    int sy = (ay < by) ? 1 : -1;
    int dx = abs(bx - ax);
    int dy = -abs(by - ay);
    int err = dx + dy;
    const uint32_t steps = (uint32_t)(std::max(abs(bx - ax), abs(by - ay)) + 1);
    uint32_t dropped = 0;
    while (true)
    {
        const int px = offsetIsY ? ax : ax + offset;
        const int py = offsetIsY ? ay + offset : ay;
        const bool inside = offsetIsY ? ((uint32_t)py < (uint32_t)h) : ((uint32_t)px < (uint32_t)w);
        if (inside)
        {
            buf[(uint32_t)py * stride + (uint32_t)px] = rawColor;
        }
        else
        {
            dropped++;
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
    linePx += steps - dropped;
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
    for (int8_t i = -half; i <= half; i++)
        drawOffsetWalkRaw(buf, stride, ax, ay, bx, by, i, offsetIsY, rawColor, w, h);
}

/**
 * @brief Fills a convex quad clipped to the sprite and to the rows below a top edge.
 *
 * @details One pass over the rows of the bounding box, spanning between the leftmost and the
 *          rightmost crossing of the four edges.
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
        return;
    if (minY < clipTop)
        minY = clipTop;
    if (maxY > h - 1)
        maxY = h - 1;
    if (minY > maxY)
        return;

    for (int16_t y = minY; y <= maxY; y++)
    {
        int16_t spanLeft = maxX;
        int16_t spanRight = minX;
        bool crossed = false;
        for (int e = 0; e < 4; e++)
        {
            const int16_t y0 = ys[e];
            const int16_t y1 = ys[(e + 1) & 3];
            if (y0 == y1)
                continue;
            if ((y < y0 && y < y1) || (y > y0 && y > y1))
                continue;

            const int16_t x0 = xs[e];
            const int16_t x1 = xs[(e + 1) & 3];
            const float f = (float)(y - y0) / (float)(y1 - y0);
            const int16_t xi = (int16_t)lroundf((float)x0 + (float)(x1 - x0) * f);
            if (xi < spanLeft)
                spanLeft = xi;
            if (xi > spanRight)
                spanRight = xi;
            crossed = true;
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
        for (int16_t x = spanLeft; x <= spanRight; x++)
            *p++ = rawColor;
        linePx += (uint32_t)(spanRight - spanLeft + 1);
    }
}

/**
 * @brief Renders a vector line (roads, paths, etc.) onto a sprite.
 *
 * @details This function decodes compressed vector data and draws it as a series of
 *          connected segments. It supports "casing" (drawing a slightly wider, darker
 *          background line to create an outline effect) and applies dynamic Level of
 *          Detail (LOD) filtering based on the current zoom level to optimize performance.
 *
 * @param ref Reference to the feature data, including coordinates and style.
 * @param map The target MapCanvas for rendering.
 * @param isCasing  If true, renders the line outline (wider and darkened).
 *                  If false, renders the main line body.
 */
void Maps::renderVectorLine(const FeatureRef& ref, MapCanvas& map, bool isCasing)
{
    LineProbe probe;
    if (ref.coordCount < 2)
        return;

    if (isCasing)
    {
        if (ref.priority < 13)
            return;
    }
    
    if (ref.coordCount * 2 > decodedCoords.capacity())
    {
        return;
    }
    int16_t* coords = decodedCoords.data();
    uint8_t* p = ref.ptr;
    int32_t curX = 0;
    int32_t curY = 0;
    int16_t tOffX = ref.tileOffsetX;
    int16_t tOffY = ref.tileOffsetY;
    
    const uint8_t* coordEnd = ref.ptr + ref.payloadSize;
    bool coordsOk = true;
    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        int32_t dX;
        int32_t dY;
        if (!VectMapReader::readVarInt(p, coordEnd, dX) || !VectMapReader::readVarInt(p, coordEnd, dY))
        {
            coordsOk = false;
            break;
        }
        curX += VectMapReader::decodeZigZag(dX);
        curY += VectMapReader::decodeZigZag(dY);
        coords[i * 2] = tOffX + (curX >> 4);
        coords[i * 2 + 1] = tOffY + (curY >> 4);
    }

    if (!coordsOk)
        return;

    uint16_t color;
    if (isCasing)
        color = darkenRGB565(ref.color, 0.3f);
    else
        color = ref.color;

    float widthF = (ref.width == 0 ? 2 : ref.width) / 2.0f;
    if (isCasing)
        widthF += 1.0f;

    int16_t lastPx = -32768;
    int16_t lastPy = -32768;
    const int16_t w = (int16_t)map.width();
    const int16_t h = (int16_t)map.height();
    const int16_t lodThreshold = getLODThreshold(vectorZoom);

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    uint32_t stride = buf ? (map.bufferLength() / ((size_t)h * 2)) : 0;
    uint16_t rawColor = (color >> 8) | (color << 8);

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
            {
                uint8_t iWidth = (widthF <= 1.1f) ? 1 : (uint8_t)(widthF + 0.5f);
                if (buf)
                    drawThickLineRaw(buf, stride, lastPx, lastPy, px, py, iWidth, rawColor, w, h);
                else
                    drawThickLine(map, lastPx, lastPy, px, py, iWidth, color);
            }
        }
        lastPx = px;
        lastPy = py;
    }
}

/**
 * @brief Renders a vector polygon (parks, water, buildings) onto a sprite.
 * 
 * @details This function processes encoded vector data to reconstruct polygon geometry, 
 *          including support for multiple rings (holes or multi-part polygons). It includes 
 *          coordinate simplification for performance and optional outline (casing) rendering 
 *          at high zoom levels.
 *
 * @param ref  Reference to the feature data, including vertex pointers, 
 *             colors, and styling metadata.
 * @param map  The target MapCanvas where the polygon and its outline will be drawn.
 */
void Maps::renderVectorPolygon(const FeatureRef& ref, MapCanvas& map)
{
    if (ref.coordCount < 3 || ref.coordCount > MAX_POLYGON_POINTS)
        return;

    if (ref.coordCount * 2 > decodedCoords.capacity())
    {
        return;
    }
    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();
    const int64_t polyDecMarkUs = esp_timer_get_time();
    int16_t* coords = decodedCoords.data();
    uint8_t* p = ref.ptr;
    int32_t curX = 0;
    int32_t curY = 0;
    
    const uint8_t* coordEnd = ref.ptr + ref.payloadSize;
    bool coordsOk = true;
    for (uint16_t i = 0; i < ref.coordCount; i++)
    {
        int32_t dX;
        int32_t dY;
        if (!VectMapReader::readVarInt(p, coordEnd, dX) || !VectMapReader::readVarInt(p, coordEnd, dY))
        {
            coordsOk = false;
            break;
        }
        curX += VectMapReader::decodeZigZag(dX);
        curY += VectMapReader::decodeZigZag(dY);
        coords[i * 2] = ref.tileOffsetX + (curX >> 4);
        coords[i * 2 + 1] = ref.tileOffsetY + (curY >> 4);
    }

    if (!coordsOk)
        return;

    uint8_t* p_rings = p;
    uint16_t ringCount = 0;
    const uint16_t* ringEndsPtr = nullptr;
    size_t ringOffset = (size_t)(p_rings - ref.ptr);
    if (ringOffset + 2 <= ref.payloadSize)
    {
        size_t ringBytesAvail = ref.payloadSize - ringOffset;
        ringCount = p_rings[0] | (p_rings[1] << 8);
        if (ringCount > 0 && ringCount <= ringEndsCache.capacity() &&
            (size_t)(2 + ringCount * 2) <= ringBytesAvail)
        {
            uint8_t* p_curr_ring = p_rings + 2;
            uint16_t* dst = ringEndsCache.data();
            uint16_t prevEnd = 0;
            bool valid = true;
            for (int r = 0; r < (int)ringCount; r++)
            {
                uint16_t ringEnd = p_curr_ring[0] | (p_curr_ring[1] << 8);
                if (ringEnd <= prevEnd || ringEnd > ref.coordCount)
                {
                    valid = false;
                    break;
                }
                dst[r] = ringEnd;
                prevEnd = ringEnd;
                p_curr_ring += 2;
            }
            if (valid)
                ringEndsPtr = dst;
            else
                ringCount = 0;
        }
        else
            ringCount = 0;
    }

    if (ref.coordCount > projBuf32X.capacity())
    {
        return;
    }
    int minPx = INT_MAX;
    int maxPx = INT_MIN;
    int minPy = INT_MAX;
    int maxPy = INT_MIN;
    int16_t lastX = -32768;
    int16_t lastY = -32768;
    uint16_t actualPoints = 0;
    const int16_t lodThreshold = getLODThreshold(vectorZoom);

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
    polyDecUs += (uint32_t)(esp_timer_get_time() - polyDecMarkUs);
    if (maxPx < 0 || minPx >= surfaceW || maxPy < 0 || minPy >= surfaceH)
        return;

    if (mvtBackend && (maxPx - minPx) <= 8 && (maxPy - minPy) >= 200 && mvtSliverLogs < 6)
    {
        mvtSliverLogs++;
        ESP_LOGW(TAG, "sliver poly %d..%d x %d..%d colour %04X pts %u rings %u priority %u",
                 minPx, maxPx, minPy, maxPy, ref.color, (unsigned)actualPoints,
                 (unsigned)ringCount, (unsigned)ref.priority);
    }

    int* px = projBuf32X.data();
    int* py = projBuf32Y.data();
    if (!ref.ppaFilled)
    {
        const int64_t fillMarkUs = esp_timer_get_time();
        if (mvtBackend)
            fillPolygonGeneral(map, px, py, actualPoints, ref.color, 0, 0, ringCount, ringEndsPtr,
                               ref.tileOffsetX, ref.tileOffsetX + mapTileSize,
                               ref.tileOffsetY, ref.tileOffsetY + mapTileSize);
        else
            fillPolygonGeneral(map, px, py, actualPoints, ref.color, 0, 0, ringCount, ringEndsPtr);
        fillUs += (uint32_t)(esp_timer_get_time() - fillMarkUs);
    }
    if (ref.casing && vectorZoom >= 16)
    {
        uint16_t outlineColor = darkenRGB565(ref.color, 0.18f);
        uint16_t rawOutline = (outlineColor >> 8) | (outlineColor << 8);
        uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
        uint32_t stride = buf ? (map.bufferLength() / ((size_t)surfaceH * 2)) : 0;
        const int16_t w = surfaceW;
        const int16_t h = surfaceH;
        int ringStart = 0;
        uint16_t numRings;
        if (ringCount > 0)
            numRings = ringCount;
        else
            numRings = 1;

        for (uint16_t r = 0; r < numRings; r++)
        {
            uint16_t ringEnd;
            if (ringEndsPtr && r < ringCount)
                ringEnd = ringEndsPtr[r];
            else
                ringEnd = actualPoints;

            if (ringEnd > actualPoints)
                ringEnd = actualPoints;

            for (uint16_t j = ringStart; j < ringEnd; j++)
            {
                uint16_t next;
                if (j + 1 < ringEnd)
                    next = j + 1;
                else
                    next = ringStart;

                if (buf)
                    drawLineRaw(buf, stride, px[j], py[j], px[next], py[next], rawOutline, w, h);
                else
                    map.drawLine(px[j], py[j], px[next], py[next], outlineColor);
            }
            ringStart = ringEnd;
        }
    }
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
    const uint8_t* coordEnd = ref.ptr + ref.payloadSize;
    int32_t dX;
    int32_t dY;
    if (!VectMapReader::readVarInt(p, coordEnd, dX) || !VectMapReader::readVarInt(p, coordEnd, dY))
        return;
    int32_t x = VectMapReader::decodeZigZag(dX);
    int32_t y = VectMapReader::decodeZigZag(dY);
    int16_t px = ref.tileOffsetX + (x >> 4);
    int16_t py = ref.tileOffsetY + (y >> 4);

    const int16_t surfaceW = (int16_t)map.width();
    const int16_t surfaceH = (int16_t)map.height();
    if (px < 0 || px >= surfaceW || py < 0 || py >= surfaceH)
        return;

    uint16_t* buf = static_cast<uint16_t*>(map.getBuffer());
    if (!buf)
    {
        map.fillCircle(px, py, 3, ref.color);
        return;
    }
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
 * @brief Renders vector-map text labels with collision detection.
 * 
 * @details Decodes label coordinates and text content from the feature payload, then
 *          checks for overlaps against previously placed labels using a padding-aware 
 *          AABB (Axis-Aligned Bounding Box) test. If no collision is found, the text 
 *          is drawn and its bounds are added to the placedLabels list.
 * 
 * @param ref Reference to the text feature data (coords, length, string).
 * @param map The target sprite for rendering.
 * @param placedLabels  Vector tracking occupied screen areas to prevent overlapping text.
 */
void Maps::renderVectorText(const FeatureRef& ref, MapCanvas& map, std::vector<LabelRect, PsramAllocator<LabelRect>>& placedLabels)
{
    uint8_t* p = ref.ptr;
    int16_t tx;
    int16_t ty;
    memcpy(&tx, p, 2);
    memcpy(&ty, p + 2, 2);
    int16_t px = ref.tileOffsetX + (tx >> 4);
    int16_t py = ref.tileOffsetY + (ty >> 4);
    uint8_t textLen = p[4];
    if (textLen == 0 || textLen >= 128)
        return;
    char textBuf[128];
    memcpy(textBuf, p + 5, textLen);
    textBuf[textLen] = '\0';

    if (px < -100 || px > (int)tileWidth + 100 || py < -50 || py > (int)tileHeight + 50)
        return;

    float scale = (ref.width == 0) ? 1.0f : (ref.width == 1) ? 1.2f : 1.5f;
    map.setTextSize(scale);

    int estimatedWidth = textLen * (8 * scale);
    int th = map.fontHeight();
    int elx = px - estimatedWidth / 2;
    int ely = py - th;
    const int PAD = 4;

    for (const auto& r : placedLabels)
    {
        if (elx - PAD < r.x + r.w && elx + estimatedWidth + PAD > r.x &&
            ely - PAD < r.y + r.h && ely + th + PAD > r.y)
            return;
    }

    int tw = map.textWidth(textBuf);
    int lx = px - tw / 2;
    int ly = py - th;

    if (lx + tw < 0 || lx >= (int)tileWidth || ly + th < 0 || ly >= (int)tileHeight)
        return;

    for (const auto& r : placedLabels)
    {
        if (abs(ly - r.y) > th + PAD * 2)
            continue;
        if (lx - PAD < r.x + r.w && lx + tw + PAD > r.x && ly - PAD < r.y + r.h && ly + th + PAD > r.y)
            return;
    }

    map.setTextColor(ref.color);
    map.setTextDatum(lgfx::top_center);
    map.drawString(textBuf, px, ly);
    map.setTextDatum(lgfx::top_left);

    if (placedLabels.size() < placedLabels.capacity())
    {
        placedLabels.push_back({(int16_t)lx, (int16_t)ly, (int16_t)tw, (int16_t)th});
    }
}

/**
 * @brief Enqueues all tiles of the viewport grid into pendingTiles.
 *
 * @details For 3x3 grids uses a spiral order (corners first, centre last) so the
 *          LIFO consumer (mapRenderTask) renders the centre tile first.
 *          For 4x4 grids uses row-major order.
 *
 * @param centerTileIdxX Global X index of the centre tile.
 * @param centerTileIdxY Global Y index of the centre tile.
 * @param type           Tile type to enqueue (TILE_NAV or TILE_PNG).
 */
void Maps::enqueueTileGrid(uint32_t centerTileIdxX, uint32_t centerTileIdxY, TileType type)
{
    const int8_t gridOffset = tilesGrid / 2;
    auto queueTile = [&](int gx, int gy)
    {
        const bool filterWindow = (type == TILE_PNG) || (type == TILE_NAV && isNavTiled());
        if (filterWindow && !tileInWindow(gx, gy))
            return;
        pendingTiles.push_back({(uint32_t)(centerTileIdxX - gridOffset + gx),
                                (uint32_t)(centerTileIdxY - gridOffset + gy),
                                (int16_t)(gx * 256), (int16_t)(gy * 256), type});
    };
    if (tilesGrid == 3)
    {
        for (int i = 0; i < 9; i++)
            queueTile(NAV_SPIRAL_ORDER[i][0], NAV_SPIRAL_ORDER[i][1]);
    }
    else
    {
        for (int dy = 0; dy < tilesGrid; dy++)
            for (int dx = 0; dx < tilesGrid; dx++)
                queueTile(dx, dy);
    }
    pendingTilesNotEmpty = true;
}

/**
 * @brief Initializes and queues the vector viewport for rendering.
 *
 * @details Updates the viewport anchor and queues the complete vector tile grid.
 *
 * @param centerLat Latitude of the viewport center.
 * @param centerLon Longitude of the viewport center.
 * @param zoom Target zoom level.
 * @return true after the viewport state has been prepared.
 */
bool Maps::renderVectorViewport(float centerLat, float centerLon, uint8_t zoom)
{
    const uint32_t centerTileIdxX = lon2tilex(centerLon, zoom);
    const uint32_t centerTileIdxY = lat2tiley(centerLat, zoom);
    const int8_t gridOffset = tilesGrid / 2;
    if (xSemaphoreTakeRecursive(mapMutex, pdMS_TO_TICKS(200)) != pdTRUE)
        return false;

    mapTlX = (float)(centerTileIdxX - gridOffset);
    mapTlY = (float)(centerTileIdxY - gridOffset);
    vectorPending = false;
    vectorSteps.clear();
    vectorZoom = zoom;
    redrawMap = true;
    pendingTiles.clear();
    pendingTilesNotEmpty = false;
    enqueueTileGrid(centerTileIdxX, centerTileIdxY, TILE_NAV);
    xSemaphoreGiveRecursive(mapMutex);
    return true;
}

/**
 * @brief Looks up a vector tile in the LRU cache, loading it from storage on miss.
 *
 * @details On a cache hit, updates lastAccess and pins the entry. On a miss, opens
 *          the zoom-level pack, reads the tile into PSRAM, takes a buffer with
 *          claimCacheBuffer() and inserts the new entry. Only the native pack backend
 *          reaches this path: the MVT one reads each tile through loadMvtTile().
 *
 * @param tileX      Global X tile index.
 * @param tileY      Global Y tile index.
 * @param zoom       Current zoom level.
 * @param outDataSize Output: byte size of the returned buffer.
 * @return Pointer to tile data in PSRAM, or nullptr on failure.
 */
uint8_t* Maps::vectorCacheLookupOrLoad(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outDataSize)
{
    const uint64_t tileHash = tilePoolKeyOf(tileX, tileY, zoom);
    for (int i = 0; i < (int)vectorCache.size(); i++)
    {
        if (vectorCache[i].tileHash == tileHash)
        {
            vectorCache[i].lastAccess = ++cacheCounter;
            vectorCache[i].isPinned = true;
            outDataSize = vectorCache[i].size;
            cacheHits++;
            return vectorCache[i].data;
        }
    }
    cacheMisses++;

    if (!VectMapReader::openPack(zoom))
        return nullptr;

    if (pendingTiles.size() + 1 >= (size_t)tilesGrid && NAV_DATA_CACHE_SIZE >= tilesGrid * tilesGrid)
    {
        if (tryLoadRowByRuns(tileX, tileY, zoom))
        {
            for (int i = 0; i < (int)vectorCache.size(); i++)
            {
                if (vectorCache[i].tileHash == tileHash)
                {
                    vectorCache[i].lastAccess = ++cacheCounter;
                    vectorCache[i].isPinned = true;
                    outDataSize = vectorCache[i].size;
                    return vectorCache[i].data;
                }
            }
        }
    }

    uint32_t offset;
    uint32_t size;

    if (!VectMapReader::findTileInPack(tileX, tileY, offset, size))
        return nullptr;

    size_t capacity = 0;
    const size_t bufferSize = cacheBufferClass(size);
    uint8_t* data = claimCacheBuffer(bufferSize, capacity);
    if (!data)
    {
        data = static_cast<uint8_t*>(heap_caps_aligned_alloc(512, bufferSize, MALLOC_CAP_SPIRAM));
        if (!data)
            return nullptr;
        capacity = bufferSize;
    }

    if (storage.seekAndReadDirect(VectMapReader::packFile, offset, data, size) != size)
    {
        bufferFreeList.push_back({data, capacity});
        return nullptr;
    }

    if (vectorCache.size() >= NAV_DATA_CACHE_SIZE)
    {
        int lru = -1;
        for (int i = 0; i < (int)vectorCache.size(); i++)
        {
            if (!vectorCache[i].isPinned && (lru == -1 || vectorCache[i].lastAccess < vectorCache[lru].lastAccess))
                lru = i;
        }
        if (lru != -1)
        {
            bufferFreeList.push_back({vectorCache[lru].data, vectorCache[lru].capacity});
            vectorCache.erase(vectorCache.begin() + lru);
            cacheEvictions++;
        }
    }

    cacheLoads++;
    vectorCache.push_back({data, size, tileHash, ++cacheCounter, true, 0, capacity});
    outDataSize = size;
    return data;
}

/**
 * @brief Loads every missing tile of one viewport row with one read per tile.
 *
 * Resolves the screen row that contains the requested tile, reads each tile
 * straight into its cache buffer and stores it in the vector cache. Falls back
 * to nothing on any guard failure: the caller then follows the plain per-tile
 * path.
 *
 * @param tileX Global X tile index of the row anchor.
 * @param tileY Global Y tile index of the row anchor.
 * @param zoom  Current zoom level.
 * @return True when the row was loaded from storage.
 */
bool Maps::tryLoadRowByRuns(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    const int32_t tlX = (int32_t)mapTlX;
    const int32_t tlY = (int32_t)mapTlY;
    if (tlX < 0 || tlY < 0)
    {
        return false;
    }
    if ((int32_t)tileX < tlX || (int32_t)tileX >= tlX + (int32_t)tilesGrid)
    {
        return false;
    }
    if ((int32_t)tileY < tlY || (int32_t)tileY >= tlY + (int32_t)tilesGrid)
    {
        return false;
    }

    const uint32_t rowY = (uint32_t)tileY;

    struct CellSlot
    {
        uint32_t x;
        uint32_t offset;
        uint32_t size;
    };
    CellSlot cells[16];
    int cnt = 0;
    for (int c = 0; c < (int)tilesGrid; c++)
    {
        const uint32_t x = (uint32_t)(tlX + c);
        const uint64_t cellHash = tilePoolKeyOf(x, rowY, zoom);
        bool cached = false;
        for (int i = 0; i < (int)vectorCache.size(); i++)
        {
            if (vectorCache[i].tileHash == cellHash)
            {
                cached = true;
                break;
            }
        }
        if (cached)
            continue;
        uint32_t off;
        uint32_t sz;
        if (!VectMapReader::findTileInPack(x, rowY, off, sz))
            continue;
        if (sz == 0)
            continue;
        if (cnt < 16)
        {
            cells[cnt].x = x;
            cells[cnt].offset = off;
            cells[cnt].size = sz;
            cnt++;
        }
    }

    if (cnt == 0)
    {
        return false;
    }

    for (int j = 0; j < cnt; j++)
    {
        const size_t tileSize = cells[j].size;
        const size_t bufferSize = cacheBufferClass(tileSize);
        size_t capacity = 0;
        uint8_t* tileBuf = claimCacheBuffer(bufferSize, capacity);
        if (!tileBuf)
        {
            tileBuf = static_cast<uint8_t*>(heap_caps_aligned_alloc(512, bufferSize, MALLOC_CAP_SPIRAM));
            if (!tileBuf)
                continue;
            capacity = bufferSize;
        }

        if (storage.seekAndReadDirect(VectMapReader::packFile, cells[j].offset, tileBuf, tileSize) != tileSize)
        {
            bufferFreeList.push_back({tileBuf, capacity});
            continue;
        }

        const uint64_t cellHash = tilePoolKeyOf(cells[j].x, rowY, zoom);
        if (vectorCache.size() >= NAV_DATA_CACHE_SIZE)
        {
            int lru = -1;
            for (int i = 0; i < (int)vectorCache.size(); i++)
            {
                if (!vectorCache[i].isPinned && (lru == -1 || vectorCache[i].lastAccess < vectorCache[lru].lastAccess))
                    lru = i;
            }
            if (lru != -1)
            {
                bufferFreeList.push_back({vectorCache[lru].data, vectorCache[lru].capacity});
                vectorCache.erase(vectorCache.begin() + lru);
                cacheEvictions++;
            }
        }
        cacheLoads++;
        vectorCache.push_back({tileBuf, tileSize, cellHash, ++cacheCounter, true, 0, capacity});
    }

    return true;
}

/**
 * @brief Takes the smallest free buffer that still fits the request.
 *
 * @param neededSize Bytes required by the tile.
 * @param outCapacity Capacity of the returned buffer in bytes.
 * @return Buffer pointer, or nullptr when no free buffer fits.
 */
uint8_t* Maps::acquireCacheBuffer(size_t neededSize, size_t& outCapacity)
{
    int best = -1;
    for (int i = 0; i < (int)bufferFreeList.size(); i++)
    {
        if (bufferFreeList[i].capacity < neededSize)
            continue;
        if (best == -1 || bufferFreeList[i].capacity < bufferFreeList[best].capacity)
            best = i;
    }
    if (best == -1)
        return nullptr;
    uint8_t* data = bufferFreeList[best].data;
    outCapacity = bufferFreeList[best].capacity;
    bufferFreeList.erase(bufferFreeList.begin() + best);
    return data;
}

/**
 * @brief Takes a free buffer, evicting the least recently used tile until one fits.
 *
 * @details One unpinned entry is dropped per round, so a pan that needs one more tile keeps
 *          the rest of the window cached.
 *
 * @param neededSize Bytes required by the tile.
 * @param outCapacity Capacity of the returned buffer in bytes.
 * @return Buffer pointer, or nullptr when no free buffer fits and nothing is evictable.
 */
uint8_t* Maps::claimCacheBuffer(size_t neededSize, size_t& outCapacity)
{
    uint8_t* data = acquireCacheBuffer(neededSize, outCapacity);
    while (data == nullptr)
    {
        int lru = -1;
        for (int i = 0; i < (int)vectorCache.size(); i++)
        {
            if (!vectorCache[i].isPinned && (lru == -1 || vectorCache[i].lastAccess < vectorCache[lru].lastAccess))
                lru = i;
        }
        if (lru == -1)
            break;

        bufferFreeList.push_back({vectorCache[lru].data, vectorCache[lru].capacity});
        vectorCache.erase(vectorCache.begin() + lru);
        cacheEvictions++;
        data = acquireCacheBuffer(neededSize, outCapacity);
    }

    return data;
}

/**
 * @brief Decodes all vector features from a tile buffer into featurePool and layers.
 *
 * @details Iterates over each feature header, applies zoom LOD and frustum culling,
 *          then appends accepted features to featurePool and their index to the
 *          corresponding priority layer.
 *
 * @param data     Pointer to the raw tile data in PSRAM.
 * @param dataSize Byte size of the tile data.
 * @param screenX  Horizontal pixel offset of this tile in the sprite.
 * @param screenY  Vertical pixel offset of this tile in the sprite.
 * @param zoom     Current zoom level.
 */
void Maps::decodeVectorFeatures(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom, int16_t clipW, int16_t clipH)
{
    const int16_t cullW = (clipW > 0) ? clipW : (int16_t)tileWidth;
    const int16_t cullH = (clipH > 0) ? clipH : (int16_t)tileHeight;
    uint16_t feature_count;
    memcpy(&feature_count, data + NAV_TILE_HDR_FEAT_COUNT_OFF, 2);
    const uint8_t* p = data + NAV_TILE_HDR_SIZE;
    const uint8_t* end = data + dataSize;
    for (uint16_t i = 0; i < feature_count; i++)
    {
        if (p + NAV_FEAT_HDR_FIXED_SIZE > end)
            break;
        uint8_t geomType = p[NAV_FEAT_GEOM_OFF];
        uint8_t colorIdx = p[NAV_FEAT_COLOR_IDX_OFF];
        uint8_t zp = p[NAV_FEAT_ZP_OFF];
        uint8_t wp = p[NAV_FEAT_WP_OFF];
        uint8_t bx1 = p[NAV_FEAT_BX1_OFF];
        uint8_t by1 = p[NAV_FEAT_BY1_OFF];
        uint8_t bx2 = p[NAV_FEAT_BX2_OFF];
        uint8_t by2 = p[NAV_FEAT_BY2_OFF];

        const uint8_t* hp = p + NAV_FEAT_HDR_FIXED_SIZE;
        uint32_t ccVar = 0;
        uint32_t psVar = 0;
        if (!VectMapReader::readVarIntU(hp, end, ccVar) || !VectMapReader::readVarIntU(hp, end, psVar))
            break;
        uint16_t cc = (uint16_t)ccVar;
        uint16_t ps = (uint16_t)psVar;
        const uint8_t* payload = hp;
        if (payload + ps > end)
            break;
        uint16_t colorRgb565 = VectMapReader::paletteColor(colorIdx);

        if ((zp >> 4) <= zoom)
        {
            if (screenX + bx2 < 0 || screenX + bx1 > cullW || screenY + by2 < 0 || screenY + by1 > cullH)
            {
                p = payload + ps;
                continue;
            }
            int16_t dimX = bx2 - bx1;
            int16_t dimY = by2 - by1;
            uint8_t minDim = (zoom >= 9 && zoom <= 11) ? 3 : 1;
            if ((geomType == (uint8_t)NavGeomType::Polygon || geomType == (uint8_t)NavGeomType::LineString) && dimX < minDim && dimY < minDim)
            {
                p = payload + ps;
                continue;
            }

            bool hasCasingHdr = (wp & 0x80) != 0;
            if (geomType == (uint8_t)NavGeomType::Polygon && !hasCasingHdr)
            {
                uint32_t areaCullThreshold = getPolygonAreaCullThreshold(zoom);
                if (areaCullThreshold > 0 && (uint32_t)dimX * (uint32_t)dimY < areaCullThreshold)
                {
                    p = payload + ps;
                    continue;
                }
            }
            if (featurePool.size() < MAX_FEATURE_POOL_SIZE)
            {
                uint16_t poolIdx = (uint16_t)featurePool.size();
                bool hasCasing = hasCasingHdr;
                featurePool.push_back({(uint8_t*)payload, (NavGeomType)geomType, ps, cc, screenX, screenY, colorRgb565, (uint8_t)(wp & 0x7F), hasCasing, bx1, by1, bx2, by2, (uint8_t)(zp & 0x0F), false});
                uint8_t priority = zp & 0x0F;
                if (priority < 16)
                {
                    if (geomType == (uint8_t)NavGeomType::Text)
                        layersText[priority].push_back(poolIdx);
                    else
                        layers[priority].push_back(poolIdx);
                    if (geomType == (uint8_t)NavGeomType::LineString && hasCasing)
                        layersCasing[priority].push_back(poolIdx);
                }
            }
        }
        p = payload + ps;
    }
}

#if defined(CONFIG_IDF_TARGET_ESP32P4)
/**
 * @brief Paints the priority-0 ground polygons that cover a whole tile with the PPA.
 *
 * @details Runs before the first CPU raster write of the pass. Only features whose decoded
 *          bounding box covers the entire tile and that have no rings (holes) are candidates;
 *          anything else stays in the scanline path. Filled features are marked so
 *          renderVectorPolygon() skips their fill. Each tile's cache lines are invalidated
 *          (M2C) before its DMA write, so the rest of the sprite keeps its contents.
 *
 * @return Number of tiles painted by DMA.
 */
uint32_t Maps::ppaFillPrio0Tiles()
{
    if (!ppaFillClient)
        return 0;

    uint8_t* buf = static_cast<uint8_t*>(mapTempSprite.getBuffer());
    if (!buf)
        return 0;

    const uint32_t spriteW = (uint32_t)tileWidth;
    const uint32_t spriteH = (uint32_t)tileHeight;
    const uint32_t tileSize = (uint32_t)mapTileSize;
    uint32_t filled = 0;

    for (uint16_t idx : layers[0])
    {
        FeatureRef& feat = featurePool[idx];
        if (feat.ppaFilled || feat.geomType != NavGeomType::Polygon)
            continue;
        if (feat.coordCount < 3 || feat.coordCount > MAX_POLYGON_POINTS)
            continue;
        if (feat.coordCount * 2 > decodedCoords.capacity())
            continue;
        if (feat.tileOffsetX < 0 || feat.tileOffsetY < 0)
            continue;
        if ((uint32_t)feat.tileOffsetX + tileSize > spriteW || (uint32_t)feat.tileOffsetY + tileSize > spriteH)
            continue;

        int16_t* coords = decodedCoords.data();
        uint8_t* p = feat.ptr;
        const uint8_t* coordEnd = feat.ptr + feat.payloadSize;
        int32_t curX = 0;
        int32_t curY = 0;
        bool coordsOk = true;
        for (uint16_t i = 0; i < feat.coordCount; i++)
        {
            int32_t dX;
            int32_t dY;
            if (!VectMapReader::readVarInt(p, coordEnd, dX) || !VectMapReader::readVarInt(p, coordEnd, dY))
            {
                coordsOk = false;
                break;
            }
            curX += VectMapReader::decodeZigZag(dX);
            curY += VectMapReader::decodeZigZag(dY);
            coords[i * 2] = (int16_t)(feat.tileOffsetX + (curX >> 4));
            coords[i * 2 + 1] = (int16_t)(feat.tileOffsetY + (curY >> 4));
        }

        if (!coordsOk)
            continue;

        int minPx = INT_MAX;
        int maxPx = INT_MIN;
        int minPy = INT_MAX;
        int maxPy = INT_MIN;
        for (uint16_t i = 0; i < feat.coordCount; i++)
        {
            const int cx = coords[i * 2];
            const int cy = coords[i * 2 + 1];
            if (cx < minPx)
                minPx = cx;
            if (cx > maxPx)
                maxPx = cx;
            if (cy < minPy)
                minPy = cy;
            if (cy > maxPy)
                maxPy = cy;
        }

        const int tileX0 = (int)feat.tileOffsetX;
        const int tileY0 = (int)feat.tileOffsetY;
        if (minPx > tileX0 || minPy > tileY0 ||
            maxPx < tileX0 + (int)tileSize - 1 || maxPy < tileY0 + (int)tileSize - 1)
            continue;

        const size_t ringOffset = (size_t)(p - feat.ptr);
        if (ringOffset + 2 <= feat.payloadSize)
        {
            const size_t ringBytesAvail = feat.payloadSize - ringOffset;
            const uint16_t ringCount = (uint16_t)(p[0] | (p[1] << 8));
            if (ringCount > 1 && (size_t)(2 + (size_t)ringCount * 2) <= ringBytesAvail)
                continue;
        }

        esp_cache_msync(buf + ((size_t)feat.tileOffsetY * spriteW + feat.tileOffsetX) * 2,
                        (size_t)tileSize * tileSize * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
        ppa_fill_oper_config_t cfg = {};
        cfg.fill_argb_color.val = spriteColorToArgb8888(feat.color);
        cfg.out.buffer = buf;
        cfg.out.buffer_size = spriteW * spriteH * 2;
        cfg.out.pic_w = spriteW;
        cfg.out.pic_h = spriteH;
        cfg.out.block_offset_x = (uint32_t)feat.tileOffsetX;
        cfg.out.block_offset_y = (uint32_t)feat.tileOffsetY;
        cfg.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
        cfg.fill_block_w = tileSize;
        cfg.fill_block_h = tileSize;
        cfg.mode = PPA_TRANS_MODE_BLOCKING;
        if (ppa_do_fill(ppaFillClient, &cfg) != ESP_OK)
            continue;

        feat.ppaFilled = true;
        filled++;
    }

    return filled;
}
#endif

/**
 * @brief Fetches and decodes a single vector tile from cache or storage.
 *
 * @param tileX   The global X index of the tile.
 * @param tileY   The global Y index of the tile.
 * @param zoom    The current map zoom level.
 * @param screenX The horizontal pixel offset on the target sprite.
 * @param screenY The vertical pixel offset on the target sprite.
 * @param map     The target sprite.
 */
void Maps::renderVectorTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, int16_t screenX, int16_t screenY, MapCanvas &map)
{
    if (mvtBackend)
    {
        size_t mvtSize = 0;
        const int64_t mvtLoadMarkUs = esp_timer_get_time();
        uint8_t* mvtData = loadMvtTile(tileX, tileY, zoom, mvtSize);
        const uint32_t mvtLoadUs = (uint32_t)(esp_timer_get_time() - mvtLoadMarkUs);
        decLoadUs += mvtLoadUs;
        if (mvtLoadUs > decLoadMaxUs)
            decLoadMaxUs = mvtLoadUs;
        if (!mvtData)
        {
            map.fillRect(screenX, screenY, mapTileSize, mapTileSize, mapBackgroundColor);
            ESP_LOGW(TAG, "MVT tile %u/%u/%u at %d,%d not drawn: %s", (unsigned)zoom, (unsigned)tileX,
                     (unsigned)tileY, screenX, screenY, PmtilesReader::lastError());
            return;
        }
        const int64_t mvtDecodeMarkUs = esp_timer_get_time();
        decodeVectorFeaturesMvt(mvtData, mvtSize, screenX, screenY, zoom);
        decDecUs += (uint32_t)(esp_timer_get_time() - mvtDecodeMarkUs);
        return;
    }

    size_t dataSize = 0;
    const int64_t loadMarkUs = esp_timer_get_time();
    uint8_t* data = vectorCacheLookupOrLoad(tileX, tileY, zoom, dataSize);
    const uint32_t loadUs = (uint32_t)(esp_timer_get_time() - loadMarkUs);
    decLoadUs += loadUs;
    if (loadUs > decLoadMaxUs)
        decLoadMaxUs = loadUs;
    if (!data || dataSize < NAV_TILE_HDR_SIZE)
        return;
    const int64_t decodeMarkUs = esp_timer_get_time();
    decodeVectorFeatures(data, dataSize, screenX, screenY, zoom);
    decDecUs += (uint32_t)(esp_timer_get_time() - decodeMarkUs);
}