/**
 * @file mvtTile.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  MVT (PMTiles) decoder that feeds the existing vector render pipeline
 * @version 0.3.3
 * @date 2026-11
 */

#include "maps.hpp"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "pmtilesReader.hpp"
#include "vectMapReader.hpp"
#include "varint.hpp"
#include "PsramAllocator.hpp"

static const char* TAG = "MVTTILE";

/// Vertices kept for a single layer feature. Matches Maps::MAX_POLYGON_POINTS,
/// which is private: a longer ring would be refused by the renderer.
static constexpr uint16_t MVT_MAX_POINTS = 8192;
/// Inflated tile scratch: the densest measured z15 tile is 566 KB.
#if defined(CONFIG_IDF_TARGET_ESP32P4)
static constexpr size_t MVT_TILE_BYTES = 1024 * 1024;
#else
static constexpr size_t MVT_TILE_BYTES = 768 * 1024;
#endif

/**
 * @brief Arena block size for the PSRAM the board actually has.
 *
 * @details On 8 MB a 3D pass leaves holes of about 200 KB, and a block freed last
 *          pass reports 12 B less than it was asked for, so the block is 128 KB: it
 *          fits with room to spare and the hole re-forms. Sizes follow installed
 *          PSRAM, not the target: 512 KB on 32 MB, 256 KB on 16 MB.
 *
 * @return Bytes per arena block.
 */
static size_t mvtArenaBlockBytes()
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
static constexpr size_t MVT_TILE_FLOOR_BYTES = 192 * 1024;

/// Smallest block accepted when PSRAM keeps no room for a full one. A densest 3D
/// tile needs about 230 KB, so a 100 KB leftover still decodes most of it.
static constexpr size_t MVT_ARENA_MIN_BLOCK_BYTES = 32 * 1024;

/// Blocks below this size keep the eager second-block reserve.
static constexpr size_t MVT_ARENA_EAGER_BELOW_BYTES = 512 * 1024;

/// Compressed tile room kept for the whole pass. A z10 tile reached 197 KB, and the
/// buffer has to exist before the arena takes the heap, or the low zooms lose tiles.
static constexpr size_t MVT_COMPRESSED_BYTES = 256 * 1024;

/// Highest zoom that takes the fixed compressed buffer. From z13 up the tiles are
/// small and the buffer grows to the tile, which leaves the arena more room.
static constexpr uint8_t MVT_COMPRESSED_RESERVE_MAX_ZOOM = 12;

/**
 * @brief Pick the first inflated-tile scratch size from the PSRAM of the module.
 *
 * @details Without PSRAM to spare the scratch starts at the floor and grows to the tile, so the
 *          arena is not left with the remains. With it, both buffers come out of the largest free
 *          block, and the ceiling stays only while the block still holds the arena afterwards.
 *
 * @return Bytes to request for the inflated tile scratch.
 */
static size_t mvtInitialTileBytes()
{
    if (!hasSparePsram() ||
        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < MVT_TILE_BYTES + mvtArenaBlockBytes())
        return MVT_TILE_FLOOR_BYTES;
    return MVT_TILE_BYTES;
}

/// A drawable kind derived from a style rule. None marks a class the firmware knows
/// about on purpose only to keep it off the map.
enum class MvtKind : uint8_t
{
    Fill,
    Line,
    Text,
    None
};

/// One row of the compiled style table: layer and optional class to a drawable.
struct MvtStyleRule
{
    const char* layer;
    const char* cls;
    uint16_t color;
    uint8_t width;
    uint8_t priority;
    uint8_t minZoom;
    MvtKind kind;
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
static const MvtStyleRule MVT_STYLE[] =
{
    {"earth",      "cliff",          rgb565(153, 153, 153),   2,  2, 11, MvtKind::Line},
    {"earth",      "earth",          rgb565(242, 239, 233),   0,  0,  0, MvtKind::Fill},
    {"earth",      nullptr,          rgb565(242, 239, 233),   0,  0,  0, MvtKind::Fill},
    {"landcover",  "farmland",       rgb565(238, 240, 214),   0,  2,  9, MvtKind::Fill},
    {"landcover",  "forest",         rgb565(173, 209, 158),   0,  2,  8, MvtKind::Fill},
    {"landcover",  "glacier",        rgb565(222, 237, 237),   0,  2, 10, MvtKind::Fill},
    {"landcover",  "grassland",      rgb565(206, 236, 177),   0,  5,  9, MvtKind::Fill},
    {"landcover",  "sand",           rgb565(245, 233, 199),   0,  2, 12, MvtKind::Fill},
    {"landcover",  "scrub",          rgb565(201, 215, 172),   0,  2, 10, MvtKind::Fill},
    {"landcover",  "urban_area",     rgb565(225, 224, 224),   0,  1,  8, MvtKind::Fill},
    {"landcover",  "wood",           rgb565(173, 209, 158),   0,  2,  8, MvtKind::Fill},
    {"landcover",  nullptr,          rgb565(242, 239, 233),   0,  0,  8, MvtKind::Fill},
    {"landuse",    "aerodrome",      rgb565(231, 230, 222),   0,  1, 10, MvtKind::Fill},
    {"landuse",    "allotments",     rgb565(202, 226, 193),   0,  2, 10, MvtKind::Fill},
    {"landuse",    "bare_rock",      rgb565(238, 230, 221),   0,  6,  8, MvtKind::Fill},
    {"landuse",    "cemetery",       rgb565(170, 203, 175),   0,  3, 11, MvtKind::Fill},
    {"landuse",    "dam",            rgb565(173, 173, 173),   0,  6, 12, MvtKind::Fill},
    {"landuse",    "farmland",       rgb565(238, 240, 214),   0,  2,  9, MvtKind::Fill},
    {"landuse",    "forest",         rgb565(173, 209, 158),   0,  2,  8, MvtKind::Fill},
    {"landuse",    "grass",          rgb565(206, 236, 177),   0,  5,  9, MvtKind::Fill},
    {"landuse",    "grassland",      rgb565(206, 236, 177),   0,  5,  9, MvtKind::Fill},
    {"landuse",    "industrial",     rgb565(235, 219, 232),   0,  1, 10, MvtKind::Fill},
    {"landuse",    "meadow",         rgb565(206, 236, 177),   0,  5, 10, MvtKind::Fill},
    {"landuse",    "military",       rgb565(245, 191, 191),   0,  2, 10, MvtKind::Fill},
    {"landuse",    "nature_reserve", rgb565(242, 239, 233),   0,  1, 12, MvtKind::Fill},
    {"landuse",    "other",          rgb565(242, 239, 233),   0,  1, 10, MvtKind::Fill},
    {"landuse",    "park",           rgb565(199, 250, 203),   0,  4, 12, MvtKind::Fill},
    {"landuse",    "pitch",          rgb565(169, 224, 203),   0,  5, 13, MvtKind::Fill},
    {"landuse",    "playground",     rgb565(214, 255, 218),   0,  4, 12, MvtKind::Fill},
    {"landuse",    "residential",    rgb565(225, 224, 224),   0,  1,  8, MvtKind::Fill},
    {"landuse",    "runway",         rgb565(178, 181, 209),   0,  6, 12, MvtKind::Fill},
    {"landuse",    "school",         rgb565(255, 255, 229),   0,  4, 13, MvtKind::Fill},
    {"landuse",    "scrub",          rgb565(201, 215, 172),   0,  2, 10, MvtKind::Fill},
    {"landuse",    "wetland",        rgb565(172, 210, 191),   0,  4, 11, MvtKind::Fill},
    {"landuse",    "wood",           rgb565(173, 209, 158),   0,  2,  8, MvtKind::Fill},
    {"landuse",    "zoo",            rgb565(214, 255, 218),   0,  4, 10, MvtKind::Fill},
    {"landuse",    nullptr,          rgb565(242, 239, 233),   0,  1, 10, MvtKind::Fill},
    {"water",      "basin",          rgb565(170, 211, 223),   0,  7, 11, MvtKind::Fill},
    {"water",      "canal",          rgb565(170, 211, 223),   2,  7, 10, MvtKind::Line},
    {"water",      "lake",           rgb565(170, 211, 223),   0,  7,  6, MvtKind::Fill},
    {"water",      "ocean",          rgb565(170, 211, 223),   0,  7,  6, MvtKind::Fill},
    {"water",      "river",          rgb565(170, 211, 223),   2,  7,  8, MvtKind::Line},
    {"water",      "stream",         rgb565(170, 211, 223),   2,  7, 13, MvtKind::Line},
    {"water",      "swimming_pool",  rgb565(170, 211, 223),   0,  7, 14, MvtKind::Fill},
    {"water",      "water",          rgb565(170, 211, 223),   0,  7,  8, MvtKind::Fill},
    {"water",      nullptr,          rgb565(170, 211, 223),   0,  7,  6, MvtKind::Fill},
    {"buildings",  "building",       rgb565(217, 208, 201),   0,  7, 13, MvtKind::Fill},
    {"buildings",  "building_part",  rgb565(217, 208, 201),   0,  7, 14, MvtKind::Fill},
    {"buildings",  nullptr,          rgb565(217, 208, 201),   0,  7, 13, MvtKind::Fill},
    {"boundaries", "country",        rgb565(141, 97, 139),    3,  3,  6, MvtKind::Line},
    {"boundaries", "county",         rgb565(141, 97, 139),    2,  3,  9, MvtKind::Line},
    {"boundaries", "locality",       rgb565(141, 97, 139),    2,  3, 13, MvtKind::Line},
    {"boundaries", "region",         rgb565(141, 97, 139),    2,  3,  6, MvtKind::Line},
    {"boundaries", nullptr,          rgb565(141, 97, 139),    2,  3,  6, MvtKind::Line},
    {"roads",      "aeroway",        rgb565(178, 181, 209),   2,  6, 12, MvtKind::Line},
    {"roads",      "ferry",          rgb565(0, 0, 0),         0,  0,  0, MvtKind::None},
    {"roads",      "highway",        rgb565(232, 146, 162),   8, 14,  6, MvtKind::Fill},
    {"roads",      "major_road",     rgb565(252, 214, 164),   7, 13,  7, MvtKind::Fill},
    {"roads",      "minor_road",     rgb565(255, 255, 255),   4, 12, 12, MvtKind::Fill},
    {"roads",      "path",           rgb565(248, 133, 118),   2,  8, 14, MvtKind::Fill},
    {"roads",      "rail",           rgb565(136, 136, 136),   2, 15, 10, MvtKind::Fill},
    {"roads",      nullptr,          rgb565(255, 255, 255),   4, 12, 12, MvtKind::Line},
    {"places",     "locality",       rgb565(85, 85, 85),      0, 12,  8, MvtKind::Text},
    {"places",     "macrohood",      rgb565(102, 102, 102),   0, 12, 12, MvtKind::Text},
    {"places",     "neighbourhood",  rgb565(102, 102, 102),   0, 12, 13, MvtKind::Text},
};

/// Geometry scratch reused across features of the same pass. Kept in PSRAM: at
/// the renderer's point ceiling it is 64 KB, too much internal SRAM on the S3.
static std::vector<int32_t, PsramAllocator<int32_t>> mvtPointsX;
static std::vector<int32_t, PsramAllocator<int32_t>> mvtPointsY;
static std::vector<uint16_t, PsramAllocator<uint16_t>> mvtRingEnds;

/// Layer dictionaries. Static because a tile with hundreds of values does not
/// fit on the render task stack next to the decode call.
static const uint8_t* mvtKeySlices[128];
static size_t mvtKeyLengths[128];
static const uint8_t* mvtValueSlices[512];
static size_t mvtValueLengths[512];

/// Rule resolved for each value of the current layer, so a class shared by every
/// feature is looked up once. 0xFF marks a value not seen yet.
static constexpr uint8_t MVT_RULE_UNSET = 0xFF;
static constexpr uint8_t MVT_RULE_NONE = 0xFE;
static uint8_t mvtValueRule[512];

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
 * @brief Find the index of the style rule that applies to a layer and class.
 *
 * @details Returns the index so the caller can memoize it per value: the same class
 *          arrives in every feature of the layer and used to walk the table again.
 *
 * @param layer     Layer name of the MVT feature.
 * @param layerLen  Length of the layer name.
 * @param cls       Class or kind value, may be nullptr.
 * @param clsLen    Length of the class value.
 * @return Index into MVT_STYLE, or -1 when no rule matches.
 */
static int16_t findStyleIndex(const char* layer, size_t layerLen, const char* cls, size_t clsLen)
{
    int16_t index = 0;
    for (const MvtStyleRule& rule : MVT_STYLE)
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
 * @details A layer without a default rule is only drawn feature by feature, when
 *          the class matches: `places` keeps the locality names and drops the
 *          neighbourhood ones, like the native packs do. A zeroed rule means the
 *          layer has no default, so anything that does not match a class is skipped.
 *
 * @param layer       Layer name of the MVT feature.
 * @param layerLen    Length of the layer name.
 * @param defaultRule Output: the default rule, zeroed when the layer has none.
 * @return True when the layer appears in the style table.
 */
static bool layerHasRules(const char* layer, size_t layerLen, MvtStyleRule& defaultRule)
{
    bool found = false;
    for (const MvtStyleRule& rule : MVT_STYLE)
    {
        if (strlen(rule.layer) != layerLen || strncmp(rule.layer, layer, layerLen) != 0)
            continue;
        found = true;
        if (rule.cls == nullptr)
            defaultRule = rule;
    }
    return found;
}

/**
 * @brief Fetch and inflate one MVT tile into the scratch buffer.
 *
 * @param tileX     Global tile column.
 * @param tileY     Global tile row.
 * @param zoom      Zoom level.
 * @param outSize   Output: inflated size.
 * @return Pointer to the inflated tile, or nullptr.
 */
uint8_t* Maps::loadMvtTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, size_t& outSize)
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

    if (!ensureMvtScratch())
        return nullptr;

    // Low zooms carry tiles of 100 KB and more compressed, and the first tile of the
    // pass is the only moment the buffer can be sized before the arena takes the heap.
    if (zoom <= MVT_COMPRESSED_RESERVE_MAX_ZOOM)
        PmtilesReader::reserveTileBuffer(MVT_COMPRESSED_BYTES);

    // A low zoom tile inflates past the floor a 3D pass can afford. The archive
    // announces the size in the gzip trailer, so the scratch is grown before the
    // tile is inflated and that tile is read only once.
    const size_t inflatedBytes = PmtilesReader::inflatedSize(offset, length);
    if (inflatedBytes > mvtTileBufferSize)
    {
        growMvtScratch(inflatedBytes);
        if (!mvtTileBuffer)
            return nullptr;
    }

    if (!PmtilesReader::readTile(offset, length, mvtTileBuffer, mvtTileBufferSize, outSize))
    {
        ESP_LOGW(TAG, "z%u tile %u,%u: %s (scratch %u B)", (unsigned)zoom, (unsigned)tileX,
                 (unsigned)tileY, PmtilesReader::lastError(), (unsigned)mvtTileBufferSize);
        outSize = 0;
        return nullptr;
    }

    // The arena is taken once the tile is in hand: a low zoom tile needs several
    // hundred KB in the compressed buffer, and a block reserved before that left
    // the tile without room.
    if (!ensureMvtArena())
        return nullptr;
    return mvtTileBuffer;
}

/**
 * @brief Allocate the MVT working buffers.
 *
 * @details The tile scratch is taken first and the arena block after it: on a
 *          board with 8 MB of PSRAM a 3D pass only has about 1 MB left, and an
 *          arena block taken beforehand left the scratch without room.
 *
 * @return True when both buffers are ready.
 */
bool Maps::ensureMvtBuffers()
{
    return ensureMvtScratch() && ensureMvtArena();
}

/**
 * @brief Allocate the inflated-tile scratch alone.
 *
 * @details A low zoom tile arrives compressed at several hundred KB, so the
 *          compressed buffer has to be taken before any arena block: with the
 *          arena already reserved a z11 tile found no room and left the window
 *          empty.
 *
 * @return True when the scratch is ready.
 */
bool Maps::ensureMvtScratch()
{
    if (!mvtTileBuffer)
    {
        size_t tileBytes = mvtInitialTileBytes();
        mvtTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(tileBytes, MALLOC_CAP_SPIRAM));
        if (!mvtTileBuffer && tileBytes > MVT_TILE_FLOOR_BYTES)
        {
            tileBytes = MVT_TILE_FLOOR_BYTES;
            mvtTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(tileBytes, MALLOC_CAP_SPIRAM));
        }
        if (!mvtTileBuffer)
        {
            ESP_LOGE(TAG, "no memory for the MVT tile buffer (%u B): psram free %u, psram largest %u, internal free %u, internal largest %u",
                     (unsigned)tileBytes, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            return false;
        }
        mvtTileBufferSize = tileBytes;
    }

    return true;
}

/**
 * @brief Grow the inflated-tile scratch to hold a tile of a known size.
 *
 * @details The size comes from the archive, so the buffer is sized before the
 *          tile is inflated instead of inflating into a buffer known to be too
 *          small and reading the same tile again. The request is clamped to the
 *          scratch ceiling and to the largest free PSRAM block; when the new
 *          block leaves no room, the previous size is taken back so the next
 *          tile is not lost.
 *
 * @param bytes Inflated size of the tile about to be read.
 */
void Maps::growMvtScratch(size_t bytes)
{
    if (mvtTileBuffer && mvtTileBufferSize >= bytes)
        return;

    const size_t previous = mvtTileBufferSize;
    size_t target = (bytes > MVT_TILE_BYTES) ? MVT_TILE_BYTES : bytes;
    heap_caps_free(mvtTileBuffer);
    mvtTileBuffer = nullptr;
    mvtTileBufferSize = 0;

    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    if (largest < target)
        target = largest;
    if (target > previous)
    {
        mvtTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(target, MALLOC_CAP_SPIRAM));
        if (mvtTileBuffer)
            mvtTileBufferSize = target;
    }

    if (!mvtTileBuffer)
    {
        mvtTileBuffer = static_cast<uint8_t*>(heap_caps_malloc(previous, MALLOC_CAP_SPIRAM));
        if (mvtTileBuffer)
            mvtTileBufferSize = previous;
    }

    if (!mvtTileBuffer)
        ESP_LOGE(TAG, "no memory for the MVT tile buffer (%u B): psram free %u, psram largest %u",
                 (unsigned)bytes, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

/**
 * @brief Allocate the first arena block and, below 512 KB, take the second one ahead of time.
 *
 * @details Called once the tile is inflated, so the arena only keeps what the
 *          scratch and the compressed tile left over. A 512 KB block holds the
 *          densest measured tile, so the second one is left to the decoder;
 *          smaller blocks keep the eager reserve against fragmentation.
 *
 * @return True when the first block is ready.
 */
bool Maps::ensureMvtArena()
{
    if (!mvtArena)
    {
        if (!takeMvtArenaBlock())
        {
            ESP_LOGE(TAG, "no memory for the feature arena (%u B block): psram free %u, psram largest %u, internal free %u, internal largest %u",
                     (unsigned)mvtArenaBlockBytes(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            return false;
        }
        // A 512 KB block holds the densest measured tile; the decoder asks for the next one.
        // S3: re-measure its per-tile peak before extending this to 128/256 KB blocks.
        if (mvtArenaSize < MVT_ARENA_EAGER_BELOW_BYTES && !reserveMvtArenaBlock())
            ESP_LOGW(TAG, "no second arena block (%u B): psram free %u, psram largest %u",
                     (unsigned)mvtArenaBlockBytes(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }

    return true;
}

/**
 * @brief Add one more arena block without moving the decoder.
 *
 * @return True when the block was allocated; false when PSRAM has no room left.
 */
bool Maps::reserveMvtArenaBlock()
{
    if (mvtBlockCount >= MVT_ARENA_BLOCK_COUNT)
        return false;

    const size_t blockBytes = mvtArenaBlockBytes();
    size_t bytes = blockBytes;
    uint8_t* block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
    if (!block)
    {
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        if (largest >= MVT_ARENA_MIN_BLOCK_BYTES && largest < blockBytes)
        {
            // A full block no longer fits, but the leftover hole still holds part
            // of the tile: a smaller last block decodes that part instead of
            // dropping every feature left in the pass.
            bytes = largest;
            block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
            if (!block)
            {
                bytes = MVT_ARENA_MIN_BLOCK_BYTES;
                block = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
            }
        }
    }
    if (!block)
        return false;
    mvtBlocks[mvtBlockCount] = block;
    mvtBlockBytes[mvtBlockCount] = bytes;
    mvtBlockCount++;
    return true;
}

/**
 * @brief Take the next arena block, allocating it on first use.
 *
 * @return True when a block was taken; false when all blocks are already in use.
 */
bool Maps::takeMvtArenaBlock()
{
    if (mvtBlockIndex >= MVT_ARENA_BLOCK_COUNT)
        return false;

    if (mvtBlockIndex >= mvtBlockCount && !reserveMvtArenaBlock())
        return false;

    mvtArena = mvtBlocks[mvtBlockIndex];
    mvtArenaSize = mvtBlockBytes[mvtBlockIndex];
    mvtBlockIndex++;
    mvtArenaUsed = 0;
    return true;
}

/**
 * @brief Point the decoder back at the first block of the pass.
 */
void Maps::resetMvtArena()
{
    mvtBlockIndex = 0;
    mvtArena = nullptr;
    mvtArenaSize = 0;
    mvtArenaUsed = 0;
    if (mvtBlockCount > 0)
        takeMvtArenaBlock();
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
void Maps::shiftMvtCells(int32_t dx, int32_t dy, uint32_t keepCells)
{
    const int16_t shiftX = (int16_t)(dx * mapTileSize);
    const int16_t shiftY = (int16_t)(dy * mapTileSize);
    resetMvtArena();

    size_t kept = 0;
    for (size_t i = 0; i < featurePool.size(); i++)
    {
        FeatureRef feat = featurePool[i];
        const int32_t cellX = feat.tileOffsetX / mapTileSize - dx;
        const int32_t cellY = feat.tileOffsetY / mapTileSize - dy;
        if (cellX < 0 || cellY < 0 || cellX >= tilesGrid || cellY >= tilesGrid)
            continue;
        if ((keepCells & (1u << (cellY * tilesGrid + cellX))) == 0)
            continue;

        bool fits = true;
        while (fits && mvtArenaUsed + feat.payloadSize > mvtArenaSize)
            fits = takeMvtArenaBlock();
        if (!fits)
            continue;

        uint8_t* dest = mvtArena + mvtArenaUsed;
        memmove(dest, feat.ptr, feat.payloadSize);
        mvtArenaUsed += feat.payloadSize;
        feat.ptr = dest;
        feat.tileOffsetX = (int16_t)(feat.tileOffsetX - shiftX);
        feat.tileOffsetY = (int16_t)(feat.tileOffsetY - shiftY);
        featurePool[kept] = feat;
        kept++;
    }
    featurePool.resize(kept);

    // MVT emits no casing, so priority and kind rebuild each layer in its old order.
    for (int i = 0; i < 16; i++)
    {
        layers[i].clear();
        layersCasing[i].clear();
        layersText[i].clear();
    }
    for (size_t i = 0; i < kept; i++)
    {
        const FeatureRef& feat = featurePool[i];
        if (feat.geomType == NavGeomType::Text)
            layersText[feat.priority].push_back((uint16_t)i);
        else
            layers[feat.priority].push_back((uint16_t)i);
    }
}

/**
 * @brief Release the MVT working buffers at the end of a pass.
 *
 * @param keepArena Keeps the arena blocks and their cursor, which the 3D layers still point into.
 */
void Maps::releaseMvtMemory(bool keepArena)
{
    // Blocks are only taken as the pass needs them, so the peak is the last one.
    if (mvtBlockCount > 0 && mvtBlockIndex > 0)
    {
        size_t used = mvtArenaUsed;
        size_t total = 0;
        for (uint8_t block = 0; block < mvtBlockCount; block++)
        {
            total += mvtBlockBytes[block];
            if (block + 1 < mvtBlockIndex)
                used += mvtBlockBytes[block];
        }
        ESP_LOGI(TAG, "arena peak %u of %u B in %u blocks", (unsigned)used,
                 (unsigned)total, (unsigned)mvtBlockCount);
    }

    if (!keepArena)
    {
        for (uint8_t block = 0; block < MVT_ARENA_BLOCK_COUNT; block++)
        {
            if (mvtBlocks[block])
                heap_caps_free(mvtBlocks[block]);
            mvtBlocks[block] = nullptr;
            mvtBlockBytes[block] = 0;
        }
        mvtBlockCount = 0;
        mvtBlockIndex = 0;
        mvtArena = nullptr;
        mvtArenaSize = 0;
        mvtArenaUsed = 0;
    }

    if (mvtTileBuffer)
        heap_caps_free(mvtTileBuffer);
    mvtTileBuffer = nullptr;
    mvtTileBufferSize = 0;

    PmtilesReader::releaseBuffers();
}

/**
 * @brief Release the MVT working buffers and the feature lists of the pass.
 */
void Maps::releaseMvtBuffers()
{
    releaseMvtMemory();
    featurePool.clear();
    for (int i = 0; i < 16; i++)
    {
        layers[i].clear();
        layersCasing[i].clear();
        layersText[i].clear();
    }
}

/**
 * @brief Decode one MVT tile into the feature pool, in the NAV1 payload shape.
 *
 * @details Layers are walked twice: the first pass collects the name, keys,
 *          values and extent, which the protobuf encoding places after the
 *          features; the second pass decodes each feature. Geometry is
 *          re-encoded as delta plus zigzag varints and a trailing ring table, so
 *          the existing renderer works untouched. Attributes are dropped except
 *          the class used by the style table and the name used by labels. A
 *          polygon keeps all its rings in one feature, holes included, while a
 *          line is emitted as one feature per part: a border arrives split where
 *          it meets a tile edge or the coast, and the parts are strokes of the
 *          same line, not a tail to throw away.
 *
 * @param data     Inflated tile.
 * @param dataSize Inflated size.
 * @param screenX  Tile origin on the sprite, horizontal.
 * @param screenY  Tile origin on the sprite, vertical.
 * @param zoom     Zoom level.
 */
void Maps::decodeVectorFeaturesMvt(const uint8_t* data, size_t dataSize, int16_t screenX, int16_t screenY, uint8_t zoom)
{
    if (!data || dataSize == 0)
        return;

    if (!ensureMvtBuffers())
        return;

    if (mvtPointsX.capacity() == 0)
    {
        mvtPointsX.reserve(MVT_MAX_POINTS);
        mvtPointsY.reserve(MVT_MAX_POINTS);
        mvtRingEnds.reserve(MVT_MAX_POINTS / 4);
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
                const uint8_t** keySlices = mvtKeySlices;
                size_t* keyLengths = mvtKeyLengths;
                uint16_t keyCount = 0;
                const uint8_t** valueSlices = mvtValueSlices;
                size_t* valueLengths = mvtValueLengths;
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

                MvtStyleRule defaultRule = {};
                const bool layerKnown = (layerName != nullptr) &&
                                        layerHasRules(layerName, layerNameLength, defaultRule);
                if (layerKnown)
                    memset(mvtValueRule, MVT_RULE_UNSET, sizeof(mvtValueRule));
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

                            MvtStyleRule rule = defaultRule;
                            const char* textPointer = nullptr;
                            size_t textLength = 0;
                            uint8_t textMinZoom = 0xFF;

                            if (tags != nullptr && tagsLength > 0)
                            {
                                const uint8_t* tagCursor = tags;
                                const uint8_t* tagEnd = tags + tagsLength;
                                uint64_t tagValue = 0;
                                uint32_t keyIndex = 0;
                                bool haveKey = false;
                                while (tagCursor < tagEnd)
                                {
                                    if (!readVarint(tagCursor, tagEnd, tagValue))
                                        break;
                                    if (!haveKey)
                                    {
                                        keyIndex = (uint32_t)tagValue;
                                        haveKey = true;
                                        continue;
                                    }
                                    haveKey = false;
                                    if (keyIndex >= keyCount || tagValue >= valueCount)
                                        continue;

                                    const char* name = reinterpret_cast<const char*>(keySlices[keyIndex]);
                                    const size_t nameLength = keyLengths[keyIndex];
                                    const uint8_t* value = valueSlices[tagValue];
                                    const uint8_t* valueEnd = value + valueLengths[tagValue];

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
                                    if (valueWire == 0 && valueField >= 4 && valueField <= 6 &&
                                        nameLength == 8 && strncmp(name, "min_zoom", 8) == 0)
                                    {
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

                                    const bool isClass = (nameLength == 5 && strncmp(name, "class", 5) == 0) ||
                                                         (nameLength == 4 && strncmp(name, "kind", 4) == 0) ||
                                                         (nameLength == 8 && strncmp(name, "subclass", 8) == 0);
                                    if (isClass)
                                    {
                                        uint8_t ruleIndex = mvtValueRule[(uint16_t)tagValue];
                                        if (ruleIndex == MVT_RULE_UNSET)
                                        {
                                            const int16_t found = findStyleIndex(layerName, layerNameLength,
                                                                                reinterpret_cast<const char*>(stringCursor),
                                                                                (size_t)stringLength);
                                            ruleIndex = (found < 0) ? MVT_RULE_NONE : (uint8_t)found;
                                            mvtValueRule[(uint16_t)tagValue] = ruleIndex;
                                        }
                                        if (ruleIndex != MVT_RULE_NONE)
                                            rule = MVT_STYLE[ruleIndex];
                                    }
                                    if (nameLength == 4 && strncmp(name, "name", 4) == 0)
                                    {
                                        textPointer = reinterpret_cast<const char*>(stringCursor);
                                        textLength = (size_t)stringLength;
                                    }
                                }
                            }

                            uint8_t effectiveMinZoom = rule.minZoom;
                            if (rule.kind == MvtKind::Text && textMinZoom < effectiveMinZoom)
                                effectiveMinZoom = textMinZoom;
                            if (rule.layer == nullptr || zoom < effectiveMinZoom || rule.kind == MvtKind::None)
                            {
                                styleDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            if (rule.kind == MvtKind::Text)
                            {
                                if (textPointer == nullptr || textLength == 0 || geometry == nullptr)
                                {
                                    geomDropped++;
                                    featureCursor += length2;
                                    continue;
                                }
                                if (!mvtPointsX.empty())
                                {
                                    mvtPointsX.clear();
                                    mvtPointsY.clear();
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
                                cursorX += VectMapReader::decodeZigZag((int32_t)deltaX);
                                cursorY += VectMapReader::decodeZigZag((int32_t)deltaY);

                                size_t textSize = textLength;
                                if (textSize > 127)
                                    textSize = 127;
                                const size_t payloadSize = 5 + textSize;
                                if (mvtArenaUsed + payloadSize > mvtArenaSize && !takeMvtArenaBlock())
                                {
                                    arenaExhausted = true;
                                    featureCursor += length2;
                                    continue;
                                }
                                uint8_t* payload = mvtArena + mvtArenaUsed;
                                mvtArenaUsed += payloadSize;

                                const int16_t px = (int16_t)(nativeExtent ? cursorX : (int32_t)((int64_t)cursorX * 4096 / (int64_t)extent));
                                const int16_t py = (int16_t)(nativeExtent ? cursorY : (int32_t)((int64_t)cursorY * 4096 / (int64_t)extent));
                                memcpy(payload, &px, 2);
                                memcpy(payload + 2, &py, 2);
                                payload[4] = (uint8_t)textSize;
                                memcpy(payload + 5, textPointer, textSize);

                                if (featurePool.size() < MAX_FEATURE_POOL_SIZE)
                                {
                                    const uint16_t poolIndex = (uint16_t)featurePool.size();
                                    featurePool.push_back({payload, NavGeomType::Text, (uint16_t)payloadSize, 1,
                                                           screenX, screenY, rule.color, rule.width, false,
                                                           0, 0, 0, 0, rule.priority});
                                    layersText[rule.priority].push_back(poolIndex);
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

                            const NavGeomType navType = (geomType == 3) ? NavGeomType::Polygon : NavGeomType::LineString;
                            const bool isPolygon = (navType == NavGeomType::Polygon);
                            bool featureTruncated = false;
                            bool ringSkipped = false;
                            bool emittedAny = false;

                            mvtPointsX.clear();
                            mvtPointsY.clear();
                            mvtRingEnds.clear();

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
                                if (mvtArenaUsed + payloadNeed > mvtArenaSize)
                                    takeMvtArenaBlock();

                                uint8_t* payload = mvtArena + mvtArenaUsed;
                                uint8_t* payloadEnd = mvtArena + mvtArenaSize;
                                uint8_t* write = payload;
                                int32_t lastX = 0;
                                int32_t lastY = 0;
                                int16_t minPx = 255;
                                int16_t minPy = 255;
                                int16_t maxPx = 0;
                                int16_t maxPy = 0;
                                bool writeOk = true;

                                for (uint16_t i = 0; i < sliceCount && writeOk; i++)
                                {
                                    const int32_t scaledX = mvtPointsX[sliceStart + i];
                                    const int32_t scaledY = mvtPointsY[sliceStart + i];
                                    const int32_t deltaX = scaledX - lastX;
                                    const int32_t deltaY = scaledY - lastY;
                                    lastX = scaledX;
                                    lastY = scaledY;

                                    writeOk = writeVarint(write, payloadEnd, ((uint32_t)deltaX << 1) ^ (uint32_t)(deltaX >> 31)) &&
                                              writeVarint(write, payloadEnd, ((uint32_t)deltaY << 1) ^ (uint32_t)(deltaY >> 31));

                                    int16_t px = (int16_t)(scaledX >> 4);
                                    int16_t py = (int16_t)(scaledY >> 4);
                                    if (px < 0)
                                        px = 0;
                                    if (px > 255)
                                        px = 255;
                                    if (py < 0)
                                        py = 0;
                                    if (py > 255)
                                        py = 255;
                                    if (px < minPx)
                                        minPx = px;
                                    if (px > maxPx)
                                        maxPx = px;
                                    if (py < minPy)
                                        minPy = py;
                                    if (py > maxPy)
                                        maxPy = py;
                                }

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
                                            write[0] = (uint8_t)(mvtRingEnds[r] & 0xFF);
                                            write[1] = (uint8_t)(mvtRingEnds[r] >> 8);
                                            write += 2;
                                        }
                                    }
                                }

                                if (!writeOk)
                                    return false;

                                const uint16_t payloadSize = (uint16_t)(write - payload);
                                mvtArenaUsed += payloadSize;

                                if (featurePool.size() < MAX_FEATURE_POOL_SIZE)
                                {
                                    const uint16_t poolIndex = (uint16_t)featurePool.size();
                                    featurePool.push_back({payload, navType, payloadSize, sliceCount,
                                                           screenX, screenY, rule.color, rule.width, false,
                                                           (uint8_t)minPx, (uint8_t)minPy, (uint8_t)maxPx, (uint8_t)maxPy,
                                                           rule.priority});
                                    layers[rule.priority].push_back(poolIndex);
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
                                const uint16_t sliceCount = (uint16_t)mvtPointsX.size();
                                if (sliceCount < 3)
                                {
                                    mvtPointsX.clear();
                                    mvtPointsY.clear();
                                    mvtRingEnds.clear();
                                    return true;
                                }
                                if (mvtRingEnds.empty() || mvtRingEnds.back() != sliceCount)
                                    mvtRingEnds.push_back(sliceCount);
                                if (!emitSlice(0, sliceCount, (uint16_t)mvtRingEnds.size()))
                                    return false;
                                emittedAny = true;
                                mvtPointsX.clear();
                                mvtPointsY.clear();
                                mvtRingEnds.clear();
                                return true;
                            };

                            // MVT winds exterior rings clockwise, which is a positive
                            // area with y down; holes wind the other way.
                            auto ringIsExterior = [&](uint16_t firstPoint) -> bool
                            {
                                const uint16_t ringEnd = (uint16_t)mvtPointsX.size();
                                int64_t twiceArea = 0;
                                for (uint16_t i = firstPoint; i < ringEnd; i++)
                                {
                                    const uint16_t next = (i + 1 == ringEnd) ? firstPoint : (uint16_t)(i + 1);
                                    twiceArea += (int64_t)mvtPointsX[i] * mvtPointsY[next] -
                                                 (int64_t)mvtPointsX[next] * mvtPointsY[i];
                                }
                                return twiceArea > 0;
                            };

                            // Sends the rings before this one and keeps it as the start
                            // of the next slice, so a hole never leaves its exterior.
                            auto splitBeforeRing = [&](uint16_t firstPoint) -> bool
                            {
                                uint16_t ringCount = 0;
                                while (ringCount < (uint16_t)mvtRingEnds.size() && mvtRingEnds[ringCount] <= firstPoint)
                                    ringCount++;
                                if (ringCount == 0)
                                    return true;
                                if (!emitSlice(0, firstPoint, ringCount))
                                    return false;
                                emittedAny = true;
                                const uint16_t moved = (uint16_t)(mvtPointsX.size() - firstPoint);
                                for (uint16_t i = 0; i < moved; i++)
                                {
                                    mvtPointsX[i] = mvtPointsX[firstPoint + i];
                                    mvtPointsY[i] = mvtPointsY[firstPoint + i];
                                }
                                mvtPointsX.resize(moved);
                                mvtPointsY.resize(moved);
                                mvtRingEnds.assign(1, moved);
                                return true;
                            };

                            int32_t cursorX = 0;
                            int32_t cursorY = 0;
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
                                    if (isPolygon && !mvtPointsX.empty() &&
                                        (mvtRingEnds.empty() || mvtRingEnds.back() != (uint16_t)mvtPointsX.size()))
                                        mvtRingEnds.push_back((uint16_t)mvtPointsX.size());
                                    if (isPolygon && ringStart >= MVT_MAX_POINTS / 2 && ringIsExterior(ringStart))
                                    {
                                        sliceOk = splitBeforeRing(ringStart);
                                        if (!sliceOk)
                                            break;
                                        ringStart = 0;
                                    }
                                    else
                                        ringStart = (uint16_t)mvtPointsX.size();
                                    ringSkipped = false;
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
                                if (commandId == 1)
                                {
                                    ringSkipped = false;
                                    if (!isPolygon && !mvtPointsX.empty())
                                        mvtRingEnds.push_back((uint16_t)mvtPointsX.size());
                                }
                                for (uint32_t i = 0; i < commandCount; i++)
                                {
                                    uint64_t deltaX = 0;
                                    uint64_t deltaY = 0;
                                    if (!readVarint(geom, geomEnd, deltaX) || !readVarint(geom, geomEnd, deltaY))
                                    {
                                        geometryOk = false;
                                        break;
                                    }
                                    cursorX += VectMapReader::decodeZigZag((int32_t)deltaX);
                                    cursorY += VectMapReader::decodeZigZag((int32_t)deltaY);
                                    const int32_t scaledX = nativeExtent ? cursorX : (int32_t)((int64_t)cursorX * 4096 / (int64_t)extent);
                                    const int32_t scaledY = nativeExtent ? cursorY : (int32_t)((int64_t)cursorY * 4096 / (int64_t)extent);
                                    if (ringSkipped)
                                        continue;
                                    // A vertex that lands on the pixel of the previous one
                                    // draws nothing at 256 px, and the tile comes with far
                                    // more vertices than pixels: dropping it here keeps a
                                    // dense ring whole instead of truncating its tail.
                                    if (!mvtPointsX.empty() &&
                                        (int32_t)(mvtPointsX.back() >> 4) == (int32_t)(scaledX >> 4) &&
                                        (int32_t)(mvtPointsY.back() >> 4) == (int32_t)(scaledY >> 4))
                                        continue;
                                    if (mvtPointsX.size() >= MVT_MAX_POINTS)
                                    {
                                        // One ring over the budget is closed where it
                                        // stops; the rings behind it still get emitted.
                                        featureTruncated = true;
                                        ringSkipped = true;
                                        continue;
                                    }
                                    mvtPointsX.push_back(scaledX);
                                    mvtPointsY.push_back(scaledY);
                                }
                                if (!geometryOk)
                                    break;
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
                                if (featureTruncated)
                                    truncatedCount++;
                                if (!emittedAny)
                                    geomDropped++;
                                featureCursor += length2;
                                continue;
                            }

                            const uint16_t coordCount = (uint16_t)mvtPointsX.size();
                            if (coordCount < 2)
                            {
                                geomDropped++;
                                featureCursor += length2;
                                continue;
                            }
                            if (featureTruncated)
                                truncatedCount++;
                            if (mvtRingEnds.empty() || mvtRingEnds.back() != coordCount)
                                mvtRingEnds.push_back(coordCount);

                            // One feature per part: a border that arrives split into
                            // twelve parts is a line drawn in twelve strokes, not the
                            // first of them and nothing else.
                            uint16_t sliceStart = 0;
                            for (uint16_t r = 0; r < (uint16_t)mvtRingEnds.size() && sliceOk; r++)
                            {
                                const uint16_t sliceEnd = mvtRingEnds[r];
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
                 (unsigned)mvtArenaUsed, (unsigned)mvtArenaSize);

    // A tile that draws nothing, loses features or truncates a ring explains a
    // hole in the viewport, so it is worth one line per offending tile.
    if (featuresAdded == 0 || truncatedCount > 0 || poolDropped > 0)
        ESP_LOGW(TAG, "z%u tile at %d,%d: %u features | dropped style %u geom %u pool %u | truncated %u",
                 (unsigned)zoom, screenX, screenY, featuresAdded, styleDropped, geomDropped,
                 poolDropped, truncatedCount);
}
