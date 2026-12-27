/**
 * @file vectMapReader.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Binary NAV file reader and tile container manager
 * @version 0.4.0
 * @date 2026-12
 */

#include "vectMapReader.hpp"
#include <cstring>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "storage.hpp"
#include "mapVars.h"

static const char* TAG = "VECTMAPREADER";

PackSlots<VectMapReader::Pack, VECTOR_PACK_SLOTS> VectMapReader::packs;
bool VectMapReader::oldFormat = false;
bool VectMapReader::tileMissing = false;

// RAM index cache: keeps sparse-index lookups (bitmap block + rank + entry)
// off the SD card across viewport rows. Falls back to plain per-read lookups
// when no PSRAM/internal RAM is available.
static constexpr uint8_t IDX_CACHE_BLKS    = 16;
static constexpr uint8_t IDX_CACHE_ENTRIES = 64;
static uint8_t*   idxBlkMem   = nullptr;
static uint32_t*  idxBlkTag   = nullptr;
static uint32_t*  idxRankMem  = nullptr;
static uint32_t*  idxRankTag  = nullptr;
static VectMapReader::IndexEntry* idxEntryMem = nullptr;
static uint64_t*  idxEntryTag = nullptr;
static uint8_t   idxBlkFresh   = 0;
static uint8_t   idxRankFresh  = 0;

/**
 * @brief Release every index-cache buffer.
 */
static void freeIndexCache()
{
    heap_caps_free(idxBlkMem);
    heap_caps_free(idxBlkTag);
    heap_caps_free(idxRankMem);
    heap_caps_free(idxRankTag);
    heap_caps_free(idxEntryMem);
    heap_caps_free(idxEntryTag);
    idxBlkMem   = nullptr;
    idxBlkTag   = nullptr;
    idxRankMem  = nullptr;
    idxRankTag  = nullptr;
    idxEntryMem = nullptr;
    idxEntryTag = nullptr;
    idxBlkFresh  = 0;
    idxRankFresh = 0;
}

static void invalidateIndexCache();

/**
 * @brief Allocate and initialize the sparse-index cache.
 *
 * Invalidate the tags so lookups miss until their block loads. When any
 * allocation fails the whole cache is dropped and per-read lookups remain.
 */
static void allocateIndexCache()
{
    freeIndexCache();
    idxBlkMem   = static_cast<uint8_t*>(allocPsramFirst(IDX_CACHE_BLKS * VECTOR_RANK_STRIDE_BYTES));
    idxBlkTag   = static_cast<uint32_t*>(allocPsramFirst(IDX_CACHE_BLKS * sizeof(uint32_t)));
    idxRankMem  = static_cast<uint32_t*>(allocPsramFirst(IDX_CACHE_BLKS * sizeof(uint32_t)));
    idxRankTag  = static_cast<uint32_t*>(allocPsramFirst(IDX_CACHE_BLKS * sizeof(uint32_t)));
    idxEntryMem = static_cast<VectMapReader::IndexEntry*>(allocPsramFirst(IDX_CACHE_ENTRIES * sizeof(VectMapReader::IndexEntry)));
    idxEntryTag = static_cast<uint64_t*>(allocPsramFirst(IDX_CACHE_ENTRIES * sizeof(uint64_t)));
    if (!idxBlkMem || !idxBlkTag || !idxRankMem || !idxRankTag || !idxEntryMem || !idxEntryTag)
    {
        freeIndexCache();
        return;
    }
    invalidateIndexCache();
}

/**
 * @brief Drops every cached index tag, keeping the allocated buffers.
 *
 * @details Entry keys are positions inside the pack that produced them, so a pack switch must
 *          not reuse tags from the previous zoom.
 */
static void invalidateIndexCache()
{
    if (idxBlkMem == nullptr)
        return;
    for (uint8_t i = 0; i < IDX_CACHE_BLKS; i++)
    {
        idxBlkTag[i]  = UINT32_MAX;
        idxRankTag[i] = UINT32_MAX;
    }
    for (uint8_t i = 0; i < IDX_CACHE_ENTRIES; i++)
        idxEntryTag[i] = UINT64_MAX;
    idxBlkFresh  = 0;
    idxRankFresh = 0;
}

/**
 * @brief Allocates the sparse-index cache once and keeps it across pack switches.
 */
static void ensureIndexCache()
{
    if (idxBlkMem != nullptr)
        return;
    allocateIndexCache();
}

/**
 * @brief Opens a packed tile container for the given zoom level.
 *
 * @details The packs of the most recently used zooms stay open in their slots, so going back
 *          to one of them does not pay the SD open and the palette read again.
 *
 * @param zoom Zoom level.
 * @return True if successful.
 */
bool VectMapReader::openPack(uint8_t zoom)
{
    if (packs.isActive(zoom))
        return true;

    bool found = packs.reuse(zoom);
    if (!found)
    {
        Pack* const previous = packs.active;
        packs.claim();
        found = parsePackHeader(zoom);
        if (!found)
        {
            // Closing the previous pack gives back its handle and its memory for a second try.
            packs.clear(*previous);
            found = parsePackHeader(zoom);
        }
    }
    invalidateIndexCache();
    return found;
}

/**
 * @brief Opens the pack file of one zoom in the active slot and reads its header, palette and index geometry.
 *
 * @details Older index layouts share the NPK2 magic. Only the current one has its first tile right after the palette.
 *
 * @param zoom Zoom level.
 * @return True if the pack opened and parsed.
 */
bool VectMapReader::parsePackHeader(uint8_t zoom)
{
    Pack& pack = *packs.active;
    oldFormat = false;
    char path[64];
    snprintf(path, sizeof(path), mapVectorFolder, zoom);
    pack.file = storage.open(path, "rb");
    if (!pack.file)
        return false;

    char magic[4];
    if (storage.readDirect(pack.file, (uint8_t*)magic, 4) != 4 || memcmp(magic, "NPK2", 4) != 0)
    {
        ESP_LOGE(TAG, "Invalid packed magic for %s", path);
        packs.clear(pack);
        return false;
    }

    uint8_t fileZoom;
    if (storage.readDirect(pack.file, &fileZoom, 1) != 1 || fileZoom != zoom)
    {
        ESP_LOGE(TAG, "Zoom mismatch in packed file for %s", path);
        packs.clear(pack);
        return false;
    }

    uint32_t hdrRest[4];
    if (storage.readDirect(pack.file, (uint8_t*)hdrRest, 16) != 16)
    {
        ESP_LOGE(TAG, "Failed to read NPK2 header for %s", path);
        packs.clear(pack);
        return false;
    }

    uint16_t colorCount;
    if (storage.readDirect(pack.file, (uint8_t*)&colorCount, 2) != 2)
    {
        ESP_LOGE(TAG, "Failed to read palette size for %s", path);
        packs.clear(pack);
        return false;
    }

    pack.tilesWide = hdrRest[0];
    pack.tilesHigh = hdrRest[1];
    pack.minX      = hdrRest[2];
    pack.minY      = hdrRest[3];

    uint32_t indexCount;
    if (storage.readDirect(pack.file, (uint8_t*)&indexCount, sizeof(indexCount)) != sizeof(indexCount))
    {
        ESP_LOGE(TAG, "Failed to read sparse index count for %s", path);
        packs.clear(pack);
        return false;
    }

    pack.bitmapBytes = ((uint64_t)pack.tilesWide * pack.tilesHigh + 7) / 8;
    uint32_t rankCount = (pack.bitmapBytes + VECTOR_RANK_STRIDE_BYTES - 1) / VECTOR_RANK_STRIDE_BYTES;

    pack.indexBase   = VECTOR_PACK_HDR_SIZE + VECTOR_SPARSE_COUNT_SIZE;
    pack.rankBase    = pack.indexBase + pack.bitmapBytes;
    pack.entriesBase = pack.rankBase + rankCount * sizeof(uint32_t);
    uint32_t paletteOff = pack.entriesBase + (uint64_t)indexCount * sizeof(IndexEntry);

    IndexEntry first = {};
    const bool firstRead = indexCount > 0 &&
                           storage.seekAndReadDirect(pack.file, pack.entriesBase, (uint8_t*)&first, sizeof(first)) == sizeof(first);
    if (!firstRead || first.offset != (uint64_t)paletteOff + colorCount * sizeof(uint16_t))
    {
        ESP_LOGE(TAG, "Old map format in %s: generate it again", path);
        oldFormat = true;
        packs.clear(pack);
        return false;
    }

    if (colorCount > 0)
    {
        pack.palette = static_cast<uint16_t*>(allocPsramFirst(colorCount * sizeof(uint16_t)));
        if (!pack.palette || storage.seekAndReadDirect(pack.file, paletteOff, (uint8_t*)pack.palette, colorCount * sizeof(uint16_t)) != colorCount * sizeof(uint16_t))
        {
            ESP_LOGE(TAG, "Failed to load color palette for %s", path);
            packs.clear(pack);
            return false;
        }
        pack.paletteCount = colorCount;
    }

    ensureIndexCache();

    pack.zoom = zoom;
    packs.touch();
    return true;
}

/**
 * @brief Find a tile in the open pack via the sparse bitmap + rank index.
 *
 * Lookup: read the 64-byte coverage bitmap block, test the cell bit, read the
 * cumulative popcount for the block, then read the compact 8-byte entry. Empty
 * cells resolve with a single small read instead of a full 512 KB index band.
 *
 * @param tileX  Absolute tile X coordinate.
 * @param tileY  Absolute tile Y coordinate.
 * @param offset Output: byte offset of tile data in the file.
 * @param size   Output: byte size of tile data.
 * @return True if tile exists and is non-empty.
 */
bool VectMapReader::findTileInPack(uint32_t tileX, uint32_t tileY, uint32_t& offset, uint32_t& size)
{
    const Pack& pack = *packs.active;
    tileMissing = false;
    if (!pack.file || pack.tilesWide == 0 || pack.tilesHigh == 0 || pack.bitmapBytes == 0)
        return false;

    uint32_t xOff = tileX - pack.minX;
    uint32_t yOff = tileY - pack.minY;

    tileMissing = tileX < pack.minX || tileY < pack.minY || xOff >= pack.tilesWide || yOff >= pack.tilesHigh;
    if (tileMissing)
        return false;

    uint32_t flat      = yOff * pack.tilesWide + xOff;
    uint32_t bitByte   = flat >> 3;
    uint32_t blockIdx  = bitByte >> 6;
    uint32_t blockStart = blockIdx << 6;

    uint8_t blockTmp[VECTOR_RANK_STRIDE_BYTES];
    uint8_t* block = blockTmp;
    bool blkLoaded = false;
    uint8_t blkSlot = IDX_CACHE_BLKS;
    uint32_t blockLen = VECTOR_RANK_STRIDE_BYTES;
    if (blockLen > pack.bitmapBytes - blockStart)
        blockLen = pack.bitmapBytes - blockStart;

    if (idxBlkMem)
    {
        bool blkHit = false;
        for (uint8_t i = 0; i < IDX_CACHE_BLKS && !blkHit; i++)
        {
            if (idxBlkTag[i] == blockIdx)
            {
                block = idxBlkMem + i * VECTOR_RANK_STRIDE_BYTES;
                blkLoaded = true;
                blkHit = true;
            }
        }
        if (!blkHit)
        {
            blkSlot = idxBlkFresh;
            idxBlkFresh = (idxBlkFresh + 1) % IDX_CACHE_BLKS;
            block = idxBlkMem + blkSlot * VECTOR_RANK_STRIDE_BYTES;
            idxBlkTag[blkSlot] = UINT32_MAX;
        }
    }

    if (!blkLoaded)
    {
        const bool ok = storage.seekAndReadDirect(pack.file, pack.indexBase + blockStart, block, blockLen) == blockLen;
        if (!ok)
            return false;
        if (blkSlot < IDX_CACHE_BLKS)
            idxBlkTag[blkSlot] = blockIdx;
    }

    tileMissing = !(block[bitByte - blockStart] & (uint8_t)(1u << (flat & 7)));
    if (tileMissing)
        return false;

    uint32_t rank = 0;
    bool rankFound = false;
    if (idxRankMem)
    {
        for (uint8_t i = 0; i < IDX_CACHE_BLKS && !rankFound; i++)
        {
            if (idxRankTag[i] == blockIdx)
            {
                rank = idxRankMem[i];
                rankFound = true;
            }
        }
        if (!rankFound)
        {
            const uint8_t slot = idxRankFresh;
            idxRankFresh = (idxRankFresh + 1) % IDX_CACHE_BLKS;
            idxRankTag[slot] = UINT32_MAX;
            const bool ok = storage.seekAndReadDirect(pack.file, pack.rankBase + blockIdx * sizeof(uint32_t), (uint8_t*)&idxRankMem[slot], sizeof(uint32_t)) == sizeof(uint32_t);
            if (!ok)
                return false;
            idxRankTag[slot] = blockIdx;
            rank = idxRankMem[slot];
        }
    }
    else
    {
        const bool ok = storage.seekAndReadDirect(pack.file, pack.rankBase + blockIdx * sizeof(uint32_t), (uint8_t*)&rank, sizeof(uint32_t)) == sizeof(uint32_t);
        if (!ok)
            return false;
    }

    uint32_t within = 0;
    uint32_t end = bitByte - blockStart;
    for (uint32_t i = 0; i < end; ++i)
        within += (uint32_t)__builtin_popcount(block[i]);
    uint8_t cellByte = block[bitByte - blockStart];
    within += (uint32_t)__builtin_popcount(cellByte & ((1u << (flat & 7)) - 1));

    IndexEntry entry;
    const uint64_t entryKey = (uint64_t)rank + within;
    bool entryFound = false;
    if (idxEntryMem)
    {
        for (uint8_t i = 0; i < IDX_CACHE_ENTRIES; i++)
        {
            if (idxEntryTag[i] == entryKey)
            {
                entry = idxEntryMem[i];
                entryFound = true;
                break;
            }
        }
    }
    if (!entryFound)
    {
        const uint32_t entryOff = pack.entriesBase + entryKey * sizeof(IndexEntry);
        const bool ok = storage.seekAndReadDirect(pack.file, entryOff, (uint8_t*)&entry, sizeof(IndexEntry)) == sizeof(IndexEntry);
        if (!ok)
            return false;
        if (idxEntryMem)
        {
            const uint8_t slot = (uint8_t)(entryKey % IDX_CACHE_ENTRIES);
            idxEntryMem[slot] = entry;
            idxEntryTag[slot] = entryKey;
        }
    }

    offset = entry.offset;
    size   = entry.size;
    return true;
}
