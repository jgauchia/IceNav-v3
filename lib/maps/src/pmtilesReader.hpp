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

#include "packSlots.hpp"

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

    /** @brief One open archive: its sections and its root directory. */
    struct Pack : OpenPack
    {
        uint64_t leafOffset = 0;
        uint64_t tileOffset = 0;
        uint8_t internalCompression = 0;
        uint8_t tileCompression = 0;
        std::vector<Entry> rootEntries;

        void release() {}
    };

    static PackSlots<Pack, PMTILES_PACK_SLOTS> packs;

    static bool readDirectory(uint64_t offset, uint64_t length, std::vector<Entry>& out);
    static bool gunzip(const uint8_t* src, size_t srcLength, uint8_t* dst, size_t dstCapacity, size_t& dstLength);
    static void readAheadJob(void* argument);
    static void inflateAheadJob(void* argument);
    static bool readAheadReady(uint64_t offset, uint32_t length);
    static void dropReadAhead();
    static bool ensureCompressedBuffer(size_t bytes);
    static bool ensureInflateBuffer(size_t bytes);
    static const Entry* lastAtOrBefore(const std::vector<Entry>& entries, uint64_t tileId);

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
