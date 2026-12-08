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
 * Up to NAV_PACK_SLOTS packs stay open at once (the active zoom and the one used before it),
 * so alternating between two zoom levels does not reopen the pack nor reload its palette.
 */

#pragma once

#include <cstdint>
#include <cstdio>

static constexpr uint8_t NAV_PACK_HDR_SIZE           = 23;

static constexpr uint8_t NAV_SPARSE_COUNT_SIZE       = 4;
static constexpr uint8_t NAV_RANK_STRIDE_BYTES       = 64;

static constexpr uint8_t NAV_PACK_SLOTS              = 2;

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
    static FILE* packFile;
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
        return index < paletteCount ? colorPalette[index] : 0xFFFF;
    }

    /** @brief Read an unsigned varint of up to five bytes. */
    static inline bool readVarIntU(const uint8_t*& p, const uint8_t* end, uint32_t& out)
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
                out = result;
                return true;
            }
            shift += 7;
        }
        return false;
    }

    /** @brief Same as readVarIntU, returning the raw value as signed; no zigzag decoding. */
    static inline bool readVarInt(uint8_t*& p, const uint8_t* end, int32_t& out)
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
                out = (int32_t)result;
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
    static uint8_t  currentZoom;
    static uint32_t tilesWide;
    static uint32_t tilesHigh;
    static uint32_t minX;
    static uint32_t minY;

    static uint32_t indexBase;
    static uint32_t rankBase;
    static uint32_t entriesBase;
    static uint32_t bitmapBytes;
    static uint32_t indexCount;

    static uint16_t* colorPalette;
    static uint16_t  paletteCount;

    /**
     * @brief Everything one open pack needs to become the active pack again.
     */
    struct PackSlot
    {
        FILE*     file;
        uint8_t   zoom;
        uint32_t  tilesWide;
        uint32_t  tilesHigh;
        uint32_t  minX;
        uint32_t  minY;
        uint32_t  indexBase;
        uint32_t  rankBase;
        uint32_t  entriesBase;
        uint32_t  bitmapBytes;
        uint32_t  indexCount;
        uint16_t* palette;
        uint16_t  paletteCount;
    };

    static PackSlot packSlots[NAV_PACK_SLOTS];
    static uint8_t  activeSlot;

    static void closeActivePack();
    static void resetActiveState();
    static void saveActiveSlot();
    static void loadActiveSlot(uint8_t slot);
    static void clearSlot(uint8_t slot);
    static bool parsePackHeader(uint8_t zoom);
};
