/**
 * @file packSlots.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Map archives kept open, shared by the native and the PMTiles readers
 * @version 0.3.3
 * @date 2026-12
 */

#pragma once

#include <cstdint>
#include <cstdio>

#include "esp_heap_caps.h"
#include "storage.hpp"

/**
 * @brief Allocates a buffer preferring PSRAM, falling back to internal RAM.
 *
 * @param bytes Byte count to allocate.
 * @return Pointer to the buffer, or nullptr on failure.
 */
inline void* allocPsramFirst(size_t bytes)
{
    void* buffer = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (buffer == nullptr)
        buffer = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return buffer;
}

/** @brief What every open archive has, whatever its format. */
struct OpenPack
{
    FILE* file = nullptr;
    uint8_t zoom = 0;
    uint32_t lastUse = 0;
};

/**
 * @brief Archives of the last zooms used, so going back to one does not open it again.
 *
 * @tparam Pack  State of one archive: an OpenPack whose release() frees what it owns.
 * @tparam Slots Archives open at once.
 */
template <typename Pack, uint8_t Slots>
class PackSlots
{
public:
    /// Archive in use. Never null: without one open it is an empty slot.
    Pack* active = slots;

    /** @brief Whether the archive in use is the one of a zoom. */
    bool isActive(uint8_t zoom) const { return active->file != nullptr && active->zoom == zoom; }

    /** @brief Puts in use the archive of a zoom, false when it is not open. */
    bool reuse(uint8_t zoom)
    {
        for (Pack& pack : slots)
        {
            if (pack.file == nullptr || pack.zoom != zoom)
                continue;
            active = &pack;
            touch();
            return true;
        }
        return false;
    }

    /** @brief Puts in use an empty slot, closing the least recently used archive when there is none. */
    void claim()
    {
        active = slots;
        for (Pack& pack : slots)
        {
            if (pack.lastUse < active->lastUse)
                active = &pack;
        }
        clear(*active);
    }

    /** @brief Marks the archive in use as the last one used. */
    void touch() { active->lastUse = ++clock; }

    /** @brief Closes one archive and leaves its slot empty. */
    void clear(Pack& pack)
    {
        if (pack.file != nullptr)
            storage.close(pack.file);
        pack.release();
        pack = Pack();
    }

    /** @brief Closes every archive. */
    void clearAll()
    {
        for (Pack& pack : slots)
            clear(pack);
    }

private:
    Pack slots[Slots];
    uint32_t clock = 0;
};
