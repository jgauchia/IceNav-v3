/**
 * @file pmtilesReader.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  PMTiles reader for the optional MVT base map
 * @version 0.3.3
 * @date 2026-11
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <vector>

/**
 * @brief PMTiles reader: resolves (z, x, y) to a byte range inside a single archive on the SD card.
 *
 * @details Directories are decompressed in memory; tile bodies stay compressed and are inflated by the caller.
 *          Up to PMTILES_PACK_SLOTS archives stay open at once, so alternating two zooms does not reopen them.
 */
class PmtilesReader
{
public:
    /** @brief Directory entry: first tile id, byte range and run length. */
    struct Entry
    {
        uint64_t tileId;
        uint64_t offset;
        uint32_t length;
        uint32_t runLength;
    };

    /// Why the last call failed. Callers that retry on a buffer that was too small
    /// read this instead of matching the message text.
    enum class Failure : uint8_t
    {
        None,
        TileDoesNotFit,
        Other
    };

    static bool openPack(uint8_t zoom);
    static void closePack();
    static bool isOpen();
    static bool findTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, uint64_t& offset, uint32_t& length);
    static size_t inflatedSize(uint64_t offset, uint32_t length);
    static bool readTile(uint64_t offset, uint32_t length, uint8_t* out, size_t outCapacity, size_t& outSize);
    static void startReadAhead(uint64_t offset, uint32_t length);
    static void startInflateAhead(uint8_t* out, size_t outCapacity);
    static bool reserveTileBuffer(size_t capacity);
    static uint64_t tileIdFromZxy(uint8_t zoom, uint32_t tileX, uint32_t tileY);
    static const char* lastError();
    static Failure lastFailure();
    static void releaseBuffers();

private:
    /// Packs kept open at once: the active zoom and the one visited before it.
    static constexpr uint8_t PMTILES_PACK_SLOTS = 2;

    /// Root entries a pack may have to stay cached (24 B each, internal RAM). z14 and z15
    /// carry a handful, z13 thousands, and two of those would not fit.
    static constexpr size_t PMTILES_ROOT_CACHE_MAX_ENTRIES = 128;

    /**
     * @brief Everything one open archive needs to become the active pack again.
     */
    struct PackSlot
    {
        FILE* file;
        uint8_t zoom;
        uint64_t rootOffset;
        uint64_t rootLength;
        uint64_t leafOffset;
        uint64_t tileOffset;
        uint8_t internalCompression;
        uint8_t tileCompression;
        std::vector<Entry> rootEntries;
        uint32_t use;
    };

    static PackSlot packSlots[PMTILES_PACK_SLOTS];
    static uint8_t activeSlot;
    static bool activeCached;
    static uint32_t slotUseCounter;

    static void closeActivePack();
    static void resetActiveState();
    static void saveActiveSlot();
    static void loadActiveSlot(uint8_t slot);
    static void clearSlot(uint8_t slot);
    static uint8_t evictSlot();

    static bool readDirectory(uint64_t offset, uint64_t length, std::vector<Entry>& out);
    static bool gunzip(const uint8_t* src, size_t srcLength, uint8_t* dst, size_t dstCapacity, size_t& dstLength);
    static void readAheadJob(void* argument);
    static void inflateAheadJob(void* argument);
    static bool readAheadReady(uint64_t offset, uint32_t length);
    static void dropReadAhead();
    static bool ensureCompressedBuffer(size_t bytes);
    static bool ensureInflateBuffer(size_t bytes);
    static const Entry* lastAtOrBefore(const std::vector<Entry>& entries, uint64_t tileId);

    static FILE* packFile;
    static bool opened;
    static uint8_t zoomLevel;
    static uint64_t rootOffset;
    static uint64_t rootLength;
    static uint64_t leafOffset;
    static uint64_t tileOffset;
    static uint8_t internalCompression;
    static uint8_t tileCompression;
    static std::vector<Entry> rootEntries;
    static std::vector<Entry> leafEntries;
    static uint64_t leafFirstId;
    static bool leafValid;
    static uint8_t* compressedBuffer;
    static size_t compressedCapacity;
    static uint8_t* inflateBuffer;
    static size_t inflateCapacity;
    static const char* errorText;
    static Failure failure;
};
