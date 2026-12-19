/**
 * @file maps.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  Maps draw class
 * @version 0.3.3
 * @date 2026-11
 */

#pragma once

#include <cstdint>
#include <vector>
#include <algorithm>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "mapCanvas.hpp"
#include "gpsMath.hpp"
#include "settings.hpp"
#include "compass.hpp"
#include "mapVars.h"
#include "storage.hpp"
#include "vectMapReader.hpp"
#include "PsramAllocator.hpp"

struct wayPoint;

inline constexpr int16_t statusBarHeight = 27;

inline constexpr uint16_t mapBackgroundColor = 0xF7BE;

/**
 * @class Maps
 * @brief Class for handling map rendering and display
 */
class Maps
{
private:
    /** @brief Tile identified by column, row, zoom and file path. */
    struct MapTile
    {
        char file[255];
        uint32_t tilex;
        uint32_t tiley;
        uint8_t zoom;
        float lat;
        float lon;
    };

    /** @brief Geographic bounds in degrees. */
    struct tileBounds
    {
        float lat_min;
        float lat_max;
        float lon_min;
        float lon_max;
    };

    /** @brief Position in pixels. */
    struct ScreenCoord
    {
        int16_t posX;
        int16_t posY;
    };

    /** @brief Screen box taken by a drawn label, for collision tests. */
    struct LabelRect
    {
        int16_t x;
        int16_t y;
        int16_t w;
        int16_t h;
    };

    /** @brief Label anchored in a tile; textW is 0 until the text is measured. */
    struct TileLabel
    {
        int16_t x;
        int16_t y;
        uint16_t color;
        uint8_t width;
        uint8_t priority;
        uint16_t textW;
        uint16_t textH;
        char text[128];
    };

    /** @brief Coverage of one rendered label, kept so each frame only has to blend it. */
    struct LabelMask
    {
        uint8_t* alpha;
        uint32_t use;
        uint16_t width;
        uint16_t height;
        uint8_t size;
        char text[128];
    };

    static constexpr uint16_t mapTileSize = 256;
    tileBounds totalBounds;
    uint16_t wptPosX = 0xFFFF;
    uint16_t wptPosY = 0xFFFF;
    MapCanvas mapSprite = MapCanvas(mapCanvasParent());
    MapCanvas tileDecodeSprite = MapCanvas(mapCanvasParent());
    MapCanvas labelSprite = MapCanvas(mapCanvasParent());
    uint8_t* fontData = nullptr;
    uint8_t* labelSpriteBuf = nullptr;
    bool labelSpriteReady = false;
    float destLat = 0.0f;
    float destLon = 0.0f;
    bool hasWaypoint = false;
    uint8_t zoomLevel = 0;
    ScreenCoord navArrowPosition;

    static uint16_t lon2posx(float f_lon, uint8_t zoom, uint16_t tileSize);
    static uint16_t lat2posy(float f_lat, uint8_t zoom, uint16_t tileSize);
    static uint32_t lon2tilex(float f_lon, uint8_t zoom);
    static uint32_t lat2tiley(float f_lat, uint8_t zoom);
    static float tilex2lon(uint32_t tileX, uint8_t zoom);
    static float tiley2lat(uint32_t tileY, uint8_t zoom);

    tileBounds getTileBounds(uint32_t tileX, uint32_t tileY, uint8_t zoom);
    bool isCoordInBounds(float lat, float lon, tileBounds bound);
    ScreenCoord coord2ScreenPos(float lon, float lat, uint8_t zoomLevel, uint16_t tileSize);
    ScreenCoord gpsGridPosition(float lon, float lat);
    void coords2map(float lat, float lon, const tileBounds& bound, uint16_t *pixelX, uint16_t *pixelY);
    void panMap(int8_t dx, int8_t dy);
    void viewCenterLatLon(float& lat, float& lon) const;
    void anchorOffsetAt(float lat, float lon);
    uint16_t darkenRGB565(const uint16_t color, const float amount = 0.4f);
    void fillPolygonGeneral(MapCanvas &map, const int *px, const int *py, const int numPoints, const uint16_t color, const int xOffset, const int yOffset, uint16_t ringCount = 1, const uint16_t* ringEnds = nullptr, const int clipX0 = 0, const int clipX1 = 0x7FFF, const int clipY0 = 0, const int clipY1 = 0x7FFF);

    float mapTilt;
    float tiltCos;
    float focalLength;
    bool scrolling = false;
    bool use3DCache = false;

    bool skyPainted = false;

    bool isNavActive() const;
    bool isNavTiled() const;
    void update3DCache();
    void apply3DPerspective(uint16_t heading);
    void preloadTiles(int8_t dirX, int8_t dirY);
    bool renderVectorViewport(float centerLat, float centerLon, uint8_t zoom);
    uint8_t* loadMvtTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize);
    void readNextTileAhead(uint8_t zoom);
    bool ensureMvtBuffers();
    bool ensureMvtScratch();
    void growMvtScratch(size_t bytes);
    bool ensureMvtArena();
    void releaseMvtBuffers();
    void releaseMvtMemory(bool keepArena = false);
    bool reserveMvtArenaBlock();
    bool takeMvtArenaBlock();
    void resetMvtArena();
    void shiftMvtCells(int32_t dx, int32_t dy, uint32_t keepCells);
    void decodeVectorFeaturesMvt(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom);

public:
    bool lendRouteMemory();
    void reclaimRouteMemory();

    uint16_t tileWidth;
    uint16_t tileHeight;
    uint8_t tilesGrid;

    void* mapBuffer;
    uint16_t mapScrHeight;
    uint16_t mapScrWidth;
    volatile bool redrawMap = true;
    volatile bool mapComposePending = false;
    int32_t mapClimbShift = 0;
    bool followGps = true;
    float manualHeading = 0.0f;
    bool isMapFound = false;
    MapTile oldMapTile;
    MapTile currentMapTile;
    int16_t tileX = 0;
    int16_t tileY = 0;
    int16_t lastTileX = 0;
    int16_t lastTileY = 0;
    uint16_t lastRenderedHeading;
    ScreenCoord lastRenderedArrowPos;
    int16_t offsetX = 0;
    int16_t offsetY = 0;
    int16_t displayOffsetX = 0;
    int16_t displayOffsetY = 0;
    int16_t pendingDx = 0;
    int16_t pendingDy = 0;
    float velocityX = 0.0f;
    float velocityY = 0.0f;
    const float friction = 0.95f;
    bool scrollUpdated = false;

    EventGroupHandle_t mapEventGroup;
    static const uint32_t MAP_EVENT_START = (1 << 0);
    static const uint32_t MAP_EVENT_DONE  = (1 << 1);
    static const uint32_t MAP_EVENT_ERROR = (1 << 2);
    static const uint32_t MAP_EVENT_FREE  = (1 << 3);
    static constexpr uint8_t MAX_TILES_GRID = 5;

    Maps();
    MapTile getMapTile(float lon, float lat, uint8_t zoomLevel, int8_t offsetX, int8_t offsetY);
    void initMap(uint16_t mapWidth, uint16_t mapHeight);
    void createMapScrSprites();
    void generateMap(uint8_t zoom);
    void requestGenerate(uint8_t zoom);
    void composeMap();
    bool displayMap();
    void setWaypoint(float wptLat, float wptLon);
    /** @brief Whether a destination waypoint is set. */
    bool getHasWaypoint() const { return hasWaypoint; }
    void updateMap();
    void centerOnGps(float lat, float lon);
    void scrollMap(int16_t dx, int16_t dy);
    void resetScrollState();

private:
    void initResources();
    void reserveVectorPools();
    void loadMapFont();

    /** @brief Decoded vector feature queued for drawing; a text keeps its measured size in the box, 0 until then. */
    struct FeatureRef
    {
        uint8_t* ptr;
        NavGeomType geomType;
        uint16_t payloadSize;
        uint16_t coordCount;
        int16_t tileOffsetX;
        int16_t tileOffsetY;
        uint16_t color;
        uint8_t width;
        bool casing;
        uint8_t x1;
        uint8_t y1;
        uint8_t x2;
        uint8_t y2;
        uint8_t priority;
    };

    /** @brief Vector tile kept in the PSRAM cache. */
    struct NavDataCache
    {
        uint8_t* data;
        size_t size;
        uint64_t tileHash;
        uint32_t lastAccess;
        bool isPinned;
        uint8_t pinLeft;
        size_t capacity;
    };

    /** @brief Released tile buffer kept for reuse. */
    struct NavFreeBuffer
    {
        uint8_t* data;
        size_t capacity;
    };

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    static const uint8_t NAV_DATA_CACHE_SIZE = 48;
#else
    static const uint8_t NAV_DATA_CACHE_SIZE = 12;
#endif
    /** @brief Entries, bytes and free PSRAM left that bound the growth of the tile cache. */
    static const uint8_t CACHE_GROW_ENTRIES = 48;
    static const size_t CACHE_GROW_BYTES = 2u * 1024u * 1024u;
    static const size_t CACHE_FREE_FLOOR_BYTES = 4u * 1024u * 1024u;
    std::vector<NavDataCache, PsramAllocator<NavDataCache>> vectorCache;
    std::vector<NavFreeBuffer, PsramAllocator<NavFreeBuffer>> bufferFreeList;
    /** @brief Native tile on its way from the SD, out of the cache until it is taken. */
    struct NavReadAhead
    {
        uint8_t* data;
        size_t size;
        size_t capacity;
        uint64_t tileHash;
        FILE* file;
        uint32_t offset;
        bool done;
    };
    NavReadAhead navReadAhead = {};
    uint32_t cacheCounter = 0;
    uint64_t lastPrefetchHash = 0;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    /** @brief Zoom, centre tile and direction of the last prefetch. */
    struct PrefetchRingKey
    {
        uint32_t zoom;
        uint32_t tileX;
        uint32_t tileY;
        uint8_t dirSector;
    };
    bool prefetchRingValid = false;
    PrefetchRingKey lastPrefetchRingKey = {0, 0, 0, 0};
#endif

    static const uint16_t MAX_POLYGON_POINTS = 10240;
    // L12 (buildings) reached 28350 indexes in a z13 tile, past the pool quarter.
    static const uint32_t MAX_LAYER_INDEXES = 32768;
    static const uint32_t MAX_FEATURE_POOL_SIZE = 49152;
    static const uint16_t MAX_PLACED_LABELS = 512;
    static constexpr uint8_t TILE_LABEL_SLOTS = MAX_TILES_GRID * MAX_TILES_GRID;
    static constexpr uint16_t LABEL_SPRITE_W = 512;
    static constexpr uint16_t LABEL_SPRITE_H = 64;
    static constexpr uint8_t LABEL_MASK_SLOTS = 64;
    static const uint16_t EDGE_POOL_RESERVE = 512;
    static const uint8_t MVT_ARENA_BLOCK_COUNT = 6;

    std::vector<int, PsramAllocator<int>> projBuf32X;
    std::vector<int, PsramAllocator<int>> projBuf32Y;
    std::vector<int16_t, PsramAllocator<int16_t>> decodedCoords;
    std::vector<FeatureRef, PsramAllocator<FeatureRef>> featurePool;
    std::vector<uint16_t, PsramAllocator<uint16_t>> layers[16];
    std::vector<uint16_t, PsramAllocator<uint16_t>> layersCasing[16];
    std::vector<uint16_t, PsramAllocator<uint16_t>> layersText[16];
    uint32_t decoded3DCells = 0;    ///< Grid cells the layers hold for the 3D, 0 when stale.
    int32_t decoded3DTlX = 0;       ///< Grid origin column of those cells.
    int32_t decoded3DTlY = 0;       ///< Grid origin row of those cells.
    uint8_t decoded3DZoom = 0;      ///< Zoom of those cells.
    bool tiles2DSkipped = false;    ///< The 3D view left queued 2D tiles unpainted.
    std::vector<uint16_t, PsramAllocator<uint16_t>> ringEndsCache;
    std::vector<LabelRect, PsramAllocator<LabelRect>> placedLabelsCache;
    std::vector<TileLabel, PsramAllocator<TileLabel>> tileLabels[TILE_LABEL_SLOTS];
    std::vector<LabelMask, PsramAllocator<LabelMask>> labelMasks;
    uint32_t labelMaskClock = 0;
    uint32_t labelMaskFrame = 0;
    uint32_t labelMaskKeep = 0;

    void startLabelFrame();
    const uint8_t* labelMask(const TileLabel& label, float scale, int tw, int th);
    void blendLabel(const uint8_t* alpha, int tw, int th, int x, int y, uint16_t color);

    void renderVectorLine(const FeatureRef& ref, MapCanvas& map, bool isCasing = false);
    void renderVectorPolygon(const FeatureRef& ref, MapCanvas& map);
    static bool coversWholeTile(const FeatureRef& ref);
    void renderVectorPoint(const FeatureRef& ref, MapCanvas& map);
    void latLonToPixel(float lat, float lon, int16_t& px, int16_t& py);
    bool trackViewBounds(tileBounds& bounds);

    /**
     * @brief Grid-canvas to destination mapping used when painting the tile viewport.
     *
     * @details Either a plain translation (crop) or the rotation around the pivot, so the
     *          track, the waypoint and the tiles land on the same pixels. Built once per frame
     *          by buildViewXform() and read by the paint and by the prefetch, which have to
     *          agree on which tiles reach the window.
     */
    struct ViewXform
    {
        int16_t offX = 0;
        int16_t offY = 0;
        bool rotate = false;
        float cosA = 1.0f;
        float sinA = 0.0f;
        float pivX = 0.0f;
        float pivY = 0.0f;
    };

    /**
     * @brief Ground-plane to viewport mapping of the pseudo-3D pass.
     *
     * @details The terrain and the overlays share it, so an overlay lands on its ground point.
     */
    struct P3DView
    {
        uint16_t* buffer = nullptr;
        uint32_t stride = 0;
        int16_t width = 0;
        int16_t height = 0;
        int16_t horizonY = 0;
        float spanY = 0.0f;
        float halfWidth = 0.0f;
        float gpsX = 0.0f;
        float gpsY = 0.0f;
        float cosH = 1.0f;
        float sinH = 0.0f;
        float cosTilt = 1.0f;
        float depth = 0.0f;
        int16_t clipTop = 0;
        float trackHalf = 3.5f;
    };

    void viewPoint(const ViewXform* view, int16_t cx, int16_t cy, int16_t& vx, int16_t& vy) const;
    bool project3DPointF(const P3DView& view, float gx, float gy, float& px, float& py,
                         float& scale) const;
    bool project3DPoint(const P3DView& view, float gx, float gy, int16_t& sx, int16_t& sy,
                        float& scale) const;
    void ribbonBegin(uint16_t* buf, uint32_t stride, int16_t width, int16_t height,
                     int16_t clipTop, uint16_t rawColor);
    void p3dRibbonBegin(const P3DView& view, uint16_t rawColor);
    void ribbonAdd(float x, float y, float half);
    void ribbonEnd();
    void draw3DGroundLine(const P3DView& view, float x0, float y0, float x1, float y1);
    void draw3DTrack(const P3DView& view);
    void draw3DWaypoint(const P3DView& view);
    void draw3DTileLabels(const P3DView& view);
    void draw3DVectorGround(const P3DView& view, uint16_t skyRaw, uint16_t paperRaw);
    void draw3DVectorTerrain(const P3DView& view, int32_t tlX, int32_t tlY);
    bool ground3DVisible(const P3DView& view, float x0, float y0, float x1, float y1) const;
    uint32_t project3DRing(const P3DView& view, const int16_t* coords, uint32_t count,
                           float originX, float originY, uint32_t used);
    void draw3DVectorPolygon(const P3DView& view, const FeatureRef& ref);
    void draw3DVectorLine(const P3DView& view, const FeatureRef& ref, bool isCasing);
    void draw3DVectorPoint(const P3DView& view, const FeatureRef& ref);
    void drawTileLabels(const ViewXform& view);
    template <typename VisitFn>
    void forEachTileLabel(VisitFn visit);
    bool labelCollides(int16_t boxX, int16_t boxY, int16_t boxW, int16_t boxH) const;
    bool measureTileLabel(TileLabel& label, int& tw, int& th);
    bool readTextFeature(const FeatureRef& feat, TileLabel& label) const;
    void sort3DLabels();
    bool ensureLabelSprite();
    uint8_t trackWidthPx() const;
    /** @brief Zoom the track points are projected at once; every map zoom is a shift away from it. */
    static constexpr uint8_t TRACK_WORLD_ZOOM = 20;
    void trackPointPixel(wayPoint& point, int16_t& px, int16_t& py);
    template <typename BeginFn, typename EndFn, typename SegmentFn>
    void forEachTrackSegment(BeginFn begin, EndFn end, SegmentFn segment);
    void drawTrack(MapCanvas& map, const ViewXform* view);
    void drawWaypoint(MapCanvas& map, const ViewXform* view);

public:
    void redrawTrack();
    /** @brief Whether tiles are still waiting to be rendered. */
    bool isRendering() const { return pendingTilesNotEmpty; }
    /** @brief Whether the pseudo-3D view is in use. */
    bool is3DActive() const { return use3DCache; }
    /** @brief Handle of the map render task. */
    TaskHandle_t renderTaskHandle() const { return mapRenderTaskHandle; }

private:
    /** @brief Backend of a queued tile. */
    enum TileType
    {
        TILE_NAV,
        TILE_PNG
    };

    /** @brief Tile waiting to be rendered. */
    struct PendingTile
    {
        uint32_t x;
        uint32_t y;
        TileType type;
    };

    std::vector<PendingTile> pendingTiles;
    SemaphoreHandle_t mapMutex;
    TaskHandle_t mapRenderTaskHandle;
    volatile bool mapGeneratePending = false;
    volatile uint8_t mapGenerateZoom = 0;
    static void mapRenderTask(void* pvParameters);
    bool renderWorkPending() const;
    void restartRenderPass(bool zoomChanged);
    bool drainPendingTiles();
    void updateRasterBounds(int32_t tlX, int32_t tlY);
    void publishRasterFrame();
    void prepareVectorFrame();
    void closeVectorPass(int64_t passStartUs);
    void prefetchTile();
    bool ensureTilePool();
    int8_t tilePoolFind(uint32_t tileX, uint32_t tileY, uint8_t zoom);
    int8_t tilePoolClaim(uint32_t tileX, uint32_t tileY, uint8_t zoom);
    int8_t tileSlot(uint32_t tileX, uint32_t tileY, uint8_t zoom, bool fill, uint32_t* paintUs = nullptr);
    bool produceTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs);
    bool fillNavTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs = nullptr);
    static constexpr size_t kTileBytes = (size_t)mapTileSize * mapTileSize * 2;
    uint8_t* tilePixels(int8_t slot) const;
    bool tileInWindow(int gx, int gy, int16_t slack = -1) const;
    bool tileOverlaps(int gx, int gy, int16_t marginX, int16_t marginY) const;
    bool stageTile(uint32_t tileX, uint32_t tileY, uint8_t zoom);
    void composeTileViewport();
    void composeTileRotated(const ViewXform& view);
    uint16_t resolveMapHeading(uint16_t gpsHeading);
    bool buildViewXform(ViewXform& view);
    bool tileReachesRotated(const ViewXform& view, int gx, int gy) const;
    void prefetchGridTile(const ViewXform& view);
    uint8_t tilePoolNeededSlots(bool wholeTurn = true) const;
    void enqueueTileGrid(uint32_t centerTileIdxX, uint32_t centerTileIdxY, TileType type);
    uint8_t* vectorCacheLookupOrLoad(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outDataSize);
    static void navReadAheadJob(void* argument);
    void startNavReadAhead(uint32_t tileX, uint32_t tileY, uint8_t zoom);
    void takeNavReadAhead();
    uint8_t* acquireCacheBuffer(size_t neededSize, size_t& outCapacity);
    uint8_t* claimCacheBuffer(size_t neededSize, size_t& outCapacity);
    bool evictCacheEntry();
    bool cacheCanGrow(size_t extraBytes) const;
    uint8_t* allocCacheBuffer(size_t tileSize, size_t& outCapacity);
    void storeCacheEntry(uint8_t* data, size_t size, uint64_t tileHash, size_t capacity);
    bool resolveMoveDirection(float& dirTileX, float& dirTileY, uint32_t& centerTileX, uint32_t& centerTileY);
    void prefetchNextTile();
    void decodeVectorFeatures(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom, int16_t clipW = 0, int16_t clipH = 0);
    static void drawThickLine(MapCanvas& map, int16_t x0, int16_t y0,
                              int16_t x1, int16_t y1, uint8_t width, uint16_t color);

    uint8_t vectorZoom;
    bool vectorNeedsRender;
    bool mvtBackend = false;
    bool vectorBackendOpen = false;
    uint8_t* mvtBlocks[MVT_ARENA_BLOCK_COUNT] = { nullptr };
    size_t mvtBlockBytes[MVT_ARENA_BLOCK_COUNT] = { 0 };
    uint8_t mvtBlockCount = 0;
    uint8_t mvtBlockIndex = 0;
    uint8_t* mvtArena = nullptr;
    size_t mvtArenaSize = 0;
    size_t mvtArenaUsed = 0;
    uint8_t* mvtTileBuffer = nullptr;
    size_t mvtTileBufferSize = 0;
    float mapTlX;
    float mapTlY;
    volatile bool pendingTilesNotEmpty = false;

    /** @brief Polygon edge of the scanline filler. */
    struct Edge
    {
        int yMax;
        int xVal;
        int slope;
        int nextInBucket;
        int nextActive;
    };

    std::vector<int, InternalFirstAllocator<int>> edgeBuckets;
    std::vector<Edge, InternalFirstAllocator<Edge>> edgePool;
};