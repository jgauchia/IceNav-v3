/**
 * @file vectorSource.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  The custom vector map source: its tile cache, read ahead, prefetch and decoder
 * @version 0.4.0
 * @date 2026-12
 */

#include "mapSource.hpp"
#include "tileWorker.hpp"
#include "vectMapReader.hpp"
#include "varint.hpp"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

extern Gps gps;
extern Storage storage;

static const char* TAG = "MAPS";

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

/**
 * @brief Minimum polygon area drawn at a zoom level.
 *
 * @param zoom Zoom level.
 * @return Area threshold, 0 to draw everything.
 */
static uint32_t getPolygonAreaCullThreshold(uint8_t zoom)
{
    if (zoom <= 12)
        return 256;
    if (zoom <= 15)
        return 64;
    return 0;
}

/**
 * @brief Reserves the feature pools and the room of the tile cache, and opens the pack of the start-up zoom.
 *
 * @details Runs before the render task starts, so nothing else uses the reader. The pack stays open for the first pass.
 */
void Maps::VectorSource::start()
{
    maps.reserveVectorPools();
    vectorCache.reserve(CACHE_GROW_ENTRIES);
    bufferFreeList.reserve(CACHE_GROW_ENTRIES);
    oldFormat = !VectMapReader::openPack(::zoom) && VectMapReader::isOldFormat();
}

/**
 * @brief Opens the custom vector map pack of the zoom; a new zoom empties the tile cache.
 *
 * @param zoom        Zoom level of the pass.
 * @param zoomChanged True on the first pass of a new zoom.
 */
void Maps::VectorSource::openZoom(uint8_t zoom, bool zoomChanged)
{
    takeVectorReadAhead();
    if (zoomChanged)
    {
        for (auto& entry : vectorCache)
            heap_caps_free(entry.data);

        vectorCache.clear();
        for (auto& freeBuf : bufferFreeList)
            heap_caps_free(freeBuf.data);

        bufferFreeList.clear();
    }
    VectMapReader::openPack(zoom);
}

/**
 * @brief Reads a custom vector map tile from the cache, or from the pack on a miss.
 *
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param outSize Output: byte size of the tile.
 * @return Tile data, or nullptr when the pack lacks it or it is too short.
 */
const uint8_t* Maps::VectorSource::readTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize)
{
    const uint8_t* data = vectorCacheLookupOrLoad(tileX, tileY, zoom, outSize);
    return (outSize < VECTOR_TILE_HDR_SIZE) ? nullptr : data;
}

/**
 * @brief Looks a tile up in the custom vector map pack of its zoom.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return Unknown when the pack does not open or cannot be read.
 */
MapCoverage Maps::VectorSource::tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    takeVectorReadAhead();
    uint32_t offset = 0;
    uint32_t size = 0;
    if (!VectMapReader::openPack(zoom))
        return MapCoverage::Unknown;
    if (VectMapReader::findTileInPack(tileX, tileY, offset, size))
        return MapCoverage::Covered;
    return VectMapReader::isTileMissing() ? MapCoverage::Missing : MapCoverage::Unknown;
}

/**
 * @brief Tells a tile out of the map from one the generator left out because it had nothing to draw.
 *
 * @details The tile of the zoom before tells them apart. The pack of the zoom is put back in use: its palette is needed.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return True when neither the pack of the zoom nor the one of the zoom before has the place.
 */
bool Maps::VectorSource::isOutOfMap(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    if (tileCoverage(tileX, tileY, zoom) != MapCoverage::Missing)
        return false;

    const uint8_t outerZoom = prevZoomOf(MapKind::Vector, zoom);
    if (outerZoom == zoom)
        return true;
    const uint8_t levels = zoom - outerZoom;
    const MapCoverage outer = tileCoverage(tileX >> levels, tileY >> levels, outerZoom);
    VectMapReader::openPack(zoom);
    return outer != MapCoverage::Covered;
}

/**
 * @brief Lets the cache evict the tiles of the pass once their pin runs out.
 */
void Maps::VectorSource::endPass()
{
    for (auto& entry : vectorCache)
    {
        if (entry.pinLeft > 0)
            entry.pinLeft--;
        else
            entry.isPinned = false;
    }
}

/**
 * @brief Puts a 3D cell in the cache.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return True when the tile was not in the cache.
 */
bool Maps::VectorSource::loadCell(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    const bool cached = findCacheEntry(tilePoolKeyOf(tileX, tileY, zoom)) != nullptr;
    size_t dataSize = 0;
    vectorCacheLookupOrLoad(tileX, tileY, zoom, dataSize);
    return !cached;
}

/**
 * @brief Opens the pack and pins the cache tiles of the given 3D cells.
 *
 * @details A tile found in the cache does not open the pack, and without its palette every colour index would
 *          decode as white. The features of the cells already decoded point into their cache buffers: pinned
 *          before a new cell loads, so the load cannot evict them.
 *
 * @param tlX   Column of the top left tile of the grid.
 * @param tlY   Row of the top left tile of the grid.
 * @param zoom  Zoom level of the grid.
 * @param cells Cells to pin, as bits of the grid.
 */
void Maps::VectorSource::holdCells(int32_t tlX, int32_t tlY, uint8_t zoom, uint32_t cells)
{
    takeVectorReadAhead();
    VectMapReader::openPack(zoom);

    const int cellCount = maps.tilesGrid * maps.tilesGrid;
    for (int cell = 0; cell < cellCount; cell++)
    {
        if ((cells & (1u << cell)) == 0)
            continue;
        size_t pinSize = 0;
        vectorCacheLookupOrLoad((uint32_t)(tlX + cell % maps.tilesGrid), (uint32_t)(tlY + cell / maps.tilesGrid),
                                zoom, pinSize);
    }
}

/**
 * @brief Gets the movement direction and the tile it starts from, for the prefetch.
 *
 * @param dirTileX    Direction along the tile columns.
 * @param dirTileY    Direction along the tile rows.
 * @param centerTileX Column of the centre tile.
 * @param centerTileY Row of the centre tile.
 * @return False when neither the GPS nor the drag moves fast enough.
 */
bool Maps::VectorSource::resolveMoveDirection(float& dirTileX, float& dirTileY, uint32_t& centerTileX,
                                               uint32_t& centerTileY)
{
    if (maps.followGps)
    {
        const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
        if (gpsSnap.speed < PREFETCH_MIN_SPEED_KMH)
            return false;
        const float rad = gpsSnap.heading * (float)M_PI / 180.0f;
        dirTileX = sinf(rad);
        dirTileY = -cosf(rad);
        centerTileX = lon2tilex(gpsSnap.longitude, maps.zoomLevel);
        centerTileY = lat2tiley(gpsSnap.latitude, maps.zoomLevel);
    }
    else
    {
        if (fabsf(maps.velocityX) < PREFETCH_MIN_DRAG_VELOCITY && fabsf(maps.velocityY) < PREFETCH_MIN_DRAG_VELOCITY)
            return false;
        dirTileX = maps.velocityX;
        dirTileY = maps.velocityY;
        centerTileX = maps.currentMapTile.tilex;
        centerTileY = maps.currentMapTile.tiley;
    }
    return true;
}

/**
 * @brief Predictively preloads vector tiles while the render task is idle.
 *
 * @details The ESP32-P4 loads the border the movement leads to, once per zoom, centre tile and direction, and pins it
 *          for PREFETCH_PIN_FRAMES passes. The other boards load a single tile ahead, not pinned.
 */
void Maps::VectorSource::prefetchIdle()
{
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    float dirTileX;
    float dirTileY;
    uint32_t centerTileX;
    uint32_t centerTileY;

    if (!resolveMoveDirection(dirTileX, dirTileY, centerTileX, centerTileY))
        return;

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
        && lastPrefetchRingKey.zoom == (uint32_t)maps.zoomLevel
        && lastPrefetchRingKey.tileX == centerTileX
        && lastPrefetchRingKey.tileY == centerTileY
        && lastPrefetchRingKey.dirSector == dirSector)
        return;

    if (xSemaphoreTakeRecursive(maps.mapMutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    const int16_t radius = (int16_t)maps.tilesGrid / 2 + 1;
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
        const uint64_t targetHash = tilePoolKeyOf(targetX, targetY, maps.zoomLevel);

        if (findCacheEntry(targetHash) != nullptr)
            continue;

        size_t dataSize = 0;
        if (!vectorCacheLookupOrLoad(targetX, targetY, maps.zoomLevel, dataSize))
            continue;

        if (VectorCacheEntry* entry = findCacheEntry(targetHash))
            entry->pinLeft = PREFETCH_PIN_FRAMES;
        loadedInPass++;
    }

    lastPrefetchRingKey.zoom = (uint32_t)maps.zoomLevel;
    lastPrefetchRingKey.tileX = centerTileX;
    lastPrefetchRingKey.tileY = centerTileY;
    lastPrefetchRingKey.dirSector = dirSector;
    prefetchRingValid = true;

    xSemaphoreGiveRecursive(maps.mapMutex);
#else
    if (!maps.followGps)
        return;

    const Gps::GpsSnapshot gpsSnap = gps.getSnapshot();
    if (gpsSnap.speed < PREFETCH_MIN_SPEED_KMH)
        return;

    const uint32_t centerTileX = lon2tilex(gpsSnap.longitude, maps.zoomLevel);
    const uint32_t centerTileY = lat2tiley(gpsSnap.latitude, maps.zoomLevel);

    const uint8_t sector = (uint8_t)(((gpsSnap.heading + 22) % 360) / 45);
    static const int8_t dirX[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int8_t dirY[8] = {-1, -1, 0, 1, 1, 1, 0, -1};

    const uint32_t targetX = centerTileX + dirX[sector];
    const uint32_t targetY = centerTileY + dirY[sector];

    const uint64_t targetHash = tilePoolKeyOf(targetX, targetY, maps.zoomLevel);
    if (targetHash == lastPrefetchHash)
        return;

    if (xSemaphoreTakeRecursive(maps.mapMutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    size_t dataSize = 0;
    vectorCacheLookupOrLoad(targetX, targetY, maps.zoomLevel, dataSize);
    lastPrefetchHash = targetHash;

    if (VectorCacheEntry* entry = findCacheEntry(targetHash))
        entry->isPinned = false;

    xSemaphoreGiveRecursive(maps.mapMutex);
#endif
}

/**
 * @brief Finds a tile among the ones already in the cache.
 *
 * @param tileHash Key of the tile.
 * @return Entry of the tile, or nullptr when it is not cached.
 */
Maps::VectorSource::VectorCacheEntry* Maps::VectorSource::findCacheEntry(uint64_t tileHash)
{
    for (VectorCacheEntry& entry : vectorCache)
    {
        if (entry.tileHash == tileHash)
            return &entry;
    }
    return nullptr;
}

/**
 * @brief Looks up a vector tile in the LRU cache, loading it from storage on miss.
 *
 * @details A tile found is pinned again; a missing one is read from the pack into a buffer of the cache.
 *
 * @param tileX      Global X tile index.
 * @param tileY      Global Y tile index.
 * @param zoom       Current zoom level.
 * @param outDataSize Output: byte size of the returned buffer.
 * @return Pointer to tile data in PSRAM, or nullptr on failure.
 */
uint8_t* Maps::VectorSource::vectorCacheLookupOrLoad(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outDataSize)
{
    takeVectorReadAhead();
    const uint64_t tileHash = tilePoolKeyOf(tileX, tileY, zoom);
    if (VectorCacheEntry* entry = findCacheEntry(tileHash))
    {
        entry->lastAccess = ++cacheCounter;
        entry->isPinned = true;
        outDataSize = entry->size;
        return entry->data;
    }

    if (!VectMapReader::openPack(zoom))
        return nullptr;

    uint32_t offset;
    uint32_t size;

    if (!VectMapReader::findTileInPack(tileX, tileY, offset, size))
        return nullptr;

    size_t capacity = 0;
    uint8_t* data = allocCacheBuffer(size, capacity);
    if (!data)
        return nullptr;

    if (storage.seekAndReadDirect(VectMapReader::file(), offset, data, size) != size)
    {
        bufferFreeList.push_back({data, capacity});
        return nullptr;
    }

    storeCacheEntry(data, size, tileHash, capacity);
    outDataSize = size;
    return data;
}

/**
 * @brief Reads from the SD the tile readNextTile() asked for.
 *
 * @param argument Request of the tile, a VectorReadAhead.
 */
void Maps::VectorSource::vectorReadAheadJob(void* argument)
{
    VectorReadAhead* request = static_cast<VectorReadAhead*>(argument);
    request->done = storage.seekAndReadDirect(request->file, request->offset, request->data, request->size) == request->size;
}

/**
 * @brief Starts reading a tile into a cache buffer while the caller paints the current one.
 *
 * @details The buffer stays out of the cache until takeVectorReadAhead(). Any tile in use is pinned, so taking the
 *          buffer now evicts the same tile as loading it later would.
 *
 * @param tileX Global X tile index.
 * @param tileY Global Y tile index.
 * @param zoom  Current zoom level.
 */
void Maps::VectorSource::readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    takeVectorReadAhead();
    const uint64_t tileHash = tilePoolKeyOf(tileX, tileY, zoom);
    uint32_t offset = 0;
    uint32_t size = 0;
    if (findCacheEntry(tileHash) != nullptr || !VectMapReader::openPack(zoom) ||
        !VectMapReader::findTileInPack(tileX, tileY, offset, size) || size == 0)
        return;

    size_t capacity = 0;
    uint8_t* data = allocCacheBuffer(size, capacity);
    if (!data)
        return;

    vectorReadAhead = {data, size, capacity, tileHash, VectMapReader::file(), offset, false};
    if (!TileWorker::post(vectorReadAheadJob, &vectorReadAhead))
    {
        bufferFreeList.push_back({data, capacity});
        vectorReadAhead.data = nullptr;
    }
}

/**
 * @brief Waits for the tile being read ahead, if any, and puts it in the cache.
 *
 * @details Called before anything that looks the cache up, empties it or closes a pack.
 */
void Maps::VectorSource::takeVectorReadAhead()
{
    if (vectorReadAhead.data == nullptr)
        return;

    TileWorker::wait();
    if (vectorReadAhead.done)
        storeCacheEntry(vectorReadAhead.data, vectorReadAhead.size, vectorReadAhead.tileHash, vectorReadAhead.capacity);
    else
        bufferFreeList.push_back({vectorReadAhead.data, vectorReadAhead.capacity});
    vectorReadAhead.data = nullptr;
}

/**
 * @brief Takes the smallest free buffer that still fits the request.
 *
 * @param neededSize Bytes required by the tile.
 * @param outCapacity Capacity of the returned buffer in bytes.
 * @return Buffer pointer, or nullptr when no free buffer fits.
 */
uint8_t* Maps::VectorSource::acquireCacheBuffer(size_t neededSize, size_t& outCapacity)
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
uint8_t* Maps::VectorSource::claimCacheBuffer(size_t neededSize, size_t& outCapacity)
{
    uint8_t* data = acquireCacheBuffer(neededSize, outCapacity);
    while (data == nullptr && evictCacheEntry())
        data = acquireCacheBuffer(neededSize, outCapacity);

    return data;
}

/**
 * @brief Drops the least recently used unpinned tile and returns its buffer to the free list.
 *
 * @details The decoded 3D cells are dropped only when the tile is one of them: their features point into it.
 *
 * @return False when every entry is pinned.
 */
bool Maps::VectorSource::evictCacheEntry()
{
    int lru = -1;
    for (int i = 0; i < (int)vectorCache.size(); i++)
    {
        if (!vectorCache[i].isPinned && (lru == -1 || vectorCache[i].lastAccess < vectorCache[lru].lastAccess))
            lru = i;
    }
    if (lru == -1)
        return false;

    const uint64_t evictedHash = vectorCache[lru].tileHash;
    bufferFreeList.push_back({vectorCache[lru].data, vectorCache[lru].capacity});
    vectorCache.erase(vectorCache.begin() + lru);

    for (int cell = 0; maps.decoded3DCells != 0 && cell < maps.tilesGrid * maps.tilesGrid; cell++)
    {
        if ((maps.decoded3DCells & (1u << cell)) == 0)
            continue;
        const uint32_t cellX = (uint32_t)(maps.decoded3DTlX + cell % maps.tilesGrid);
        const uint32_t cellY = (uint32_t)(maps.decoded3DTlY + cell / maps.tilesGrid);
        if (tilePoolKeyOf(cellX, cellY, maps.decoded3DZoom) == evictedHash)
            maps.decoded3DCells = 0;
    }
    return true;
}

/**
 * @brief Tells whether the tile cache may take more PSRAM instead of evicting a tile.
 *
 * @details Decided by the PSRAM free at this moment, so any board grows only while it has room.
 *
 * @param extraBytes Bytes about to be allocated.
 * @return True while the cache keeps its bounds and leaves the PSRAM floor free.
 */
bool Maps::VectorSource::cacheCanGrow(size_t extraBytes) const
{
    if (vectorCache.size() >= CACHE_GROW_ENTRIES)
        return false;

    size_t held = extraBytes;
    for (const auto& entry : vectorCache)
        held += entry.capacity;
    for (const auto& freeBuf : bufferFreeList)
        held += freeBuf.capacity;
    if (held > CACHE_GROW_BYTES)
        return false;

    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= CACHE_FREE_FLOOR_BYTES + extraBytes;
}

/**
 * @brief Gets a tile buffer from the free list, from spare PSRAM or by evicting a tile.
 *
 * @param tileSize    Bytes of the tile.
 * @param outCapacity Capacity of the returned buffer in bytes.
 * @return Buffer pointer, or nullptr when PSRAM is exhausted.
 */
uint8_t* Maps::VectorSource::allocCacheBuffer(size_t tileSize, size_t& outCapacity)
{
    const size_t bufferSize = cacheBufferClass(tileSize);
    uint8_t* data = acquireCacheBuffer(bufferSize, outCapacity);
    if (!data && cacheCanGrow(bufferSize))
    {
        data = static_cast<uint8_t*>(heap_caps_aligned_alloc(512, bufferSize, MALLOC_CAP_SPIRAM));
        if (data)
            outCapacity = bufferSize;
    }
    if (!data)
        data = claimCacheBuffer(bufferSize, outCapacity);
    if (!data)
    {
        data = static_cast<uint8_t*>(heap_caps_aligned_alloc(512, bufferSize, MALLOC_CAP_SPIRAM));
        if (data)
            outCapacity = bufferSize;
        else
            ESP_LOGW(TAG, "tile buffer %u B not allocated: psram free %u largest %u",
                     (unsigned)bufferSize,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }
    return data;
}

/**
 * @brief Adds a pinned tile to the vector cache, evicting one first when it is full.
 *
 * @param data     Tile buffer.
 * @param size     Bytes of the tile.
 * @param tileHash Key of the tile.
 * @param capacity Capacity of the buffer in bytes.
 */
void Maps::VectorSource::storeCacheEntry(uint8_t* data, size_t size, uint64_t tileHash, size_t capacity)
{
    if (vectorCache.size() >= VECTOR_CACHE_SIZE && !cacheCanGrow(0))
        evictCacheEntry();
    vectorCache.push_back({data, size, tileHash, ++cacheCounter, true, 0, capacity});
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
 * @param clipW    Width of the culling area in pixels; 0 uses tileWidth.
 * @param clipH    Height of the culling area in pixels; 0 uses tileHeight.
 */
void Maps::VectorSource::decodeTile(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY,
                                    uint8_t zoom, int16_t clipW, int16_t clipH)
{
    const int16_t cullW = (clipW > 0) ? clipW : (int16_t)maps.tileWidth;
    const int16_t cullH = (clipH > 0) ? clipH : (int16_t)maps.tileHeight;
    uint16_t feature_count;
    memcpy(&feature_count, data + VECTOR_TILE_HDR_FEAT_COUNT_OFF, 2);
    const uint8_t* p = data + VECTOR_TILE_HDR_SIZE;
    const uint8_t* end = data + dataSize;
    for (uint16_t i = 0; i < feature_count; i++)
    {
        if (p + VECTOR_FEAT_HDR_FIXED_SIZE > end)
            break;
        uint8_t geomType = p[VECTOR_FEAT_GEOM_OFF];
        uint8_t colorIdx = p[VECTOR_FEAT_COLOR_IDX_OFF];
        uint8_t zp = p[VECTOR_FEAT_ZP_OFF];
        uint8_t wp = p[VECTOR_FEAT_WP_OFF];
        uint8_t bx1 = p[VECTOR_FEAT_BX1_OFF];
        uint8_t by1 = p[VECTOR_FEAT_BY1_OFF];
        uint8_t bx2 = p[VECTOR_FEAT_BX2_OFF];
        uint8_t by2 = p[VECTOR_FEAT_BY2_OFF];

        const uint8_t* hp = p + VECTOR_FEAT_HDR_FIXED_SIZE;
        uint32_t ccVar = 0;
        uint32_t psVar = 0;
        if (!readVarint32(hp, end, ccVar) || !readVarint32(hp, end, psVar))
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
            if ((geomType == (uint8_t)VectorGeomType::Polygon || geomType == (uint8_t)VectorGeomType::LineString) && dimX < minDim && dimY < minDim)
            {
                p = payload + ps;
                continue;
            }

            bool hasCasingHdr = (wp & 0x80) != 0;
            if (geomType == (uint8_t)VectorGeomType::Polygon && !hasCasingHdr)
            {
                uint32_t areaCullThreshold = getPolygonAreaCullThreshold(zoom);
                if (areaCullThreshold > 0 && (uint32_t)dimX * (uint32_t)dimY < areaCullThreshold)
                {
                    p = payload + ps;
                    continue;
                }
            }
            if (maps.featurePool.size() < MAX_FEATURE_POOL_SIZE)
            {
                uint16_t poolIdx = (uint16_t)maps.featurePool.size();
                bool hasCasing = hasCasingHdr;
                maps.featurePool.push_back({(uint8_t*)payload, (VectorGeomType)geomType, ps, cc, screenX, screenY, colorRgb565, (uint8_t)(wp & 0x7F), hasCasing, bx1, by1, bx2, by2, (uint8_t)(zp & 0x0F)});
                uint8_t priority = zp & 0x0F;
                if (priority < 16)
                {
                    if (geomType == (uint8_t)VectorGeomType::Text)
                    {
                        // The box of a text is only read by the cull above: from here on it keeps the measured size.
                        FeatureRef& text = maps.featurePool.back();
                        text.x1 = 0;
                        text.y1 = 0;
                        text.x2 = 0;
                        text.y2 = 0;
                        maps.layersText[priority].push_back(poolIdx);
                    }
                    else
                        maps.layers[priority].push_back(poolIdx);
                    if (geomType == (uint8_t)VectorGeomType::LineString && hasCasing)
                        maps.layersCasing[priority].push_back(poolIdx);
                }
            }
        }
        p = payload + ps;
    }
}
