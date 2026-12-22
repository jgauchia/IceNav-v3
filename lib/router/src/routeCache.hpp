/**
 * @file routeCache.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Block cache of ROUTE.bin that lives in the PSRAM left free
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "PsramAllocator.hpp"

/**
 * @brief Reads ROUTE.bin through fixed-size blocks, dropping the least recently used one.
 *
 * @details It fills the free PSRAM and gives its blocks back when the route search asks for memory.
 */
class RouteCache
{
public:
    RouteCache() = default;
    RouteCache(const RouteCache&) = delete;
    RouteCache& operator=(const RouteCache&) = delete;
    ~RouteCache() { clear(); }

    void     open(FILE* routeFile, size_t size);
    void     clear();
    bool     read(uint32_t offset, void* dst, size_t size);
    uint8_t* takeBlock();

    /** @brief log2 of the block size in bytes. */
    uint32_t shift() const { return blockShift; }

private:
    static constexpr uint16_t NO_ENTRY = UINT16_MAX;
    static constexpr uint32_t NO_BLOCK = UINT32_MAX;

    /** @brief One cached block and its neighbours in order of use. */
    struct Entry
    {
        uint8_t* data;
        uint32_t block;
        uint16_t newer;
        uint16_t older;
    };

    const uint8_t* fetch(uint32_t block);
    uint16_t acquireEntry();
    uint16_t dropOldest();
    void     unlink(uint16_t entry);
    void     linkNewest(uint16_t entry);

    std::vector<Entry, PsramAllocator<Entry>>       entries;
    std::vector<uint16_t, PsramAllocator<uint16_t>> entryOf; // entry that holds each block of the file

    FILE*    file       = nullptr;
    size_t   fileSize   = 0;
    uint32_t blockShift = 0;
    uint32_t liveBlocks = 0;
    uint16_t newest     = NO_ENTRY;
    uint16_t oldest     = NO_ENTRY;
    uint16_t vacant     = NO_ENTRY; // entries whose block was given away, chained by newer
};
