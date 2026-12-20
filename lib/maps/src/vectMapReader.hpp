/**
 * @file vectMapReader.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  NAV tile reader for ESP32 - IceNav Navigation Tiles
 * @version 0.3.3
 * @date 2026-10
 *
 * NPK2 pack: MapHeader (23B) + sparse index (u32 count, coverage bitmap, popcount rank
 * table, compact 8B entries) + global RGB565 color palette + tile data. Coverage bitmap
 * has one bit per grid cell; a rank table (u32 per 64 bitmap bytes = 512 cells) gives the
 * compact-entry position in O(1). Each tile has a 6-byte header; features use an 8-byte
 * fixed header (1-byte palette color index) followed by varint coord_count and payload_size.
 *
 * Up to NAV_PACK_SLOTS packs stay open at once (the most recently used zooms), so moving
 * between them does not reopen the pack nor reload its palette.
 */

#pragma once

#include <cstdint>
#include <cstdio>

#include "packSlots.hpp"

static constexpr uint8_t NAV_PACK_HDR_SIZE           = 23;

static constexpr uint8_t NAV_SPARSE_COUNT_SIZE       = 4;
static constexpr uint8_t NAV_RANK_STRIDE_BYTES       = 64;

static constexpr uint8_t NAV_PACK_SLOTS              = 3;

static constexpr uint8_t NAV_TILE_HDR_FEAT_COUNT_OFF = 4;
static constexpr uint8_t NAV_TILE_HDR_SIZE           = 6;

static constexpr uint8_t NAV_FEAT_GEOM_OFF           = 0;
static constexpr uint8_t NAV_FEAT_COLOR_IDX_OFF      = 1;
static constexpr uint8_t NAV_FEAT_ZP_OFF             = 2;
static constexpr uint8_t NAV_FEAT_WP_OFF             = 3;
static constexpr uint8_t NAV_FEAT_BX1_OFF            = 4;
static constexpr uint8_t NAV_FEAT_BY1_OFF            = 5;
static constexpr uint8_t NAV_FEAT_BX2_OFF            = 6;
static constexpr uint8_t NAV_FEAT_BY2_OFF            = 7;
static constexpr uint8_t NAV_FEAT_HDR_FIXED_SIZE     = 8;

/** @brief Geometry type of a vector feature. */
enum class NavGeomType : uint8_t
{
    Point = 1,
    LineString = 2,
    Polygon = 3,
    Text = 4
};

/** @brief Reader of the per-zoom NPK2 vector packs. */
class VectMapReader
{
public:
    static void closePack();
    static bool openPack(uint8_t zoom);
    static bool findTileInPack(uint32_t tileX, uint32_t tileY, uint32_t& offset, uint32_t& size);

    /** @brief Byte range of one tile inside a pack. */
    struct IndexEntry
    {
        uint32_t offset;
        uint32_t size;
    };

    /** @brief Colour of a palette index, white when out of range. */
    static inline uint16_t paletteColor(uint8_t index)
    {
        return index < packs.active->paletteCount ? packs.active->palette[index] : 0xFFFF;
    }

    /** @brief File of the active pack, null when none is open. */
    static inline FILE* file() { return packs.active->file; }

    /** @brief Read the raw value of a varint of up to five bytes; no zigzag decoding. */
    template <typename Byte, typename Value>
    static inline bool readVarInt(Byte*& p, const uint8_t* end, Value& out)
    {
        uint32_t result = 0;
        int shift = 0;
        for (int i = 0; i < 5; i++)
        {
            if (p >= end)
                return false;
            uint8_t byte = *p++;
            result |= (uint32_t)(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0)
            {
                out = (Value)result;
                return true;
            }
            shift += 7;
        }
        return false;
    }

    /** @brief Decode a zigzag-encoded value. */
    static inline int32_t decodeZigZag(int32_t n)
    {
        return (n >> 1) ^ -(n & 1);
    }

private:
    /** @brief One open pack: the geometry of its index and its palette. */
    struct Pack : OpenPack
    {
        uint32_t  tilesWide = 0;
        uint32_t  tilesHigh = 0;
        uint32_t  minX = 0;
        uint32_t  minY = 0;
        uint32_t  indexBase = 0;
        uint32_t  rankBase = 0;
        uint32_t  entriesBase = 0;
        uint32_t  bitmapBytes = 0;
        uint16_t* palette = nullptr;
        uint16_t  paletteCount = 0;

        void release() { heap_caps_free(palette); }
    };

    static PackSlots<Pack, NAV_PACK_SLOTS> packs;

    static bool parsePackHeader(uint8_t zoom);
};
