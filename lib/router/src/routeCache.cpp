/**
 * @file routeCache.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Block cache of ROUTE.bin that lives in the PSRAM left free
 * @version 0.4.0
 * @date 2026-12
 */

#include "routeCache.hpp"
#include "storage.hpp"
#include "esp_log.h"
#include <algorithm>
#include <cstring>
#include <new>

extern Storage storage;

static constexpr uint32_t SCARCE_SHIFT  = 11;                 /**< 2 KB: fewer bytes read when blocks are dropped often */
static constexpr uint32_t SPARE_SHIFT   = 14;                 /**< 16 KB: fewer SD commands when everything fits */
static constexpr size_t   RESERVE_BYTES = 256 * 1024;         /**< PSRAM never taken, for the rest of the firmware */
static constexpr size_t   MAX_BYTES     = 6 * 1024 * 1024;    /**< Cache limit on boards with PSRAM to spare */
static constexpr uint32_t MIN_BLOCKS    = 16;                 /**< Blocks the route search cannot take */

/**
 * @brief Starts caching an open file.
 *
 * @param routeFile File to read; the caller closes it.
 * @param size      Size of the file in bytes.
 */
void RouteCache::open(FILE* routeFile, size_t size)
{
    clear();
    file       = routeFile;
    fileSize   = size;
    blockShift = hasSparePsram() ? SPARE_SHIFT : SCARCE_SHIFT;
    entryOf.assign((size >> blockShift) + 1, NO_ENTRY);
}

/**
 * @brief Frees every block and forgets the file.
 */
void RouteCache::clear()
{
    for (Entry& entry : entries)
        heap_caps_free(entry.data);
    // Swapped with empty ones: clear() keeps the capacity, and with it the memory.
    decltype(entries)().swap(entries);
    decltype(entryOf)().swap(entryOf);
    file       = nullptr;
    fileSize   = 0;
    liveBlocks = 0;
    newest     = NO_ENTRY;
    oldest     = NO_ENTRY;
    vacant     = NO_ENTRY;
}

/**
 * @brief Copies bytes of the file, from the cached blocks or from the SD.
 *
 * @param offset Position in the file.
 * @param dst    Destination buffer.
 * @param size   Bytes to copy.
 * @return true when all the bytes were read.
 */
bool RouteCache::read(uint32_t offset, void* dst, size_t size)
{
    if (!file || offset > fileSize || size > fileSize - offset)
        return false;

    uint8_t* out = static_cast<uint8_t*>(dst);
    const size_t blockBytes = (size_t)1 << blockShift;
    while (size > 0)
    {
        const size_t   inBlock = offset & (blockBytes - 1);
        const size_t   part    = std::min(size, blockBytes - inBlock);
        const uint8_t* data    = fetch(offset >> blockShift);
        if (data)
            memcpy(out, data + inBlock, part);
        else if (storage.seekAndReadDirect(file, offset, out, part) != part)
            return false;
        out    += part;
        offset += part;
        size   -= part;
    }
    return true;
}

/**
 * @brief Gives a block of PSRAM to the route search, taken from the cache when there is none free.
 *
 * @details The caller returns it with heap_caps_free(). Throws std::bad_alloc when the cache is at its minimum.
 *
 * @return Block of 1 << shift() bytes.
 */
uint8_t* RouteCache::takeBlock()
{
    const size_t blockBytes = (size_t)1 << blockShift;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= RESERVE_BYTES + blockBytes)
    {
        void* data = heap_caps_malloc(blockBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (data)
            return static_cast<uint8_t*>(data);
    }
    if (liveBlocks <= MIN_BLOCKS)
        throw std::bad_alloc();

    const uint16_t entry = dropOldest();
    uint8_t* data = entries[entry].data;
    entries[entry].data  = nullptr;
    entries[entry].newer = vacant;
    vacant = entry;
    --liveBlocks;
    return data;
}

/**
 * @brief Finds a block in the cache or reads it from the SD.
 *
 * @param block Block number in the file.
 * @return Its bytes, or nullptr without memory for it or on a read error.
 */
const uint8_t* RouteCache::fetch(uint32_t block)
{
    uint16_t entry = entryOf[block];
    if (entry != NO_ENTRY)
    {
        if (entry != newest)
        {
            unlink(entry);
            linkNewest(entry);
        }
        return entries[entry].data;
    }

    entry = acquireEntry();
    if (entry == NO_ENTRY)
        return nullptr;

    const size_t start  = (size_t)block << blockShift;
    const size_t wanted = std::min((size_t)1 << blockShift, fileSize - start);
    const bool ok = storage.seekAndReadDirect(file, start, entries[entry].data, wanted) == wanted;
    linkNewest(entry);
    if (!ok)
    {
        ESP_LOGE("ROUTECACHE", "Partial read at %u", (unsigned)start);
        return nullptr;
    }
    entries[entry].block = block;
    entryOf[block] = entry;
    return entries[entry].data;
}

/**
 * @brief Gets an entry with memory for a new block: free PSRAM first, then the oldest block.
 *
 * @return Unlinked entry, or NO_ENTRY without memory.
 */
uint16_t RouteCache::acquireEntry()
{
    const size_t blockBytes = (size_t)1 << blockShift;
    if (((size_t)liveBlocks << blockShift) < MAX_BYTES &&
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= RESERVE_BYTES + blockBytes)
    {
        if (vacant == NO_ENTRY)
        {
            entries.push_back({nullptr, NO_BLOCK, NO_ENTRY, NO_ENTRY});
            vacant = (uint16_t)(entries.size() - 1);
        }
        void* data = heap_caps_malloc(blockBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (data)
        {
            const uint16_t entry = vacant;
            vacant = entries[entry].newer;
            entries[entry].data = static_cast<uint8_t*>(data);
            ++liveBlocks;
            return entry;
        }
    }
    return dropOldest();
}

/**
 * @brief Takes the least recently used block out of the cache, keeping its memory.
 *
 * @return Unlinked entry, or NO_ENTRY when the cache is empty.
 */
uint16_t RouteCache::dropOldest()
{
    const uint16_t entry = oldest;
    if (entry == NO_ENTRY)
        return NO_ENTRY;
    unlink(entry);
    if (entries[entry].block != NO_BLOCK)
        entryOf[entries[entry].block] = NO_ENTRY;
    entries[entry].block = NO_BLOCK;
    return entry;
}

/**
 * @brief Removes an entry from the order of use.
 *
 * @param entry Entry to remove.
 */
void RouteCache::unlink(uint16_t entry)
{
    const Entry& e = entries[entry];
    if (e.newer != NO_ENTRY)
        entries[e.newer].older = e.older;
    else
        newest = e.older;
    if (e.older != NO_ENTRY)
        entries[e.older].newer = e.newer;
    else
        oldest = e.newer;
}

/**
 * @brief Puts an entry first in the order of use.
 *
 * @param entry Unlinked entry.
 */
void RouteCache::linkNewest(uint16_t entry)
{
    entries[entry].newer = NO_ENTRY;
    entries[entry].older = newest;
    if (newest != NO_ENTRY)
        entries[newest].newer = entry;
    else
        oldest = entry;
    newest = entry;
}
