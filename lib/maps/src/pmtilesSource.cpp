/**
 * @file pmtilesSource.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) - Render Maps
 * @brief  PMTiles source of the map engine: reads, inflates and decodes MVT tiles into its arena
 * @version 0.4.0
 * @date 2026-12
 */

#include "mapSource.hpp"

#include <algorithm>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "pmtilesReader.hpp"
#include "varint.hpp"
#include "PsramAllocator.hpp"

static const char* TAG = "MAPS";

/// Vertices kept for a single layer feature. Matches Maps::MAX_POLYGON_POINTS,
/// which is private: a longer ring would be refused by the renderer.
static constexpr uint16_t PMTILES_MAX_POINTS = 8192;
/// Inflated tile scratch: the densest measured z15 tile is 566 KB.
#if defined(CONFIG_IDF_TARGET_ESP32P4)
static constexpr size_t PMTILES_TILE_BYTES = 1024 * 1024;
#else
static constexpr size_t PMTILES_TILE_BYTES = 768 * 1024;
#endif

/**
 * @brief Arena block size for the PSRAM the board actually has.
 *
 * @details Sizes follow the installed PSRAM: 512 KB on 32 MB, 256 KB on 16 MB. On 8 MB, 128 KB, which fits in the
 *          holes of about 200 KB a 3D pass leaves.
 *
 * @return Bytes per arena block.
 */
static size_t pmtilesArenaBlockBytes()
{
    const size_t psramTotal = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    if (psramTotal >= 32u * 1024u * 1024u)
        return 512 * 1024;
    if (psramTotal >= 16u * 1024u * 1024u)
        return 256 * 1024;
    return 128 * 1024;
}

/// Scratch a pass falls back to when the full ceiling cannot share PSRAM with an
/// arena block. Kept small: a bigger tile grows it, and 384 KB may not exist.
static constexpr size_t PMTILES_TILE_FLOOR_BYTES = 192 * 1024;

/// Smallest block accepted when PSRAM keeps no room for a full one. A densest 3D
/// tile needs about 230 KB, so a 100 KB leftover still decodes most of it.
static constexpr size_t PMTILES_ARENA_MIN_BLOCK_BYTES = 32 * 1024;

/// Blocks below this size keep the eager second-block reserve.
static constexpr size_t PMTILES_ARENA_EAGER_BELOW_BYTES = 512 * 1024;

/// Compressed tile room kept for the whole pass. A z10 tile reached 197 KB, and the
/// buffer has to exist before the arena takes the heap, or the low zooms lose tiles.
static constexpr size_t PMTILES_COMPRESSED_BYTES = 256 * 1024;

/// Highest zoom that takes the fixed compressed buffer. From z13 up the tiles are
/// small and the buffer grows to the tile, which leaves the arena more room.
static constexpr uint8_t PMTILES_COMPRESSED_RESERVE_MAX_ZOOM = 12;

/**
 * @brief Pick the first inflated-tile scratch size from the PSRAM of the module.
 *
 * @details Without PSRAM to spare the scratch starts at the floor and grows to the tile, so the
 *          arena is not left with the remains. With it, both buffers come out of the largest free
 *          block, and the ceiling stays only while the block still holds the arena afterwards.
 *
 * @return Bytes to request for the inflated tile scratch.
 */
static size_t pmtilesInitialTileBytes()
{
    if (!hasSparePsram() ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < PMTILES_TILE_BYTES + pmtilesArenaBlockBytes())
        return PMTILES_TILE_FLOOR_BYTES;
    return PMTILES_TILE_BYTES;
}

/// A drawable kind derived from a style rule. None marks a class the firmware knows
/// about on purpose only to keep it off the map.
enum class PmtilesKind : uint8_t
{
    Fill,
    Line,
    Text,
    None
};

/// One row of the compiled style table: layer and optional class to a drawable.
struct PmtilesStyleRule
{
    const char* layer;
    const char* cls;
    uint16_t color;
    uint8_t width;
    uint8_t priority;
    uint8_t minZoom;
    PmtilesKind kind;
};

/**
 * @brief Packs an RGB888 color into RGB565.
 *
 * @param red Red component.
 * @param green Green component.
 * @param blue Blue component.
 * @return RGB565 color.
 */
static constexpr uint16_t rgb565(uint8_t red, uint8_t green, uint8_t blue)
{
    return (uint16_t)(((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3));
}

/// Compiled style: the rules the firmware draws. Protomaps basemap layers and
/// classes only, ordered so a specific class wins over its layer default.
/// The layers an older basemap carried and the current one does not — `natural`
/// and `physical_line` — get no rule: the same ground and water arrive here as
/// `landcover`, `landuse` and `water`, and a rule for a layer no tile carries
/// never matches anything.
///
/// Classes, colours and first zoom follow `features.json` of Tile-Generator, so
/// the vector path draws at least what the raster packs draw, and OSM Carto fills
/// the rows where a basemap class means something other than the OSM tag of the
/// same name (`water`, `basin`, `boundaries`). The priority is the z-order nibble
/// of that file, which is also what the aggressive LOD pass skips while panning.
static const PmtilesStyleRule PMTILES_STYLE[] =
{
    {"earth",      "cliff",          rgb565(153, 153, 153),   2,  2, 11, PmtilesKind::Line},
    {"earth",      "earth",          rgb565(242, 239, 233),   0,  0,  0, PmtilesKind::Fill},
    {"earth",      nullptr,          rgb565(242, 239, 233),   0,  0,  0, PmtilesKind::Fill},
    {"landcover",  "farmland",       rgb565(238, 240, 214),   0,  2,  9, PmtilesKind::Fill},
    {"landcover",  "forest",         rgb565(173, 209, 158),   0,  2,  8, PmtilesKind::Fill},
    {"landcover",  "glacier",        rgb565(222, 237, 237),   0,  2, 10, PmtilesKind::Fill},
    {"landcover",  "grassland",      rgb565(206, 236, 177),   0,  5,  9, PmtilesKind::Fill},
    {"landcover",  "sand",           rgb565(245, 233, 199),   0,  2, 12, PmtilesKind::Fill},
    {"landcover",  "scrub",          rgb565(201, 215, 172),   0,  2, 10, PmtilesKind::Fill},
    {"landcover",  "urban_area",     rgb565(225, 224, 224),   0,  1,  8, PmtilesKind::Fill},
    {"landcover",  "wood",           rgb565(173, 209, 158),   0,  2,  8, PmtilesKind::Fill},
    {"landcover",  nullptr,          rgb565(242, 239, 233),   0,  0,  8, PmtilesKind::Fill},
    {"landuse",    "aerodrome",      rgb565(231, 230, 222),   0,  1, 10, PmtilesKind::Fill},
    {"landuse",    "allotments",     rgb565(202, 226, 193),   0,  2, 10, PmtilesKind::Fill},
    {"landuse",    "bare_rock",      rgb565(238, 230, 221),   0,  6,  8, PmtilesKind::Fill},
    {"landuse",    "cemetery",       rgb565(170, 203, 175),   0,  3, 11, PmtilesKind::Fill},
    {"landuse",    "dam",            rgb565(173, 173, 173),   0,  6, 12, PmtilesKind::Fill},
    {"landuse",    "farmland",       rgb565(238, 240, 214),   0,  2,  9, PmtilesKind::Fill},
    {"landuse",    "forest",         rgb565(173, 209, 158),   0,  2,  8, PmtilesKind::Fill},
    {"landuse",    "grass",          rgb565(206, 236, 177),   0,  5,  9, PmtilesKind::Fill},
    {"landuse",    "grassland",      rgb565(206, 236, 177),   0,  5,  9, PmtilesKind::Fill},
    {"landuse",    "industrial",     rgb565(235, 219, 232),   0,  1, 10, PmtilesKind::Fill},
    {"landuse",    "meadow",         rgb565(206, 236, 177),   0,  5, 10, PmtilesKind::Fill},
    {"landuse",    "military",       rgb565(245, 191, 191),   0,  2, 10, PmtilesKind::Fill},
    {"landuse",    "nature_reserve", rgb565(242, 239, 233),   0,  1, 12, PmtilesKind::Fill},
    {"landuse",    "other",          rgb565(242, 239, 233),   0,  1, 10, PmtilesKind::Fill},
    {"landuse",    "park",           rgb565(199, 250, 203),   0,  4, 12, PmtilesKind::Fill},
    {"landuse",    "pitch",          rgb565(169, 224, 203),   0,  5, 13, PmtilesKind::Fill},
    {"landuse",    "playground",     rgb565(214, 255, 218),   0,  4, 12, PmtilesKind::Fill},
    {"landuse",    "residential",    rgb565(225, 224, 224),   0,  1,  8, PmtilesKind::Fill},
    {"landuse",    "runway",         rgb565(178, 181, 209),   0,  6, 12, PmtilesKind::Fill},
    {"landuse",    "school",         rgb565(255, 255, 229),   0,  4, 13, PmtilesKind::Fill},
    {"landuse",    "scrub",          rgb565(201, 215, 172),   0,  2, 10, PmtilesKind::Fill},
    {"landuse",    "wetland",        rgb565(172, 210, 191),   0,  4, 11, PmtilesKind::Fill},
    {"landuse",    "wood",           rgb565(173, 209, 158),   0,  2,  8, PmtilesKind::Fill},
    {"landuse",    "zoo",            rgb565(214, 255, 218),   0,  4, 10, PmtilesKind::Fill},
    {"landuse",    nullptr,          rgb565(242, 239, 233),   0,  1, 10, PmtilesKind::Fill},
    {"water",      "basin",          rgb565(170, 211, 223),   0,  7, 11, PmtilesKind::Fill},
    {"water",      "canal",          rgb565(170, 211, 223),   2,  7, 10, PmtilesKind::Line},
    {"water",      "lake",           rgb565(170, 211, 223),   0,  7,  6, PmtilesKind::Fill},
    {"water",      "ocean",          rgb565(170, 211, 223),   0,  7,  6, PmtilesKind::Fill},
    {"water",      "river",          rgb565(170, 211, 223),   2,  7,  8, PmtilesKind::Line},
    {"water",      "stream",         rgb565(170, 211, 223),   2,  7, 13, PmtilesKind::Line},
    {"water",      "swimming_pool",  rgb565(170, 211, 223),   0,  7, 14, PmtilesKind::Fill},
    {"water",      "water",          rgb565(170, 211, 223),   0,  7,  8, PmtilesKind::Fill},
    {"water",      nullptr,          rgb565(170, 211, 223),   0,  7,  6, PmtilesKind::Fill},
    {"buildings",  "building",       rgb565(217, 208, 201),   0,  7, 13, PmtilesKind::Fill},
    {"buildings",  "building_part",  rgb565(217, 208, 201),   0,  7, 14, PmtilesKind::Fill},
    {"buildings",  nullptr,          rgb565(217, 208, 201),   0,  7, 13, PmtilesKind::Fill},
    {"boundaries", "country",        rgb565(141, 97, 139),    3,  3,  6, PmtilesKind::Line},
    {"boundaries", "county",         rgb565(141, 97, 139),    2,  3,  9, PmtilesKind::Line},
    {"boundaries", "locality",       rgb565(141, 97, 139),    2,  3, 13, PmtilesKind::Line},
    {"boundaries", "region",         rgb565(141, 97, 139),    2,  3,  6, PmtilesKind::Line},
    {"boundaries", nullptr,          rgb565(141, 97, 139),    2,  3,  6, PmtilesKind::Line},
    {"roads",      "aeroway",        rgb565(178, 181, 209),   2,  6, 12, PmtilesKind::Line},
    {"roads",      "ferry",          rgb565(0, 0, 0),         0,  0,  0, PmtilesKind::None},
    {"roads",      "highway",        rgb565(232, 146, 162),   8, 14,  6, PmtilesKind::Fill},
    {"roads",      "major_road",     rgb565(252, 214, 164),   7, 13,  7, PmtilesKind::Fill},
    {"roads",      "minor_road",     rgb565(255, 255, 255),   4, 12, 12, PmtilesKind::Fill},
    {"roads",      "path",           rgb565(248, 133, 118),   2,  8, 14, PmtilesKind::Fill},
    {"roads",      "rail",           rgb565(136, 136, 136),   2, 15, 10, PmtilesKind::Fill},
    {"roads",      nullptr,          rgb565(255, 255, 255),   4, 12, 12, PmtilesKind::Line},
    {"places",     "locality",       rgb565(85, 85, 85),      0, 12,  8, PmtilesKind::Text},
    {"places",     "macrohood",      rgb565(102, 102, 102),   0, 12, 12, PmtilesKind::Text},
    {"places",     "neighbourhood",  rgb565(102, 102, 102),   0, 12, 13, PmtilesKind::Text},
};

/// A decoded vertex, in tile units.
struct PmtilesPoint
{
    int32_t x;
    int32_t y;
};

/// Position inside the geometry of a feature while its commands are read.
struct PmtilesPath
{
    int32_t cursorX = 0;            /**< Last vertex read, in layer units. */
    int32_t cursorY = 0;
    int32_t lastPixelX = INT32_MIN; /**< Pixel of the last vertex kept. No vertex reaches INT32_MIN. */
    int32_t lastPixelY = INT32_MIN;
    uint32_t pointCount = 0;        /**< Vertices kept in pmtilesPoints. */
    bool truncated = false;         /**< A vertex did not fit. */
};

/// Geometry scratch reused across features of the same pass. Kept in PSRAM: at
/// the renderer's point ceiling it is 64 KB, too much internal SRAM on the S3.
static std::vector<PmtilesPoint, PsramAllocator<PmtilesPoint>> pmtilesPoints;
static std::vector<uint16_t, PsramAllocator<uint16_t>> pmtilesRingEnds;

/// What the decoder reads from an attribute.
enum class PmtilesKeyUse : uint8_t
{
    None,
    Class,
    Detail,
    Name,
    MinZoom
};

/// Layer dictionaries. Static because a tile with hundreds of values does not
/// fit on the render task stack next to the decode call.
static const uint8_t* pmtilesKeySlices[128];
static size_t pmtilesKeyLengths[128];
static PmtilesKeyUse pmtilesKeyUses[128];
static const uint8_t* pmtilesValueSlices[512];
static size_t pmtilesValueLengths[512];

/// Rule resolved for each value of the current layer, so a class shared by every
/// feature is looked up once. 0xFF marks a value not seen yet.
static constexpr uint8_t PMTILES_RULE_UNSET = 0xFF;
static constexpr uint8_t PMTILES_RULE_NONE = 0xFE;
static uint8_t pmtilesValueRule[512];

/**
 * @brief Append an unsigned varint to a buffer.
 *
 * @param dst    Destination cursor, advanced past the varint.
 * @param dstEnd End of the destination.
 * @param value  Value to write.
 * @return True when the value fitted.
 */
static bool writeVarint(uint8_t*& dst, uint8_t* dstEnd, uint32_t value)
{
    while (value > 0x7F)
    {
        if (dst >= dstEnd)
            return false;
        *dst++ = (uint8_t)((value & 0x7F) | 0x80);
        value >>= 7;
    }
    if (dst >= dstEnd)
        return false;
    *dst++ = (uint8_t)value;
    return true;
}

/**
 * @brief Read a varint of any length and keep its low 32 bits.
 *
 * @param p     Cursor, advanced past the varint.
 * @param end   End of the buffer.
 * @param value Output value.
 * @return True when a complete varint was read.
 */
static __attribute__((noinline)) bool readLongVarint(const uint8_t*& p, const uint8_t* end, uint32_t& value)
{
    uint64_t wide = 0;
    if (!readVarint(p, end, wide))
        return false;
    value = (uint32_t)wide;
    return true;
}

/**
 * @brief Read a varint that is expected to take one or two bytes.
 *
 * @param p     Cursor, advanced past the varint.
 * @param end   End of the buffer.
 * @param value Output value, its low 32 bits.
 * @return True when a complete varint was read.
 */
static inline bool readShortVarint(const uint8_t*& p, const uint8_t* end, uint32_t& value)
{
    if (end - p >= 2)
    {
        const uint32_t low = p[0];
        if (low < 0x80)
        {
            value = low;
            p += 1;
            return true;
        }
        const uint32_t high = p[1];
        if (high < 0x80)
        {
            value = (low & 0x7F) | (high << 7);
            p += 2;
            return true;
        }
    }

    // Copies, so the caller keeps its cursor and value in registers.
    const uint8_t* cursor = p;
    uint32_t wide = 0;
    if (!readLongVarint(cursor, end, wide))
        return false;
    p = cursor;
    value = wide;
    return true;
}

/**
 * @brief Read the vertices of one MoveTo or LineTo command into pmtilesPoints.
 *
 * @details A vertex on the pixel of the previous one draws nothing at 256 px and is dropped, so a dense
 *          ring stays whole. A ring over the budget is closed where it stops.
 *
 * @param geom         Geometry cursor, advanced past the vertices.
 * @param geomEnd      End of the geometry.
 * @param commandCount Vertices of the command.
 * @param extent       Layer extent.
 * @param path         Position inside the feature, updated.
 * @return False when the geometry ends before the command.
 */
static __attribute__((noinline)) bool readPmtilesPoints(const uint8_t*& geom, const uint8_t* geomEnd, uint32_t commandCount, uint32_t extent,
                                                    PmtilesPath& path)
{
    // At extent 4096 scaling is the identity, and the division costs a __divdi3 per vertex.
    const bool nativeExtent = (extent == 4096);
    const uint8_t* cursor = geom;
    int32_t cursorX = path.cursorX;
    int32_t cursorY = path.cursorY;
    int32_t lastPixelX = path.lastPixelX;
    int32_t lastPixelY = path.lastPixelY;
    PmtilesPoint* next = pmtilesPoints.data() + path.pointCount;
    const PmtilesPoint* pointsEnd = pmtilesPoints.data() + PMTILES_MAX_POINTS;

    for (uint32_t left = commandCount; left > 0; left--)
    {
        uint32_t deltaX = 0;
        uint32_t deltaY = 0;
        if (!readShortVarint(cursor, geomEnd, deltaX) || !readShortVarint(cursor, geomEnd, deltaY))
            return false;
        cursorX += decodeZigZag((int32_t)deltaX);
        cursorY += decodeZigZag((int32_t)deltaY);

        int32_t scaledX = cursorX;
        int32_t scaledY = cursorY;
        if (!nativeExtent)
        {
            scaledX = (int32_t)((int64_t)cursorX * 4096 / (int64_t)extent);
            scaledY = (int32_t)((int64_t)cursorY * 4096 / (int64_t)extent);
        }

        const int32_t pixelX = scaledX >> 4;
        const int32_t pixelY = scaledY >> 4;
        if (pixelX == lastPixelX && pixelY == lastPixelY)
            continue;
        if (next == pointsEnd)
        {
            path.truncated = true;
            continue;
        }
        next->x = scaledX;
        next->y = scaledY;
        next++;
        lastPixelX = pixelX;
        lastPixelY = pixelY;
    }

    geom = cursor;
    path.cursorX = cursorX;
    path.cursorY = cursorY;
    path.lastPixelX = lastPixelX;
    path.lastPixelY = lastPixelY;
    path.pointCount = (uint32_t)(next - pmtilesPoints.data());
    return true;
}

/**
 * @brief Write a slice of pmtilesPoints as deltas in zigzag varints, and its bounding box in pixels.
 *
 * @details The box is clamped to the tile at the end: clamping keeps the order, so the result is the
 *          same as clamping every vertex.
 *
 * @param dst        Destination cursor, advanced past the vertices.
 * @param dstEnd     End of the destination.
 * @param firstPoint First vertex of the slice.
 * @param count      Vertices of the slice, at least one.
 * @param box        Output: left, top, right and bottom pixels.
 * @return True when every vertex fitted.
 */
static __attribute__((noinline)) bool writePmtilesPoints(uint8_t*& dst, uint8_t* dstEnd, uint32_t firstPoint,
                                                     uint32_t count, uint8_t* box)
{
    const PmtilesPoint* point = pmtilesPoints.data() + firstPoint;
    uint8_t* write = dst;
    int32_t lastX = 0;
    int32_t lastY = 0;
    int32_t minX = INT16_MAX;
    int32_t minY = INT16_MAX;
    int32_t maxX = INT16_MIN;
    int32_t maxY = INT16_MIN;

    for (uint32_t left = count; left > 0; left--)
    {
        const int32_t x = point->x;
        const int32_t y = point->y;
        point++;
        const int32_t deltaX = x - lastX;
        const int32_t deltaY = y - lastY;
        lastX = x;
        lastY = y;
        if (!writeVarint(write, dstEnd, ((uint32_t)deltaX << 1) ^ (uint32_t)(deltaX >> 31)) ||
            !writeVarint(write, dstEnd, ((uint32_t)deltaY << 1) ^ (uint32_t)(deltaY >> 31)))
            return false;

        const int32_t pixelX = (int16_t)(x >> 4);
        const int32_t pixelY = (int16_t)(y >> 4);
        minX = std::min(minX, pixelX);
        maxX = std::max(maxX, pixelX);
        minY = std::min(minY, pixelY);
        maxY = std::max(maxY, pixelY);
    }

    dst = write;
    box[0] = (uint8_t)std::clamp<int32_t>(minX, 0, 255);
    box[1] = (uint8_t)std::clamp<int32_t>(minY, 0, 255);
    box[2] = (uint8_t)std::clamp<int32_t>(maxX, 0, 255);
    box[3] = (uint8_t)std::clamp<int32_t>(maxY, 0, 255);
    return true;
}

/**
 * @brief Find the index of the style rule that applies to a layer and class.
 *
 * @details Returns the index so the caller can memoize it per value: the same class
 *          arrives in every feature of the layer and used to walk the table again.
 *
 * @param layer     Layer name of the MVT feature.
 * @param layerLen  Length of the layer name.
 * @param cls       Class or kind value, may be nullptr.
 * @param clsLen    Length of the class value.
 * @return Index into PMTILES_STYLE, or -1 when no rule matches.
 */
static int16_t findStyleIndex(const char* layer, size_t layerLen, const char* cls, size_t clsLen)
{
    int16_t index = 0;
    for (const PmtilesStyleRule& rule : PMTILES_STYLE)
    {
        if (strlen(rule.layer) == layerLen && strncmp(rule.layer, layer, layerLen) == 0)
        {
            if (rule.cls == nullptr)
                return index;
            if (cls != nullptr && strlen(rule.cls) == clsLen && strncmp(rule.cls, cls, clsLen) == 0)
                return index;
        }
        index++;
    }
    return -1;
}

/**
 * @brief Report whether a layer has style rules and which one is its default.
 *
 * @details Without a default rule only the features whose class matches are drawn: `places` keeps the localities and
 *          drops the neighbourhoods.
 *
 * @param layer       Layer name of the MVT feature.
 * @param layerLen    Length of the layer name.
 * @param defaultRule Output: the default rule, zeroed when the layer has none.
 * @param hasText     Output: true when a rule of the layer draws labels.
 * @return True when the layer appears in the style table.
 */
static bool layerHasRules(const char* layer, size_t layerLen, PmtilesStyleRule& defaultRule, bool& hasText)
{
    bool found = false;
    hasText = false;
    for (const PmtilesStyleRule& rule : PMTILES_STYLE)
    {
        if (strlen(rule.layer) != layerLen || strncmp(rule.layer, layer, layerLen) != 0)
            continue;
        found = true;
        if (rule.cls == nullptr)
            defaultRule = rule;
        if (rule.kind == PmtilesKind::Text)
            hasText = true;
    }
    return found;
}

/**
 * @brief Tell whether a detailed kind is kept off the map.
 *
 * @details Sidewalks and crossings run less than a pixel away from a street that is drawn over them, so
 *          only loose pieces of them showed.
 *
 * @param detail Detailed kind.
 * @param length Length of the detailed kind.
 * @return True when the feature is not drawn.
 */
static bool isHiddenDetail(const char* detail, size_t length)
{
    return length == 8 && (strncmp(detail, "sidewalk", 8) == 0 || strncmp(detail, "crossing", 8) == 0);
}

/**
 * @brief Tell what the decoder reads from an attribute, once per layer instead of once per feature.
 *
 * @param name     Attribute name.
 * @param length   Length of the attribute name.
 * @param hasText  True when the layer draws labels, the only ones that use the name and its zoom.
 * @return Use of the attribute.
 */
static PmtilesKeyUse classifyKey(const char* name, size_t length, bool hasText)
{
    if ((length == 5 && strncmp(name, "class", 5) == 0) ||
        (length == 4 && strncmp(name, "kind", 4) == 0) ||
        (length == 8 && strncmp(name, "subclass", 8) == 0))
        return PmtilesKeyUse::Class;
    if (length == 11 && strncmp(name, "kind_detail", 11) == 0)
        return PmtilesKeyUse::Detail;
    if (hasText && length == 4 && strncmp(name, "name", 4) == 0)
        return PmtilesKeyUse::Name;
    if (hasText && length == 8 && strncmp(name, "min_zoom", 8) == 0)
        return PmtilesKeyUse::MinZoom;
    return PmtilesKeyUse::None;
}

/**
 * @brief Opens the PMTiles archive of the zoom and its decode scratch.
 *
 * @param zoom        Zoom level of the pass.
 * @param zoomChanged True on the first pass of a new zoom; the archive is opened on any first pass.
 */
void Maps::PmtilesSource::openZoom(uint8_t zoom, bool zoomChanged)
{
    (void)zoomChanged;
    if (PmtilesReader::openPack(zoom))
        ensurePmtilesScratch();
    else
        ESP_LOGW(TAG, "PMTiles z%u not opened (%s)", (unsigned)zoom, PmtilesReader::lastError());
}

/**
 * @brief Reads and inflates a PMTiles tile into the tile buffer.
 *
 * @param tileX   Tile column.
 * @param tileY   Tile row.
 * @param zoom    Zoom level of the tile.
 * @param outSize Output: byte size of the inflated tile.
 * @return Tile data, or nullptr when the archive lacks it.
 */
const uint8_t* Maps::PmtilesSource::readTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize)
{
    outSize = 0;
    if (!PmtilesReader::isOpen())
        return nullptr;

    uint64_t offset = 0;
    uint32_t length = 0;
    if (!PmtilesReader::findTile(tileX, tileY, zoom, offset, length))
    {
        ESP_LOGW(TAG, "z%u tile %u,%u: %s", (unsigned)zoom, (unsigned)tileX, (unsigned)tileY,
                 PmtilesReader::lastError());
        return nullptr;
    }

    if (!ensurePmtilesScratch())
        return nullptr;

    // Low zooms carry tiles of 100 KB and more compressed, and the first tile of the
    // pass is the only moment the buffer can be sized before the arena takes the heap.
    if (zoom <= PMTILES_COMPRESSED_RESERVE_MAX_ZOOM)
        PmtilesReader::reserveTileBuffer(PMTILES_COMPRESSED_BYTES);

    // A low zoom tile inflates past the floor a 3D pass can afford. The archive
    // announces the size in the gzip trailer, so the scratch is grown before the
    // tile is inflated and that tile is read only once.
    const size_t inflatedBytes = PmtilesReader::inflatedSize(offset, length);
    if (inflatedBytes > pmtilesTileBufferSize)
    {
        growPmtilesScratch(inflatedBytes);
        if (!pmtilesTileBuffer)
            return nullptr;
    }

    if (!PmtilesReader::readTile(offset, length, pmtilesTileBuffer, pmtilesTileBufferSize, outSize))
    {
        ESP_LOGW(TAG, "z%u tile %u,%u: %s (scratch %u B)", (unsigned)zoom, (unsigned)tileX,
                 (unsigned)tileY, PmtilesReader::lastError(), (unsigned)pmtilesTileBufferSize);
        outSize = 0;
        return nullptr;
    }

    // The arena is taken once the tile is in hand: a low zoom tile needs several
    // hundred KB in the compressed buffer, and a block reserved before that left
    // the tile without room.
    if (!ensurePmtilesArena())
        return nullptr;
    return pmtilesTileBuffer;
}

/**
 * @brief Looks a tile up in the PMTiles archive of its zoom.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 * @return Unknown when the archive does not open or cannot be read.
 */
MapCoverage Maps::PmtilesSource::tileCoverage(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    uint64_t offset = 0;
    uint32_t length = 0;
    if (!PmtilesReader::openPack(zoom))
        return MapCoverage::Unknown;
    if (PmtilesReader::findTile(tileX, tileY, zoom, offset, length))
        return MapCoverage::Covered;
    return PmtilesReader::lastFailure() == PmtilesReader::Failure::TileMissing ? MapCoverage::Missing : MapCoverage::Unknown;
}

/**
 * @brief Starts reading the next compressed PMTiles tile.
 *
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @param zoom  Zoom level of the tile.
 */
void Maps::PmtilesSource::readNextTile(uint32_t tileX, uint32_t tileY, uint8_t zoom)
{
    uint64_t offset = 0;
    uint32_t length = 0;
    if (PmtilesReader::findTile(tileX, tileY, zoom, offset, length))
        PmtilesReader::startReadAhead(offset, length);
}

/**
 * @brief Allocate the PMTiles working buffers.
 *
 * @details The tile scratch is taken first and the arena block after it: on a
 *          board with 8 MB of PSRAM a 3D pass only has about 1 MB left, and an
 *          arena block taken beforehand left the scratch without room.
 *
 * @return True when both buffers are ready.
 */
bool Maps::PmtilesSource::ensurePmtilesBuffers()
{
    return ensurePmtilesScratch() && ensurePmtilesArena();
}

/**
 * @brief Allocate the inflated-tile scratch alone.
 *
 * @details The compressed buffer is taken before any arena block: a low zoom tile needs several hundred KB and would
 *          find no room after it.
 *
 * @return True when the scratch is ready.
 */
bool Maps::PmtilesSource::ensurePmtilesScratch()
{
    if (!pmtilesTileBuffer)
    {
        size_t tileBytes = pmtilesInitialTileBytes();
        pmtilesTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(tileBytes, MALLOC_CAP_SPIRAM));
        if (!pmtilesTileBuffer && tileBytes > PMTILES_TILE_FLOOR_BYTES)
        {
            tileBytes = PMTILES_TILE_FLOOR_BYTES;
            pmtilesTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(tileBytes, MALLOC_CAP_SPIRAM));
        }
        if (!pmtilesTileBuffer)
        {
            ESP_LOGE(TAG, "no memory for the PMTiles tile buffer (%u B): psram free %u, psram largest %u, internal free %u, internal largest %u",
                     (unsigned)tileBytes, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            return false;
        }
        pmtilesTileBufferSize = tileBytes;
    }

    return true;
}

/**
 * @brief Grow the inflated-tile scratch to hold a tile of a known size.
 *
 * @details The size is clamped to the scratch ceiling and to the largest free block. If the new buffer does not fit,
 *          the previous size is taken back.
 *
 * @param bytes Inflated size of the tile about to be read.
 */
void Maps::PmtilesSource::growPmtilesScratch(size_t bytes)
{
    if (pmtilesTileBuffer && pmtilesTileBufferSize >= bytes)
        return;

    const size_t previous = pmtilesTileBufferSize;
    size_t target = (bytes > PMTILES_TILE_BYTES) ? PMTILES_TILE_BYTES : bytes;
    heap_caps_free(pmtilesTileBuffer);
    pmtilesTileBuffer = nullptr;
    pmtilesTileBufferSize = 0;

    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    if (largest < target)
        target = largest;
    if (target > previous)
    {
        pmtilesTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(target, MALLOC_CAP_SPIRAM));
        if (pmtilesTileBuffer)
            pmtilesTileBufferSize = target;
    }

    if (!pmtilesTileBuffer)
    {
        pmtilesTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(previous, MALLOC_CAP_SPIRAM));
        if (pmtilesTileBuffer)
            pmtilesTileBufferSize = previous;
    }

    if (!pmtilesTileBuffer)
        ESP_LOGE(TAG, "no memory for the PMTiles tile buffer (%u B): psram free %u, psram largest %u",
                 (unsigned)bytes, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

/**
 * @brief Allocate the first arena block and, below 512 KB, take the second one ahead of time.
 *
 * @details Called with the tile already inflated, so it takes only what is left. A 512 KB block holds the densest tile
 *          measured; smaller ones reserve the second ahead, against fragmentation.
 *
 * @return True when the first block is ready.
 */
bool Maps::PmtilesSource::ensurePmtilesArena()
{
    if (!pmtilesArena)
    {
        if (!takePmtilesArenaBlock())
        {
            ESP_LOGE(TAG, "no memory for the feature arena (%u B block): psram free %u, psram largest %u, internal free %u, internal largest %u",
                     (unsigned)pmtilesArenaBlockBytes(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            return false;
        }
        // A 512 KB block holds the densest measured tile; the decoder asks for the next one.
        // S3: re-measure its per-tile peak before extending this to 128/256 KB blocks.
        if (pmtilesArenaSize < PMTILES_ARENA_EAGER_BELOW_BYTES && !reservePmtilesArenaBlock())
            ESP_LOGW(TAG, "no second arena block (%u B): psram free %u, psram largest %u",
                     (unsigned)pmtilesArenaBlockBytes(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }

    return true;
}

/**
 * @brief Add one more arena block without moving the decoder.
 *
 * @return True when the block was allocated; false when PSRAM has no room left.
 */
bool Maps::PmtilesSource::reservePmtilesArenaBlock()
{
    if (pmtilesBlockCount >= PMTILES_ARENA_BLOCK_COUNT)
        return false;

    const size_t blockBytes = pmtilesArenaBlockBytes();
    size_t bytes = blockBytes;
    uint8_t* block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
    if (!block)
    {
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        if (largest >= PMTILES_ARENA_MIN_BLOCK_BYTES && largest < blockBytes)
        {
            // A full block no longer fits, but the leftover hole still holds part
            // of the tile: a smaller last block decodes that part instead of
            // dropping every feature left in the pass.
            bytes = largest;
            block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
            if (!block)
            {
                bytes = PMTILES_ARENA_MIN_BLOCK_BYTES;
                block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
            }
        }
    }
    if (!block)
        return false;
    pmtilesBlocks[pmtilesBlockCount] = block;
    pmtilesBlockBytes[pmtilesBlockCount] = bytes;
    pmtilesBlockCount++;
    return true;
}

/**
 * @brief Take the next arena block, allocating it on first use.
 *
 * @return True when a block was taken; false when all blocks are already in use.
 */
bool Maps::PmtilesSource::takePmtilesArenaBlock()
{
    if (pmtilesBlockIndex >= PMTILES_ARENA_BLOCK_COUNT)
        return false;

    if (pmtilesBlockIndex >= pmtilesBlockCount && !reservePmtilesArenaBlock())
        return false;

    pmtilesArena = pmtilesBlocks[pmtilesBlockIndex];
    pmtilesArenaSize = pmtilesBlockBytes[pmtilesBlockIndex];
    pmtilesBlockIndex++;
    pmtilesArenaUsed = 0;
    return true;
}

/**
 * @brief Points the decoder back at the first arena block, once the features are forgotten.
 */
void Maps::PmtilesSource::resetFeatures()
{
    pmtilesBlockIndex = 0;
    pmtilesArena = nullptr;
    pmtilesArenaSize = 0;
    pmtilesArenaUsed = 0;
    if (pmtilesBlockCount > 0)
        takePmtilesArenaBlock();
}

/**
 * @brief Keep the 3D cells that stay in the grid after its origin moves and drop the rest.
 *
 * @details Payloads slide to the start of the arena in pool order, so a write never passes a read and no
 *          block is added.
 *
 * @param dx        Columns the grid origin moved.
 * @param dy        Rows the grid origin moved.
 * @param keepCells Cells to keep, as bits of the new grid.
 */
void Maps::PmtilesSource::shiftCells(int32_t dx, int32_t dy, uint32_t keepCells)
{
    const int16_t shiftX = (int16_t)(dx * mapTileSize);
    const int16_t shiftY = (int16_t)(dy * mapTileSize);
    resetFeatures();

    size_t kept = 0;
    for (size_t i = 0; i < maps.featurePool.size(); i++)
    {
        FeatureRef feat = maps.featurePool[i];
        const int32_t cellX = feat.tileOffsetX / mapTileSize - dx;
        const int32_t cellY = feat.tileOffsetY / mapTileSize - dy;
        if (cellX < 0 || cellY < 0 || cellX >= maps.tilesGrid || cellY >= maps.tilesGrid)
            continue;
        if ((keepCells & (1u << (cellY * maps.tilesGrid + cellX))) == 0)
            continue;

        bool fits = true;
        while (fits && pmtilesArenaUsed + feat.payloadSize > pmtilesArenaSize)
            fits = takePmtilesArenaBlock();
        if (!fits)
            continue;

        uint8_t* dest = pmtilesArena + pmtilesArenaUsed;
        memmove(dest, feat.ptr, feat.payloadSize);
        pmtilesArenaUsed += feat.payloadSize;
        feat.ptr = dest;
        feat.tileOffsetX = (int16_t)(feat.tileOffsetX - shiftX);
        feat.tileOffsetY = (int16_t)(feat.tileOffsetY - shiftY);
        maps.featurePool[kept] = feat;
        kept++;
    }
    maps.featurePool.resize(kept);

    // MVT emits no casing, so priority and kind rebuild each layer in its old order.
    maps.clearLayers();
    for (size_t i = 0; i < kept; i++)
    {
        const FeatureRef& feat = maps.featurePool[i];
        if (feat.geomType == VectorGeomType::Text)
            maps.layersText[feat.priority].push_back((uint16_t)i);
        else
            maps.layers[feat.priority].push_back((uint16_t)i);
    }
}

/**
 * @brief Frees the PMTiles working buffers of a closed pass, or of a route search.
 *
 * @param keepCells Keeps the arena blocks and their cursor, which the 3D cells of the next frame still point
 *                  into; without it the feature lists of the pass go too.
 */
void Maps::PmtilesSource::releaseMemory(bool keepCells)
{
    // Blocks are only taken as the pass needs them, so the peak is the last one.
    if (pmtilesBlockCount > 0 && pmtilesBlockIndex > 0)
    {
        size_t used = pmtilesArenaUsed;
        size_t total = 0;
        for (uint8_t block = 0; block < pmtilesBlockCount; block++)
        {
            total += pmtilesBlockBytes[block];
            if (block + 1 < pmtilesBlockIndex)
                used += pmtilesBlockBytes[block];
        }
        ESP_LOGI(TAG, "arena peak %u of %u B in %u blocks", (unsigned)used,
                 (unsigned)total, (unsigned)pmtilesBlockCount);
    }

    if (!keepCells)
    {
        for (uint8_t block = 0; block < PMTILES_ARENA_BLOCK_COUNT; block++)
        {
            if (pmtilesBlocks[block])
                heap_caps_free(pmtilesBlocks[block]);
            pmtilesBlocks[block] = nullptr;
            pmtilesBlockBytes[block] = 0;
        }
        pmtilesBlockCount = 0;
        pmtilesBlockIndex = 0;
        pmtilesArena = nullptr;
        pmtilesArenaSize = 0;
        pmtilesArenaUsed = 0;
    }

    // First the reader: it may still be inflating into the tile buffer.
    PmtilesReader::releaseBuffers();

    if (pmtilesTileBuffer)
        heap_caps_free(pmtilesTileBuffer);
    pmtilesTileBuffer = nullptr;
    pmtilesTileBufferSize = 0;

    if (!keepCells)
        maps.clearFeatures();
}

/**
 * @brief Writes how much of the arena is taken, after the engine failed to allocate.
 */
void Maps::PmtilesSource::logMemory()
{
    ESP_LOGE(TAG, "arena %u of %u B in %u blocks", (unsigned)pmtilesArenaUsed, (unsigned)pmtilesArenaSize,
             (unsigned)pmtilesBlockCount);
}

/**
 * @brief Decode one MVT tile into the feature pool, in the payload shape of the custom vector map.
 *
 * @details Each layer is walked twice, because its keys and values come after its features. A polygon keeps its rings
 *          in one feature; each part of a line is a feature of its own.
 *
 * @param data     Inflated tile.
 * @param dataSize Inflated size.
 * @param screenX  Tile origin on the sprite, horizontal.
 * @param screenY  Tile origin on the sprite, vertical.
 * @param zoom     Zoom level.
 * @param clipW    Unused: a MVT tile is cut at its own edge.
 * @param clipH    Unused: a MVT tile is cut at its own edge.
 */
void Maps::PmtilesSource::decodeTile(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY,
                                     uint8_t zoom, int16_t clipW, int16_t clipH)
{
    (void)clipW;
    (void)clipH;
    if (!data || dataSize == 0 || !ensurePmtilesBuffers())
    {
        PmtilesReader::startInflateAhead(pmtilesTileBuffer, pmtilesTileBufferSize);
        return;
    }

    if (pmtilesPoints.empty())
    {
        pmtilesPoints.resize(PMTILES_MAX_POINTS);
        pmtilesRingEnds.reserve(PMTILES_MAX_POINTS / 4);
    }

    bool arenaExhausted = false;
    uint16_t featuresAdded = 0;
    uint16_t styleDropped = 0;
    uint16_t geomDropped = 0;
    uint16_t poolDropped = 0;
    uint16_t truncatedCount = 0;

    const uint8_t* tileEnd = data + dataSize;
    const uint8_t* fieldCursor = data;
    while (fieldCursor < tileEnd)
    {
        uint64_t key = 0;
        if (!readVarint(fieldCursor, tileEnd, key))
            break;
        const uint32_t field = (uint32_t)(key >> 3);
        const uint32_t wire = (uint32_t)(key & 0x07);
        if (wire == 2)
        {
            uint64_t length = 0;
            if (!readVarint(fieldCursor, tileEnd, length) || length > (uint64_t)(tileEnd - fieldCursor))
                break;
            if (field == 3)
            {
                const uint8_t* layer = fieldCursor;
                const size_t layerLength = (size_t)length;

                const char* layerName = nullptr;
                size_t layerNameLength = 0;
                const uint8_t** keySlices = pmtilesKeySlices;
                size_t* keyLengths = pmtilesKeyLengths;
                uint16_t keyCount = 0;
                const uint8_t** valueSlices = pmtilesValueSlices;
                size_t* valueLengths = pmtilesValueLengths;
                uint16_t valueCount = 0;
                uint32_t extent = 4096;

                const uint8_t* scan = layer;
                const uint8_t* scanEnd = layer + layerLength;
                while (scan < scanEnd)
                {
                    uint64_t layerKey = 0;
                    if (!readVarint(scan, scanEnd, layerKey))
                        break;
                    const uint32_t layerField = (uint32_t)(layerKey >> 3);
                    const uint32_t layerWire = (uint32_t)(layerKey & 0x07);
                    if (layerWire == 2)
                    {
                        uint64_t length2 = 0;
                        if (!readVarint(scan, scanEnd, length2) || length2 > (uint64_t)(scanEnd - scan))
                            break;
                        if (layerField == 1)
                        {
                            layerName = reinterpret_cast<const char*>(scan);
                            layerNameLength = (size_t)length2;
                        }
                        else if (layerField == 3 && keyCount < 128)
                        {
                            keySlices[keyCount] = scan;
                            keyLengths[keyCount] = (size_t)length2;
                            keyCount++;
                        }
                        else if (layerField == 4 && valueCount < 512)
                        {
                            valueSlices[valueCount] = scan;
                            valueLengths[valueCount] = (size_t)length2;
                            valueCount++;
                        }
                        scan += length2;
                    }
                    else if (layerWire == 0)
                    {
                        uint64_t scalar = 0;
                        if (!readVarint(scan, scanEnd, scalar))
                            break;
                        if (layerField == 5 && scalar > 0)
                            extent = (uint32_t)scalar;
                    }
                    else if (layerWire == 1)
                        scan += 8;
                    else if (layerWire == 5)
                        scan += 4;
                    else
                        break;
                }

                PmtilesStyleRule defaultRule = {};
                bool layerHasText = false;
                const bool layerKnown = (layerName != nullptr) &&
                                        layerHasRules(layerName, layerNameLength, defaultRule, layerHasText);
                if (layerKnown)
                {
                    memset(pmtilesValueRule, PMTILES_RULE_UNSET, sizeof(pmtilesValueRule));
                    for (uint16_t i = 0; i < keyCount; i++)
                        pmtilesKeyUses[i] = classifyKey(reinterpret_cast<const char*>(keySlices[i]), keyLengths[i], layerHasText);
                }
                // The basemap encodes every layer at extent 4096, where scaling a
                // coordinate to the tile is the identity and the division costs a
                // __divdi3 per point.
                const bool nativeExtent = (extent == 4096);

                const uint8_t* featureCursor = layer;
                while (layerKnown && featureCursor < scanEnd)
                {
                    uint64_t layerKey = 0;
                    if (!readVarint(featureCursor, scanEnd, layerKey))
                        break;
                    const uint32_t layerField = (uint32_t)(layerKey >> 3);
                    const uint32_t layerWire = (uint32_t)(layerKey & 0x07);
                    if (layerWire == 2)
                    {
                        uint64_t length2 = 0;
                        if (!readVarint(featureCursor, scanEnd, length2) || length2 > (uint64_t)(scanEnd - featureCursor))
                            break;
                        if (layerField == 2)
                        {
                            const uint8_t* feature = featureCursor;
                            const uint8_t* featureEnd = featureCursor + length2;
                            uint32_t geomType = 0;
                            const uint8_t* tags = nullptr;
                            size_t tagsLength = 0;
                            const uint8_t* geometry = nullptr;
                            size_t geometryLength = 0;

                            const uint8_t* walk = feature;
                            while (walk < featureEnd)
                            {
                                uint64_t featureKey = 0;
                                if (!readVarint(walk, featureEnd, featureKey))
                                    break;
                                const uint32_t featureField = (uint32_t)(featureKey >> 3);
                                const uint32_t featureWire = (uint32_t)(featureKey & 0x07);
                                if (featureWire == 2)
                                {
                                    uint64_t length3 = 0;
                                    if (!readVarint(walk, featureEnd, length3) || length3 > (uint64_t)(featureEnd - walk))
                                        break;
                                    if (featureField == 2)
                                    {
                                        tags = walk;
                                        tagsLength = (size_t)length3;
                                    }
                                    else if (featureField == 4)
                                    {
                                        geometry = walk;
                                        geometryLength = (size_t)length3;
                                    }
                                    walk += length3;
                                }
                                else if (featureWire == 0)
                                {
                                    uint64_t scalar = 0;
                                    if (!readVarint(walk, featureEnd, scalar))
                                        break;
                                    if (featureField == 3)
                                        geomType = (uint32_t)scalar;
                                }
                                else if (featureWire == 1)
                                    walk += 8;
                                else if (featureWire == 5)
                                    walk += 4;
                                else
                                    break;
                            }

                            PmtilesStyleRule rule = defaultRule;
                            const char* textPointer = nullptr;
                            size_t textLength = 0;
                            uint8_t textMinZoom = 0xFF;
                            bool hidden = false;

                            if (tags != nullptr && tagsLength > 0)
                            {
                                const uint8_t* tagCursor = tags;
                                const uint8_t* tagEnd = tags + tagsLength;
                                while (tagCursor < tagEnd)
                                {
                                    uint32_t keyIndex = 0;
                                    uint32_t valueIndex = 0;
                                    if (!readShortVarint(tagCursor, tagEnd, keyIndex) ||
                                        !readShortVarint(tagCursor, tagEnd, valueIndex))
                                        break;
                                    if (keyIndex >= keyCount || valueIndex >= valueCount)
                                        continue;
                                    const PmtilesKeyUse keyUse = pmtilesKeyUses[keyIndex];
                                    if (keyUse == PmtilesKeyUse::None)
                                        continue;
                                    if (keyUse == PmtilesKeyUse::Class && pmtilesValueRule[valueIndex] != PMTILES_RULE_UNSET)
                                    {
                                        if (pmtilesValueRule[valueIndex] != PMTILES_RULE_NONE)
                                            rule = PMTILES_STYLE[pmtilesValueRule[valueIndex]];
                                        continue;
                                    }

                                    const uint8_t* value = valueSlices[valueIndex];
                                    const uint8_t* valueEnd = value + valueLengths[valueIndex];

                                    const uint8_t* stringCursor = value;
                                    uint64_t valueKey = 0;
                                    if (!readVarint(stringCursor, valueEnd, valueKey))
                                        continue;
                                    const uint32_t valueField = (uint32_t)(valueKey >> 3);
                                    const uint32_t valueWire = (uint32_t)(valueKey & 0x07);
                                    // `min_zoom` is the zoom at which the basemap's own cartography
                                    // starts to label the place: an integer, not a string, so it has to
                                    // be read before the string-only path below drops it. It lets a
                                    // capital show at z6 without labelling every village, and it never
                                    // pulls a label later than the class rule does.
                                    if (keyUse == PmtilesKeyUse::MinZoom)
                                    {
                                        if (valueWire != 0 || valueField < 4 || valueField > 6)
                                            continue;
                                        uint64_t placeMinZoom = 0;
                                        // The basemap packs it as sint_value, so it arrives zigzagged.
                                        if (readVarint(stringCursor, valueEnd, placeMinZoom))
                                        {
                                            if (valueField == 6)
                                                placeMinZoom = (placeMinZoom >> 1) ^ (uint64_t)(-(int64_t)(placeMinZoom & 1));
                                            if (placeMinZoom < 32)
                                                textMinZoom = (uint8_t)placeMinZoom;
                                        }
                                        continue;
                                    }
                                    if (valueField != 1 || valueWire != 2)
                                        continue;
                                    uint64_t stringLength = 0;
                                    if (!readVarint(stringCursor, valueEnd, stringLength))
                                        continue;
                                    if (stringLength > (uint64_t)(valueEnd - stringCursor))
                                        continue;

                                    if (keyUse == PmtilesKeyUse::Detail)
                                    {
                                        hidden = isHiddenDetail(reinterpret_cast<const char*>(stringCursor), (size_t)stringLength);
                                        continue;
                                    }
                                    if (keyUse == PmtilesKeyUse::Name)
                                    {
                                        textPointer = reinterpret_cast<const char*>(stringCursor);
                                        textLength = (size_t)stringLength;
                                        continue;
                                    }

                                    const int16_t found = findStyleIndex(layerName, layerNameLength,
                                                                        reinterpret_cast<const char*>(stringCursor),
                                                                        (size_t)stringLength);
                                    pmtilesValueRule[valueIndex] = (found < 0) ? PMTILES_RULE_NONE : (uint8_t)found;
                                    if (found >= 0)
                                        rule = PMTILES_STYLE[found];
                                }
                            }

                            uint8_t effectiveMinZoom = rule.minZoom;
                            if (rule.kind == PmtilesKind::Text && textMinZoom < effectiveMinZoom)
                                effectiveMinZoom = textMinZoom;
                            if (hidden || rule.layer == nullptr || zoom < effectiveMinZoom || rule.kind == PmtilesKind::None)
                            {
                                styleDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            if (rule.kind == PmtilesKind::Text)
                            {
                                if (textPointer == nullptr || textLength == 0 || geometry == nullptr)
                                {
                                    geomDropped++;
                                    featureCursor += length2;
                                    continue;
                                }
                                int32_t cursorX = 0;
                                int32_t cursorY = 0;
                                const uint8_t* geom = geometry;
                                const uint8_t* geomEnd = geometry + geometryLength;
                                uint64_t command = 0;
                                if (!readVarint(geom, geomEnd, command))
                                {
                                    featureCursor += length2;
                                    continue;
                                }
                                uint64_t deltaX = 0;
                                uint64_t deltaY = 0;
                                if (!readVarint(geom, geomEnd, deltaX) || !readVarint(geom, geomEnd, deltaY))
                                {
                                    featureCursor += length2;
                                    continue;
                                }
                                cursorX += decodeZigZag((int32_t)deltaX);
                                cursorY += decodeZigZag((int32_t)deltaY);

                                size_t textSize = textLength;
                                if (textSize > 127)
                                    textSize = 127;
                                const size_t payloadSize = 5 + textSize;
                                if (pmtilesArenaUsed + payloadSize > pmtilesArenaSize && !takePmtilesArenaBlock())
                                {
                                    arenaExhausted = true;
                                    featureCursor += length2;
                                    continue;
                                }
                                uint8_t* payload = pmtilesArena + pmtilesArenaUsed;
                                pmtilesArenaUsed += payloadSize;

                                const int16_t px = (int16_t)(nativeExtent ? cursorX : (int32_t)((int64_t)cursorX * 4096 / (int64_t)extent));
                                const int16_t py = (int16_t)(nativeExtent ? cursorY : (int32_t)((int64_t)cursorY * 4096 / (int64_t)extent));
                                memcpy(payload, &px, 2);
                                memcpy(payload + 2, &py, 2);
                                payload[4] = (uint8_t)textSize;
                                memcpy(payload + 5, textPointer, textSize);

                                if (maps.featurePool.size() < MAX_FEATURE_POOL_SIZE)
                                {
                                    const uint16_t poolIndex = (uint16_t)maps.featurePool.size();
                                    maps.featurePool.push_back({payload, VectorGeomType::Text, (uint16_t)payloadSize, 1,
                                                                screenX, screenY, rule.color, rule.width, false,
                                                                0, 0, 0, 0, rule.priority});
                                    maps.layersText[rule.priority].push_back(poolIndex);
                                    featuresAdded++;
                                }
                                else
                                    poolDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            if (geometry == nullptr || geometryLength == 0)
                            {
                                geomDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            const VectorGeomType vectorType = (geomType == 3) ? VectorGeomType::Polygon : VectorGeomType::LineString;
                            const bool isPolygon = (vectorType == VectorGeomType::Polygon);
                            bool emittedAny = false;
                            PmtilesPath path;

                            pmtilesRingEnds.clear();

                            // Writes one feature from a slice of the decoded points.
                            // A polygon comes with its ring table; a line comes with none
                            // and is emitted part by part, since the payload is delta
                            // encoded from the start of the slice.
                            auto emitSlice = [&](uint16_t sliceStart, uint16_t sliceCount,
                                                 uint16_t ringCount) -> bool
                            {
                                // Worst case per point is a pair of zigzag varints and the
                                // ring table closes the payload. Asking for that room up
                                // front is what keeps a feature from being written half way;
                                // when the block has no room left, the next one takes it.
                                const size_t payloadNeed = (size_t)sliceCount * 11 + 4 + (size_t)ringCount * 2;
                                if (pmtilesArenaUsed + payloadNeed > pmtilesArenaSize)
                                    takePmtilesArenaBlock();

                                uint8_t* payload = pmtilesArena + pmtilesArenaUsed;
                                uint8_t* payloadEnd = pmtilesArena + pmtilesArenaSize;
                                uint8_t* write = payload;
                                uint8_t box[4] = {};
                                bool writeOk = writePmtilesPoints(write, payloadEnd, sliceStart, sliceCount, box);

                                if (writeOk && ringCount > 0)
                                {
                                    if (write + 2 + (size_t)ringCount * 2 > payloadEnd)
                                        writeOk = false;
                                    if (writeOk)
                                    {
                                        write[0] = (uint8_t)(ringCount & 0xFF);
                                        write[1] = (uint8_t)(ringCount >> 8);
                                        write += 2;
                                        for (uint16_t r = 0; r < ringCount; r++)
                                        {
                                            write[0] = (uint8_t)(pmtilesRingEnds[r] & 0xFF);
                                            write[1] = (uint8_t)(pmtilesRingEnds[r] >> 8);
                                            write += 2;
                                        }
                                    }
                                }

                                if (!writeOk)
                                    return false;

                                const uint16_t payloadSize = (uint16_t)(write - payload);
                                pmtilesArenaUsed += payloadSize;

                                if (maps.featurePool.size() < MAX_FEATURE_POOL_SIZE)
                                {
                                    const uint16_t poolIndex = (uint16_t)maps.featurePool.size();
                                    maps.featurePool.push_back({payload, vectorType, payloadSize, sliceCount,
                                                                screenX, screenY, rule.color, rule.width, false,
                                                                box[0], box[1], box[2], box[3],
                                                                rule.priority});
                                    maps.layers[rule.priority].push_back(poolIndex);
                                    featuresAdded++;
                                }
                                else
                                    poolDropped++;
                                return true;
                            };

                            // A buildings tile arrives as one multipolygon of a thousand
                            // rings, so the budget closes a slice instead of ending the
                            // feature: every ring past the cap used to be dropped.
                            auto flushSlice = [&]() -> bool
                            {
                                const uint16_t sliceCount = (uint16_t)path.pointCount;
                                if (sliceCount < 3)
                                    return true;
                                if (pmtilesRingEnds.empty() || pmtilesRingEnds.back() != sliceCount)
                                    pmtilesRingEnds.push_back(sliceCount);
                                if (!emitSlice(0, sliceCount, (uint16_t)pmtilesRingEnds.size()))
                                    return false;
                                emittedAny = true;
                                return true;
                            };

                            // MVT winds exterior rings clockwise, which is a positive
                            // area with y down; holes wind the other way.
                            auto ringIsExterior = [&](uint16_t firstPoint) -> bool
                            {
                                const uint16_t ringEnd = (uint16_t)path.pointCount;
                                int64_t twiceArea = 0;
                                for (uint16_t i = firstPoint; i < ringEnd; i++)
                                {
                                    const uint16_t next = (i + 1 == ringEnd) ? firstPoint : (uint16_t)(i + 1);
                                    twiceArea += (int64_t)pmtilesPoints[i].x * pmtilesPoints[next].y -
                                                 (int64_t)pmtilesPoints[next].x * pmtilesPoints[i].y;
                                }
                                return twiceArea > 0;
                            };

                            // Sends the rings before this one and keeps it as the start
                            // of the next slice, so a hole never leaves its exterior.
                            auto splitBeforeRing = [&](uint16_t firstPoint) -> bool
                            {
                                uint16_t ringCount = 0;
                                while (ringCount < (uint16_t)pmtilesRingEnds.size() && pmtilesRingEnds[ringCount] <= firstPoint)
                                    ringCount++;
                                if (ringCount == 0)
                                    return true;
                                if (!emitSlice(0, firstPoint, ringCount))
                                    return false;
                                emittedAny = true;
                                const uint16_t moved = (uint16_t)(path.pointCount - firstPoint);
                                for (uint16_t i = 0; i < moved; i++)
                                    pmtilesPoints[i] = pmtilesPoints[firstPoint + i];
                                path.pointCount = moved;
                                pmtilesRingEnds.assign(1, moved);
                                return true;
                            };

                            uint16_t ringStart = 0;
                            const uint8_t* geom = geometry;
                            const uint8_t* geomEnd = geometry + geometryLength;
                            bool geometryOk = true;
                            bool sliceOk = true;
                            while (geom < geomEnd)
                            {
                                uint64_t command = 0;
                                if (!readVarint(geom, geomEnd, command))
                                {
                                    geometryOk = false;
                                    break;
                                }
                                const uint32_t commandId = (uint32_t)(command & 0x07);
                                const uint32_t commandCount = (uint32_t)(command >> 3);
                                if (commandId == 7)
                                {
                                    if (isPolygon && path.pointCount > 0 &&
                                        (pmtilesRingEnds.empty() || pmtilesRingEnds.back() != (uint16_t)path.pointCount))
                                        pmtilesRingEnds.push_back((uint16_t)path.pointCount);
                                    if (isPolygon && ringStart >= PMTILES_MAX_POINTS / 2 && ringIsExterior(ringStart))
                                    {
                                        sliceOk = splitBeforeRing(ringStart);
                                        if (!sliceOk)
                                            break;
                                        ringStart = 0;
                                    }
                                    else
                                        ringStart = (uint16_t)path.pointCount;
                                    continue;
                                }
                                if (commandId != 1 && commandId != 2)
                                {
                                    geometryOk = false;
                                    break;
                                }
                                // A second MoveTo opens the next part of a multi-part
                                // line: the border arrives split into parts, so each one
                                // is recorded and decoded as its own feature. Ending the
                                // feature here kept only the first part, which at z6 and
                                // z7 is a handful of pixels of a border that is 12 parts.
                                if (commandId == 1 && !isPolygon && path.pointCount > 0)
                                    pmtilesRingEnds.push_back((uint16_t)path.pointCount);
                                if (!readPmtilesPoints(geom, geomEnd, commandCount, extent, path))
                                {
                                    geometryOk = false;
                                    break;
                                }
                            }

                            if (!geometryOk)
                            {
                                geomDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            if (isPolygon)
                            {
                                sliceOk = flushSlice();
                                if (!sliceOk)
                                {
                                    arenaExhausted = true;
                                    featureCursor += length2;
                                    continue;
                                }
                                if (path.truncated)
                                    truncatedCount++;
                                if (!emittedAny)
                                    geomDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            const uint16_t coordCount = (uint16_t)path.pointCount;
                            if (coordCount < 2)
                            {
                                geomDropped++;
                                featureCursor += length2;
                                continue;
                            }
                            if (path.truncated)
                                truncatedCount++;
                            if (pmtilesRingEnds.empty() || pmtilesRingEnds.back() != coordCount)
                                pmtilesRingEnds.push_back(coordCount);

                            // One feature per part: a border that arrives split into
                            // twelve parts is a line drawn in twelve strokes, not the
                            // first of them and nothing else.
                            uint16_t sliceStart = 0;
                            for (uint16_t r = 0; r < (uint16_t)pmtilesRingEnds.size() && sliceOk; r++)
                            {
                                const uint16_t sliceEnd = pmtilesRingEnds[r];
                                const uint16_t sliceCount = (uint16_t)(sliceEnd - sliceStart);
                                if (sliceCount >= 2)
                                    sliceOk = emitSlice(sliceStart, sliceCount, 0);
                                sliceStart = sliceEnd;
                            }
                            if (!sliceOk)
                            {
                                arenaExhausted = true;
                                featureCursor += length2;
                                continue;
                            }
                        }
                        featureCursor += length2;
                    }
                    else if (layerWire == 0)
                    {
                        uint64_t scalar = 0;
                        if (!readVarint(featureCursor, scanEnd, scalar))
                            break;
                    }
                    else if (layerWire == 1)
                        featureCursor += 8;
                    else if (layerWire == 5)
                        featureCursor += 4;
                    else
                        break;
                }
            }
            fieldCursor += length;
        }
        else if (wire == 0)
        {
            uint64_t scalar = 0;
            if (!readVarint(fieldCursor, tileEnd, scalar))
                break;
        }
        else if (wire == 1)
            fieldCursor += 8;
        else if (wire == 5)
            fieldCursor += 4;
        else
            break;
    }

    if (arenaExhausted)
        ESP_LOGW(TAG, "feature arena exhausted (%u of %u B used), features dropped",
                 (unsigned)pmtilesArenaUsed, (unsigned)pmtilesArenaSize);

    // A tile that draws nothing, loses features or truncates a ring explains a
    // hole in the viewport, so it is worth one line per offending tile.
    if (featuresAdded == 0 || truncatedCount > 0 || poolDropped > 0)
        ESP_LOGW(TAG, "z%u tile at %d,%d: %u features | dropped style %u geom %u pool %u | truncated %u",
                 (unsigned)zoom, screenX, screenY, featuresAdded, styleDropped, geomDropped,
                 poolDropped, truncatedCount);

    // The arena holds all the paint needs, so the tile buffer takes the next tile.
    PmtilesReader::startInflateAhead(pmtilesTileBuffer, pmtilesTileBufferSize);
}
