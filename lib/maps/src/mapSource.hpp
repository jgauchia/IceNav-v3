/**
 * @file mapSource.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  The PNG, custom vector map and PMTiles sources of the map engine
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include "maps.hpp"

/**
 * @class Maps::MapSource
 * @brief One map type as the engine sees it: every step of the map flow has one name for all of them.
 *
 * @details The engine picks one source at start-up and never asks which map it is. The defaults are those of a
 *          source whose tiles are decoded into features and painted by the engine.
 */
class Maps::MapSource
{
public:
    /** @brief Keeps the engine the source works for. */
    explicit MapSource(Maps& engine) : maps(engine) {}

    const char* passTag = "";     /**< Added to the PASS log line */
    bool has3D = true;            /**< The pseudo-3D view is available */
    bool pansByBand = false;      /**< A drag queues only the band that comes in, not the grid */
    bool drawsLabels = true;      /**< Labels are drawn over the composed view */
    bool clipsAtTileEdge = false; /**< Polygons are cut at the tile edge: the tiles carry a border */
    bool shiftsCells = false;     /**< The 3D cells move with the grid, so the 3D view walks whole layers */
    bool lendsMemory = false;     /**< Its memory can be lent to a route search */
    bool oldFormat = false;       /**< The map of the start-up zoom has an old format and is not drawn */

    virtual void start();
    /** @brief Opens the archive of a zoom on the first pass of that zoom. */
    virtual void openZoom(uint8_t, bool) {}
    virtual bool renderTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs);
    /** @brief Reads the data of a tile, or nullptr when the archive lacks it. */
    virtual const uint8_t* readTile(uint32_t, uint32_t, uint8_t, size_t& outSize)
    {
        outSize = 0;
        return nullptr;
    }
    /** @brief Starts reading the next tile while the current one is painted. */
    virtual void readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom) = 0;
    /** @brief Decodes the data of a tile into the feature pool of the engine. */
    virtual void decodeTile(const uint8_t*, size_t, int16_t, int16_t, uint8_t, int16_t, int16_t) {}
    /** @brief Drops what it keeps for the features, once the engine has forgotten them. */
    virtual void resetFeatures() {}
    /** @brief Looks a tile up without drawing it. */
    virtual MapCoverage tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom) = 0;
    /** @brief Whether a tile that was not drawn lies out of the map; false too when the SD card cannot tell. */
    virtual bool isOutOfMap(uint32_t tileX, uint32_t tileY, uint8_t zoom)
    {
        return tileCoverage(tileX, tileY, zoom) == MapCoverage::Missing;
    }
    /** @brief Closes the tiles of a pass, before its last frame is composed. */
    virtual void endPass() {}
    /** @brief Frees the memory of a closed pass, or of a route search. */
    virtual void releaseMemory(bool) {}
    /** @brief Prepares tiles while the render task has nothing to do. */
    virtual void prefetchIdle() {}
    /** @brief Has a 3D cell at hand; true when it had to be read. */
    virtual bool loadCell(uint32_t, uint32_t, uint8_t) { return false; }
    /** @brief Keeps the data of the 3D cells already decoded while new ones are read. */
    virtual void holdCells(int32_t, int32_t, uint8_t, uint32_t) {}
    /** @brief Moves the 3D cells that stay in the grid when its origin moves. */
    virtual void shiftCells(int32_t, int32_t, uint32_t) {}
    /** @brief Writes the memory it holds, after the engine failed to allocate. */
    virtual void logMemory() {}

protected:
    Maps& maps;
};

/**
 * @class Maps::PngSource
 * @brief Rendered PNG tiles, one file per tile: decoded into the slot, with no features, labels or 3D view.
 */
class Maps::PngSource : public Maps::MapSource
{
public:
    /** @brief Sets what a PNG map can do. */
    explicit PngSource(Maps& engine) : MapSource(engine)
    {
        passTag = " PNG";
        has3D = false;
        pansByBand = true;
        drawsLabels = false;
    }

    void start() override;
    bool renderTile(int8_t slot, uint32_t tileX, uint32_t tileY, uint8_t zoom, uint32_t* paintUs) override;
    void readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    MapCoverage tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
};

/**
 * @class Maps::VectorSource
 * @brief Custom vector map packs: the tiles are kept in a PSRAM cache, so the 3D view and the prefetch read them
 *        from there.
 */
class Maps::VectorSource : public Maps::MapSource
{
public:
    /** @brief Keeps the engine the source works for. */
    explicit VectorSource(Maps& engine) : MapSource(engine) {}

    void start() override;
    void openZoom(uint8_t zoom, bool zoomChanged) override;
    const uint8_t* readTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize) override;
    void readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    void decodeTile(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom,
                    int16_t clipW, int16_t clipH) override;
    MapCoverage tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    bool isOutOfMap(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    void endPass() override;
    void prefetchIdle() override;
    bool loadCell(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    void holdCells(int32_t tlX, int32_t tlY, uint8_t zoom, uint32_t cells) override;

private:
    /** @brief Vector tile kept in the PSRAM cache. */
    struct VectorCacheEntry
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
    struct VectorFreeBuffer
    {
        uint8_t* data;
        size_t capacity;
    };

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    static const uint8_t VECTOR_CACHE_SIZE = 48;
#else
    static const uint8_t VECTOR_CACHE_SIZE = 12;
#endif
    /** @brief Entries, bytes and free PSRAM left that bound the growth of the tile cache. */
    static const uint8_t CACHE_GROW_ENTRIES = 48;
    static const size_t CACHE_GROW_BYTES = 2u * 1024u * 1024u;
    static const size_t CACHE_FREE_FLOOR_BYTES = 4u * 1024u * 1024u;
    std::vector<VectorCacheEntry, PsramAllocator<VectorCacheEntry>> vectorCache;
    std::vector<VectorFreeBuffer, PsramAllocator<VectorFreeBuffer>> bufferFreeList;
    /** @brief Tile on its way from the SD, out of the cache until it is taken. */
    struct VectorReadAhead
    {
        uint8_t* data;
        size_t size;
        size_t capacity;
        uint64_t tileHash;
        FILE* file;
        uint32_t offset;
        bool done;
    };
    VectorReadAhead vectorReadAhead = {};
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

    VectorCacheEntry* findCacheEntry(uint64_t tileHash);
    uint8_t* vectorCacheLookupOrLoad(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outDataSize);
    static void vectorReadAheadJob(void* argument);
    void takeVectorReadAhead();
    uint8_t* acquireCacheBuffer(size_t neededSize, size_t& outCapacity);
    uint8_t* claimCacheBuffer(size_t neededSize, size_t& outCapacity);
    bool evictCacheEntry();
    bool cacheCanGrow(size_t extraBytes) const;
    uint8_t* allocCacheBuffer(size_t tileSize, size_t& outCapacity);
    void storeCacheEntry(uint8_t* data, size_t size, uint64_t tileHash, size_t capacity);
    bool resolveMoveDirection(float& dirTileX, float& dirTileY, uint32_t& centerTileX, uint32_t& centerTileY);
};

/**
 * @class Maps::PmtilesSource
 * @brief PMTiles archives of MVT tiles: decoded into an arena, which holds the 3D cells while the view follows.
 */
class Maps::PmtilesSource : public Maps::MapSource
{
public:
    /** @brief Sets what a PMTiles map does apart from the custom vector map. */
    explicit PmtilesSource(Maps& engine) : MapSource(engine)
    {
        clipsAtTileEdge = true;
        shiftsCells = true;
        lendsMemory = true;
    }

    void openZoom(uint8_t zoom, bool zoomChanged) override;
    const uint8_t* readTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize) override;
    void readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    void decodeTile(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom,
                    int16_t clipW, int16_t clipH) override;
    MapCoverage tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom) override;
    void resetFeatures() override;
    void releaseMemory(bool keepCells) override;
    void shiftCells(int32_t dx, int32_t dy, uint32_t keepCells) override;
    void logMemory() override;

private:
    static const uint8_t PMTILES_ARENA_BLOCK_COUNT = 6;
    /** @brief Arena blocks the decoded features live in, taken as the pass needs them. */
    uint8_t* pmtilesBlocks[PMTILES_ARENA_BLOCK_COUNT] = { nullptr };
    size_t pmtilesBlockBytes[PMTILES_ARENA_BLOCK_COUNT] = { 0 };
    uint8_t pmtilesBlockCount = 0;
    uint8_t pmtilesBlockIndex = 0;
    /** @brief Block the decoder writes into. */
    uint8_t* pmtilesArena = nullptr;
    size_t pmtilesArenaSize = 0;
    size_t pmtilesArenaUsed = 0;
    /** @brief Inflated tile scratch. */
    uint8_t* pmtilesTileBuffer = nullptr;
    size_t pmtilesTileBufferSize = 0;

    bool ensurePmtilesBuffers();
    bool ensurePmtilesScratch();
    void growPmtilesScratch(size_t bytes);
    bool ensurePmtilesArena();
    bool reservePmtilesArenaBlock();
    bool takePmtilesArenaBlock();
};
