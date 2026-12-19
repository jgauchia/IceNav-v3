/**
 * @file pmtilesReader.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  PMTiles reader for the optional MVT base map
 * @version 0.3.3
 * @date 2026-11
 */

#include "pmtilesReader.hpp"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp32-hal-log.h"

#include <lgfx/utility/lgfx_miniz.h>

#include "mapVars.h"
#include "storage.hpp"
#include "tileWorker.hpp"
#include "varint.hpp"

extern Storage storage;

static const char* TAG = "PMTILES";

/// Header size of the PMTiles archive.
static constexpr size_t PMTILES_HEADER_SIZE = 127;
/// Largest directory accepted, in entries. Protomaps leaves stay below 15k.
static constexpr uint32_t PMTILES_MAX_ENTRIES = 60000;
/// Directory working buffer ceiling: the planet's largest leaf expands to about 101 KB.
static constexpr size_t PMTILES_DIR_BUFFER = 262144;
/// First directory buffer size. A leaf is a few KB in practice and the ceiling
/// asked up front was the largest contiguous hole a 3D pass still needs.
static constexpr size_t PMTILES_DIR_START_BUFFER = 32768;
/// seekAndReadDirect takes a 32-bit offset, so the archive must fit in 2 GiB.
static constexpr uint64_t PMTILES_MAX_ARCHIVE = 0x7FFFFFFFULL;

static constexpr uint8_t PMTILES_COMP_NONE = 0x01;
static constexpr uint8_t PMTILES_COMP_GZIP = 0x02;
static constexpr uint8_t PMTILES_TYPE_MVT = 0x01;
static constexpr uint8_t PMTILES_TYPE_MLT = 0x06;

FILE*                    PmtilesReader::packFile            = nullptr;
bool                     PmtilesReader::opened              = false;
uint8_t                  PmtilesReader::zoomLevel           = 0;
uint64_t                 PmtilesReader::rootOffset          = 0;
uint64_t                 PmtilesReader::rootLength          = 0;
uint64_t                 PmtilesReader::leafOffset          = 0;
uint64_t                 PmtilesReader::tileOffset          = 0;
uint8_t                  PmtilesReader::internalCompression = 0;
uint8_t                  PmtilesReader::tileCompression     = 0;
std::vector<PmtilesReader::Entry> PmtilesReader::rootEntries;
std::vector<PmtilesReader::Entry> PmtilesReader::leafEntries;
uint64_t                 PmtilesReader::leafFirstId         = 0;
bool                     PmtilesReader::leafValid           = false;
uint8_t*                 PmtilesReader::compressedBuffer    = nullptr;
size_t                   PmtilesReader::compressedCapacity  = 0;
uint8_t*                 PmtilesReader::inflateBuffer       = nullptr;
size_t                   PmtilesReader::inflateCapacity     = 0;
const char*              PmtilesReader::errorText           = "";
PmtilesReader::Failure   PmtilesReader::failure             = PmtilesReader::Failure::None;

PmtilesReader::PackSlot  PmtilesReader::packSlots[PMTILES_PACK_SLOTS];
uint8_t                  PmtilesReader::activeSlot          = 0;
bool                     PmtilesReader::activeCached        = false;
uint32_t                 PmtilesReader::slotUseCounter      = 0;

/// Free PSRAM block a read ahead leaves behind when it has to grow the compressed buffer: the inflated
/// tile and the arena take theirs later, and an 8 MB board has no room to spare.
static constexpr size_t READ_AHEAD_SPARE_BYTES = 768 * 1024;
static constexpr size_t SD_SECTOR_BYTES = 512;

static FILE* readAheadFile = nullptr;
static uint64_t readAheadOffset = 0;
static uint32_t readAheadLength = 0;
static size_t readAheadRequest = 0;
static volatile bool readAheadOk = false;
static bool inflateAheadAsked = false;
static uint8_t* inflateAheadTarget = nullptr;
static size_t inflateAheadCapacity = 0;
static volatile size_t inflateAheadSize = 0;

/// Inflate state kept off the render task stack: its Huffman tables take about 11 KB,
/// more than the whole task stack.
static lgfx_tinfl_decompressor* inflateState = nullptr;

/**
 * @brief Allocate a buffer preferring PSRAM, falling back to internal RAM.
 *
 * @param bytes Byte count to allocate.
 * @return Pointer to the buffer, or nullptr on failure.
 */
static void* allocPsramFirst(size_t bytes)
{
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!p)
        p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p;
}

/**
 * @brief Inflated size a gzip member announces in its last four bytes.
 *
 * @param data   Bytes that end where the member ends.
 * @param length Number of bytes, four at least.
 * @return Inflated size.
 */
static size_t gzipSize(const uint8_t* data, size_t length)
{
    const uint8_t* trailer = data + length - 4;
    return (size_t)trailer[0]
         | ((size_t)trailer[1] << 8)
         | ((size_t)trailer[2] << 16)
         | ((size_t)trailer[3] << 24);
}

/**
 * @brief Decompress a gzip member into a caller buffer.
 *
 * @details The gzip wrapper is stripped here and the raw deflate stream is handed
 *          to the miniz copy bundled with LovyanGFX, which is already built for
 *          both S3 and P4. The decompressor lives in RAM, not on the stack: its
 *          Huffman tables alone take about 11 KB. The CRC and length trailer are not verified:
 *          the SD copy is checked against the archive before it is used.
 *
 * @param src         Compressed bytes, gzip header included.
 * @param srcLength   Length of the compressed bytes.
 * @param dst         Output buffer.
 * @param dstCapacity Capacity of the output buffer.
 * @param dstLength   Output: decompressed length.
 * @return True on success.
 */
bool PmtilesReader::gunzip(const uint8_t* src, size_t srcLength, uint8_t* dst, size_t dstCapacity, size_t& dstLength)
{
    dstLength = 0;
    failure = Failure::Other;
    if (srcLength < 18 || src[0] != 0x1F || src[1] != 0x8B || src[2] != 0x08)
    {
        errorText = "not a gzip member";
        return false;
    }

    const uint8_t flags = src[3];
    size_t pos = 10;
    if (flags & 0x04)
    {
        if (pos + 2 > srcLength)
            return false;
        const size_t extra = (size_t)src[pos] | ((size_t)src[pos + 1] << 8);
        pos += 2 + extra;
    }
    if (flags & 0x08)
    {
        while (pos < srcLength && src[pos] != 0)
            pos++;
        pos++;
    }
    if (flags & 0x10)
    {
        while (pos < srcLength && src[pos] != 0)
            pos++;
        pos++;
    }
    if (flags & 0x02)
        pos += 2;
    if (pos >= srcLength)
    {
        errorText = "truncated gzip header";
        return false;
    }

    if (inflateState == nullptr)
    {
        inflateState = static_cast<lgfx_tinfl_decompressor*>(heap_caps_malloc(sizeof(lgfx_tinfl_decompressor), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (inflateState == nullptr)
            inflateState = static_cast<lgfx_tinfl_decompressor*>(allocPsramFirst(sizeof(lgfx_tinfl_decompressor)));
        if (inflateState == nullptr)
        {
            errorText = "no memory for the inflater";
            return false;
        }
    }

    lgfx_tinfl_init(inflateState);
    size_t inLength = srcLength - pos;
    size_t outLength = dstCapacity;
    const lgfx_tinfl_status status = lgfx_tinfl_decompress(inflateState, src + pos, &inLength, dst, dst, &outLength,
                                                           TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (status != TINFL_STATUS_DONE)
    {
        if (status == TINFL_STATUS_HAS_MORE_OUTPUT)
        {
            failure = Failure::TileDoesNotFit;
            errorText = "tile does not fit";
        }
        else
            errorText = "inflate failed";
        return false;
    }
    failure = Failure::None;
    dstLength = outLength;
    return true;
}

/**
 * @brief Decode an encoded PMTiles directory into entry records.
 *
 * @details Layout is entry count, delta-encoded tile ids, run lengths, lengths
 *          and offsets, all as LEB128 varints. An offset of zero means "directly
 *          after the previous entry".
 *
 * @param offset Byte offset of the directory inside the archive.
 * @param length Byte length of the stored directory.
 * @param out    Output entries.
 * @return True on success.
 */
bool PmtilesReader::readDirectory(uint64_t offset, uint64_t length, std::vector<Entry>& out)
{
    dropReadAhead();
    if (length == 0 || length > PMTILES_DIR_BUFFER)
    {
        errorText = "directory too large";
        return false;
    }
    if (!ensureCompressedBuffer((size_t)length))
        return false;

    if (storage.seekAndReadDirect(packFile, (long)(offset), compressedBuffer, (size_t)length) != (size_t)length)
    {
        errorText = "directory read failed";
        return false;
    }

    const uint8_t* data = compressedBuffer;
    size_t dataLength = (size_t)length;
    if (internalCompression == PMTILES_COMP_GZIP)
    {
        size_t capacity = PMTILES_DIR_START_BUFFER;
        if (length >= 18)
        {
            const size_t isize = gzipSize(compressedBuffer, (size_t)length);
            if (isize > 0 && isize <= PMTILES_DIR_BUFFER)
                capacity = isize;
        }
        for (;;)
        {
            if (!ensureInflateBuffer(capacity))
                return false;
            if (gunzip(compressedBuffer, (size_t)length, inflateBuffer, inflateCapacity, dataLength))
                break;
            if (capacity >= PMTILES_DIR_BUFFER || lastFailure() != Failure::TileDoesNotFit)
                return false;
            capacity = (capacity * 2 > PMTILES_DIR_BUFFER) ? PMTILES_DIR_BUFFER : capacity * 2;
        }
        ESP_LOGD(TAG, "directory %u B compressed, %u B inflated in a %u B buffer",
                 (unsigned)length, (unsigned)dataLength, (unsigned)capacity);
        data = inflateBuffer;
    }
    else if (internalCompression != PMTILES_COMP_NONE)
    {
        errorText = "unsupported internal compression";
        return false;
    }

    const uint8_t* p = data;
    const uint8_t* end = data + dataLength;
    uint64_t count = 0;
    if (!readVarint(p, end, count) || count == 0 || count > PMTILES_MAX_ENTRIES)
    {
        errorText = "bad directory count";
        return false;
    }

    const size_t remaining = (size_t)(end - p);
    if (count > remaining / 4)
    {
        errorText = "bad directory count";
        return false;
    }

    out.assign((size_t)count, Entry{0, 0, 0, 0});

    uint64_t id = 0;
    for (size_t i = 0; i < out.size(); i++)
    {
        uint64_t delta = 0;
        if (!readVarint(p, end, delta))
        {
            errorText = "bad tile id";
            return false;
        }
        id += delta;
        out[i].tileId = id;
    }
    for (size_t i = 0; i < out.size(); i++)
    {
        uint64_t run = 0;
        if (!readVarint(p, end, run))
        {
            errorText = "bad run length";
            return false;
        }
        out[i].runLength = (uint32_t)run;
    }
    for (size_t i = 0; i < out.size(); i++)
    {
        uint64_t len = 0;
        if (!readVarint(p, end, len))
        {
            errorText = "bad entry length";
            return false;
        }
        out[i].length = (uint32_t)len;
    }
    uint64_t previousEnd = 0;
    for (size_t i = 0; i < out.size(); i++)
    {
        uint64_t raw = 0;
        if (!readVarint(p, end, raw))
        {
            errorText = "bad entry offset";
            return false;
        }
        const uint64_t entryOffset = (raw == 0) ? previousEnd : raw - 1;
        out[i].offset = entryOffset;
        previousEnd = entryOffset + out[i].length;
    }
    return true;
}

/**
 * @brief Closes the active archive and zeroes its state, freeing its root directory.
 *
 * @details Only for a pack the active state still owns; once saveActiveSlot() ran, the slot
 *          owns the handle and the entries.
 */
void PmtilesReader::closeActivePack()
{
    if (packFile)
    {
        storage.close(packFile);
        packFile = nullptr;
    }

    opened = false;
    zoomLevel = 0;
    std::vector<Entry>().swap(rootEntries);
    leafEntries.clear();
    leafValid = false;
    leafFirstId = 0;
    rootOffset = 0;
    rootLength = 0;
    leafOffset = 0;
    tileOffset = 0;
    activeCached = false;
    activeSlot = 0;
}

/**
 * @brief Zeroes the active state without closing the handle nor freeing anything.
 */
void PmtilesReader::resetActiveState()
{
    packFile = nullptr;
    opened = false;
    zoomLevel = 0;
    std::vector<Entry>().swap(rootEntries);
    std::vector<Entry>().swap(leafEntries);
    leafValid = false;
    leafFirstId = 0;
    rootOffset = 0;
    rootLength = 0;
    leafOffset = 0;
    tileOffset = 0;
    activeCached = false;
    activeSlot = 0;
}

/**
 * @brief Copies the active archive into its slot, when it is small enough to keep.
 */
void PmtilesReader::saveActiveSlot()
{
    if (!activeCached)
        return;

    PackSlot& slot = packSlots[activeSlot];
    slot.file = packFile;
    slot.zoom = zoomLevel;
    slot.rootOffset = rootOffset;
    slot.rootLength = rootLength;
    slot.leafOffset = leafOffset;
    slot.tileOffset = tileOffset;
    slot.internalCompression = internalCompression;
    slot.tileCompression = tileCompression;
    slot.rootEntries = rootEntries;
    slot.use = ++slotUseCounter;
}

/**
 * @brief Makes the archive held by one slot the active pack.
 *
 * @param slot Slot index.
 */
void PmtilesReader::loadActiveSlot(uint8_t slot)
{
    PackSlot& cached = packSlots[slot];
    packFile = cached.file;
    zoomLevel = cached.zoom;
    rootOffset = cached.rootOffset;
    rootLength = cached.rootLength;
    leafOffset = cached.leafOffset;
    tileOffset = cached.tileOffset;
    internalCompression = cached.internalCompression;
    tileCompression = cached.tileCompression;
    rootEntries = cached.rootEntries;
    cached.use = ++slotUseCounter;
    activeSlot = slot;
    activeCached = true;
    opened = true;
    leafValid = false;
    leafEntries.clear();
    leafFirstId = 0;
}

/**
 * @brief Closes the archive held by one slot and forgets it.
 *
 * @param slot Slot index.
 */
void PmtilesReader::clearSlot(uint8_t slot)
{
    PackSlot& cached = packSlots[slot];
    if (cached.file)
    {
        storage.close(cached.file);
        cached.file = nullptr;
    }

    std::vector<Entry>().swap(cached.rootEntries);
    cached.zoom = 0;
    cached.rootOffset = 0;
    cached.rootLength = 0;
    cached.leafOffset = 0;
    cached.tileOffset = 0;
    cached.internalCompression = 0;
    cached.tileCompression = 0;
    cached.use = 0;
}

/**
 * @brief Picks the slot to evict: the least recently used of the two.
 *
 * @return Slot index.
 */
uint8_t PmtilesReader::evictSlot()
{
    uint8_t slot = 0;
    for (uint8_t i = 1; i < PMTILES_PACK_SLOTS; i++)
    {
        if (packSlots[i].use < packSlots[slot].use)
            slot = i;
    }

    return slot;
}

/**
 * @brief Open the archive of one zoom level, named like the native pack.
 *
 * @details The archive of the previous zoom stays open in a second slot when its root
 *          directory is small, so alternating between two zooms does not pay the SD open.
 *
 * @param zoom Zoom level whose Z{zoom}.pmtiles is opened.
 * @return True when the archive exists, carries MVT tiles and its header is valid.
 */
bool PmtilesReader::openPack(uint8_t zoom)
{
    if (opened && zoomLevel == zoom)
        return true;

    dropReadAhead();
    saveActiveSlot();

    for (uint8_t i = 0; i < PMTILES_PACK_SLOTS; i++)
    {
        if (packSlots[i].file == nullptr || packSlots[i].zoom != zoom)
            continue;
        if (!activeCached)
            closeActivePack();
        loadActiveSlot(i);
        ESP_LOGD(TAG, "Reuse z%u: %u root entries", (unsigned)zoom, (unsigned)rootEntries.size());
        return true;
    }

    uint8_t nextSlot = evictSlot();
    if (activeCached && nextSlot == activeSlot)
        nextSlot = (uint8_t)(activeSlot ^ 1u);
    clearSlot(nextSlot);

    if (activeCached)
        resetActiveState();
    else
        closeActivePack();

    char path[64];
    snprintf(path, sizeof(path), pmtilesFolder, zoom);
    if (!storage.exists(path))
        return false;

    packFile = storage.open(path, "rb");
    if (!packFile)
    {
        errorText = "open failed";
        return false;
    }

    uint8_t header[PMTILES_HEADER_SIZE];
    if (storage.readDirect(packFile, header, PMTILES_HEADER_SIZE) != PMTILES_HEADER_SIZE)
    {
        errorText = "short header";
        closeActivePack();
        return false;
    }
    if (memcmp(header, "PMTiles", 7) != 0 || header[7] != 3)
    {
        errorText = "not a PMTiles archive";
        closeActivePack();
        return false;
    }

    uint64_t field = 0;
    memcpy(&field, header + 8, 8);
    rootOffset = field;
    memcpy(&field, header + 16, 8);
    rootLength = field;
    memcpy(&field, header + 40, 8);
    leafOffset = field;
    memcpy(&field, header + 56, 8);
    tileOffset = field;

    internalCompression = header[97];
    tileCompression = header[98];
    const uint8_t archiveType = header[99];
    const uint8_t archiveMinZoom = header[100];
    const uint8_t archiveMaxZoom = header[101];

    if (archiveType != PMTILES_TYPE_MVT && archiveType != PMTILES_TYPE_MLT)
    {
        errorText = "archive is not MVT";
        closeActivePack();
        return false;
    }
    if (tileCompression != PMTILES_COMP_GZIP && tileCompression != PMTILES_COMP_NONE)
    {
        errorText = "unsupported tile compression";
        closeActivePack();
        return false;
    }
    if (zoom < archiveMinZoom || zoom > archiveMaxZoom)
    {
        errorText = "zoom outside the archive";
        closeActivePack();
        return false;
    }
    if (leafOffset + tileOffset > PMTILES_MAX_ARCHIVE)
    {
        errorText = "archive beyond 2 GiB";
        closeActivePack();
        return false;
    }

    if (!readDirectory(rootOffset, rootLength, rootEntries))
    {
        closeActivePack();
        return false;
    }

    leafValid = false;
    zoomLevel = zoom;
    opened = true;
    ESP_LOGD(TAG, "Open %s: z%u-%u, %u root entries", path, (unsigned)archiveMinZoom,
             (unsigned)archiveMaxZoom, (unsigned)rootEntries.size());

    if (rootEntries.size() <= PMTILES_ROOT_CACHE_MAX_ENTRIES)
    {
        activeSlot = nextSlot;
        activeCached = true;
        saveActiveSlot();
    }

    return true;
}

/**
 * @brief Close the active archive and every cached pack slot.
 */
void PmtilesReader::closePack()
{
    dropReadAhead();
    for (uint8_t i = 0; i < PMTILES_PACK_SLOTS; i++)
        clearSlot(i);

    if (activeCached)
        resetActiveState();
    else
        closeActivePack();

    activeCached = false;
    activeSlot = 0;
}

/**
 * @brief Report whether an archive is open.
 *
 * @return True when a pack is available for the current zoom.
 */
bool PmtilesReader::isOpen()
{
    return opened && packFile != nullptr;
}

/**
 * @brief Return the reason of the last failure.
 *
 * @return Static string, never null.
 */
const char* PmtilesReader::lastError()
{
    return errorText;
}

/**
 * @brief Return why the last call failed, for callers that retry on a full buffer.
 *
 * @return Failure code of the last call.
 */
PmtilesReader::Failure PmtilesReader::lastFailure()
{
    return failure;
}

/**
 * @brief Report the inflated size announced by a tile, before inflating it.
 *
 * @details A gzip member ends with ISIZE, the uncompressed length modulo 2^32, so
 *          the size is in the archive and the caller can size its buffer once
 *          instead of inflating, failing and reading the same tile again.
 *
 * @param offset Absolute offset of the compressed tile.
 * @param length Compressed length.
 * @return Inflated size, or zero when it cannot be known without inflating.
 */
size_t PmtilesReader::inflatedSize(uint64_t offset, uint32_t length)
{
    if (!opened || length == 0)
        return 0;
    if (tileCompression != PMTILES_COMP_GZIP)
        return length;
    if (length < 18)
        return 0;

    if (readAheadReady(offset, length))
        return gzipSize(compressedBuffer, length);

    uint8_t trailer[4];
    if (storage.seekAndReadDirect(packFile, (long)(offset + length - 4), trailer, sizeof(trailer)) != sizeof(trailer))
        return 0;
    return gzipSize(trailer, sizeof(trailer));
}

/**
 * @brief Convert a slippy tile coordinate to its PMTiles tile id.
 *
 * @details Cumulative Hilbert curve: ids of all previous zooms plus the position
 *          of (x, y) inside the Hilbert curve of this zoom.
 *
 * @param zoom Zoom level.
 * @param tileX Tile column.
 * @param tileY Tile row.
 * @return Tile id used by the directories.
 */
uint64_t PmtilesReader::tileIdFromZxy(uint8_t zoom, uint32_t tileX, uint32_t tileY)
{
    uint64_t accumulated = (zoom == 0) ? 0 : (((uint64_t)1 << (2 * zoom)) - 1) / 3;
    uint64_t distance = 0;
    const uint32_t side = 1u << zoom;
    uint32_t xx = tileX;
    uint32_t yy = tileY;
    for (uint32_t step = side / 2; step > 0; step /= 2)
    {
        const uint32_t rx = (xx & step) ? 1u : 0u;
        const uint32_t ry = (yy & step) ? 1u : 0u;
        distance += (uint64_t)step * (uint64_t)step * (uint64_t)((3u * rx) ^ ry);
        if (ry == 0)
        {
            if (rx == 1)
            {
                xx = side - 1 - xx;
                yy = side - 1 - yy;
            }
            const uint32_t swap = xx;
            xx = yy;
            yy = swap;
        }
    }
    return accumulated + distance;
}

/**
 * @brief Find the last entry whose first tile id is at or before a target.
 *
 * @param entries Directory entries in ascending tile id order.
 * @param tileId  Target tile id.
 * @return Matching entry, or nullptr.
 */
const PmtilesReader::Entry* PmtilesReader::lastAtOrBefore(const std::vector<Entry>& entries, uint64_t tileId)
{
    if (entries.empty() || entries.front().tileId > tileId)
        return nullptr;

    size_t low = 0;
    size_t high = entries.size() - 1;
    while (low < high)
    {
        const size_t mid = (low + high + 1) / 2;
        if (entries[mid].tileId <= tileId)
            low = mid;
        else
            high = mid - 1;
    }
    return &entries[low];
}

/**
 * @brief Resolve a tile to its byte range inside the archive.
 *
 * @details The root directory either points at the tile or at the leaf that
 *          covers it; the leaf is decompressed on first use and kept until
 *          another range is requested.
 *
 * @param tileX  Tile column.
 * @param tileY  Tile row.
 * @param zoom   Zoom level.
 * @param offset Output: absolute offset of the compressed tile.
 * @param length Output: compressed length of the tile.
 * @return True when the tile exists.
 */
bool PmtilesReader::findTile(uint32_t tileX, uint32_t tileY, uint8_t zoom, uint64_t& offset, uint32_t& length)
{
    if (!opened)
    {
        errorText = "archive not open";
        return false;
    }

    const uint64_t tileId = tileIdFromZxy(zoom, tileX, tileY);
    const Entry* entry = lastAtOrBefore(rootEntries, tileId);
    if (!entry)
    {
        errorText = "tile not in archive";
        return false;
    }

    if (entry->runLength == 0)
    {
        if (!leafValid || leafFirstId != entry->tileId)
        {
            if (!readDirectory(leafOffset + entry->offset, entry->length, leafEntries))
                return false;
            leafFirstId = entry->tileId;
            leafValid = true;
        }
        entry = lastAtOrBefore(leafEntries, tileId);
        if (!entry || entry->runLength == 0)
        {
            errorText = "tile not in archive";
            return false;
        }
    }

    if (tileId >= entry->tileId + entry->runLength)
    {
        errorText = "tile not in archive";
        return false;
    }

    const uint64_t tileStart = tileOffset + entry->offset;
    if (tileStart + entry->length > PMTILES_MAX_ARCHIVE)
    {
        errorText = "archive beyond 2 GiB";
        return false;
    }

    offset = tileStart;
    length = entry->length;
    return true;
}

/**
 * @brief Read a compressed tile and inflate it into the caller buffer.
 *
 * @param offset      Absolute offset of the compressed tile.
 * @param length      Compressed length.
 * @param out         Output buffer.
 * @param outCapacity Capacity of the output buffer.
 * @param outSize     Output: inflated size.
 * @return True on success.
 */
bool PmtilesReader::readTile(uint64_t offset, uint32_t length, uint8_t* out, size_t outCapacity, size_t& outSize)
{
    outSize = 0;
    failure = Failure::Other;
    if (!opened || !out || length == 0)
        return false;
    if (!readAheadReady(offset, length))
    {
        if (!ensureCompressedBuffer(length))
            return false;
        if (storage.seekAndReadDirect(packFile, (long)offset, compressedBuffer, length) != length)
        {
            errorText = "tile read failed";
            return false;
        }
    }
    const size_t inflatedAhead = (out == inflateAheadTarget) ? inflateAheadSize : 0;
    readAheadLength = 0;
    inflateAheadSize = 0;
    if (tileCompression == PMTILES_COMP_NONE)
    {
        if (length > outCapacity)
        {
            failure = Failure::TileDoesNotFit;
            errorText = "tile does not fit";
            return false;
        }
        memcpy(out, compressedBuffer, length);
        outSize = length;
        return true;
    }

    if (inflatedAhead > 0)
    {
        failure = Failure::None;
        outSize = inflatedAhead;
        return true;
    }
    return gunzip(compressedBuffer, length, out, outCapacity, outSize);
}

/**
 * @brief Reads from the SD the tile startReadAhead() asked for.
 *
 * @param argument Unused.
 */
void PmtilesReader::readAheadJob(void* argument)
{
    readAheadOk = storage.seekAndReadDirect(readAheadFile, (long)readAheadOffset, compressedBuffer,
                                            readAheadRequest) >= readAheadLength;
}

/**
 * @brief Inflates the tile the previous job read.
 *
 * @details A tile that does not fit, or fails, is left to readTile(), which grows the buffer or reports the reason.
 *
 * @param argument Unused.
 */
void PmtilesReader::inflateAheadJob(void* argument)
{
    size_t size = 0;
    if (readAheadOk && gzipSize(compressedBuffer, readAheadLength) <= inflateAheadCapacity &&
        !gunzip(compressedBuffer, readAheadLength, inflateAheadTarget, inflateAheadCapacity, size))
        size = 0;
    inflateAheadSize = size;
}

/**
 * @brief Starts reading a tile into the compressed buffer while the caller works on the previous one.
 *
 * @details The previous tile has to be inflated already. Asks for whole sectors, so the end of the tile comes in
 *          the same SD command. Does nothing when memory is short: readTile() then reads the tile itself.
 *
 * @param offset Absolute offset of the compressed tile.
 * @param length Compressed length.
 */
void PmtilesReader::startReadAhead(uint64_t offset, uint32_t length)
{
    dropReadAhead();
    if (!isOpen() || length == 0)
        return;

    const size_t skip = (size_t)(offset % SD_SECTOR_BYTES);
    const size_t sectors = (skip + length + SD_SECTOR_BYTES - 1) / SD_SECTOR_BYTES;
    const size_t request = sectors * SD_SECTOR_BYTES - skip;
    if (compressedCapacity < request)
    {
        if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < request * 2 + READ_AHEAD_SPARE_BYTES)
            return;
        if (!ensureCompressedBuffer(request))
            return;
    }

    readAheadFile = packFile;
    readAheadOffset = offset;
    readAheadLength = length;
    readAheadRequest = request;
    readAheadOk = false;
    inflateAheadAsked = false;
    if (!TileWorker::post(readAheadJob, nullptr))
        readAheadLength = 0;
}

/**
 * @brief Inflates the tile being read ahead, once its read ends, while the caller paints.
 *
 * @details Does nothing without a read ahead. The caller leaves the buffer alone until the next call that takes a
 *          tile, changes the archive or releases the buffers: all of them wait for this one.
 *
 * @param out         Buffer the next readTile() will ask for.
 * @param outCapacity Capacity of that buffer.
 */
void PmtilesReader::startInflateAhead(uint8_t* out, size_t outCapacity)
{
    if (readAheadLength == 0 || inflateAheadAsked || out == nullptr || tileCompression != PMTILES_COMP_GZIP)
        return;

    inflateAheadTarget = out;
    inflateAheadCapacity = outCapacity;
    inflateAheadAsked = TileWorker::post(inflateAheadJob, nullptr);
}

/**
 * @brief Waits for the work in flight and tells whether the compressed buffer holds a tile.
 *
 * @details For any other tile, the inflated one is forgotten too: its buffer is about to change.
 *
 * @param offset Absolute offset of the compressed tile.
 * @param length Compressed length.
 * @return True when that tile was read ahead and is in the buffer.
 */
bool PmtilesReader::readAheadReady(uint64_t offset, uint32_t length)
{
    TileWorker::wait();
    const bool ready = length != 0 && readAheadLength == length && readAheadOffset == offset && readAheadOk;
    if (!ready)
        inflateAheadSize = 0;
    return ready;
}

/**
 * @brief Waits for the work in flight and forgets its tile, before the buffer or the archive change.
 */
void PmtilesReader::dropReadAhead()
{
    readAheadReady(0, 0);
    readAheadLength = 0;
}

/**
 * @brief Take the compressed-tile buffer ahead of a pass, at a fixed capacity.
 *
 * @details A pass starts with a small tile, so a buffer sized per tile stays
 *          small and then fails on a low zoom tile once the arena has taken the
 *          heap. Taking it at a fixed capacity before the arena keeps the room it
 *          will need, and readTile only grows it for a tile beyond that.
 *
 * @param capacity Bytes to keep for the compressed tile.
 * @return True when the buffer is ready.
 */
bool PmtilesReader::reserveTileBuffer(size_t capacity)
{
    if (compressedBuffer && compressedCapacity >= capacity)
        return true;
    dropReadAhead();
    uint8_t* resized = static_cast<uint8_t*>(allocPsramFirst(capacity));
    if (!resized)
        return false;
    if (compressedBuffer)
        heap_caps_free(compressedBuffer);
    compressedBuffer = resized;
    compressedCapacity = capacity;
    return true;
}

/**
 * @brief Ensure the compressed-tile working buffer can hold a given length.
 *
 * @param bytes Required capacity.
 * @return True when the buffer is ready.
 */
bool PmtilesReader::ensureCompressedBuffer(size_t bytes)
{
    if (compressedBuffer && compressedCapacity >= bytes)
        return true;
    dropReadAhead();
    size_t capacity = bytes + (bytes / 4) + 1024;
    uint8_t* resized = static_cast<uint8_t*>(allocPsramFirst(capacity));
    if (!resized)
    {
        // A low zoom tile asks for several hundred KB, so the size is worth a line
        // of its own: the caller only echoes the reason.
        ESP_LOGE(TAG, "no memory for the compressed buffer (%u B)", (unsigned)capacity);
        failure = Failure::Other;
        errorText = "no memory for the compressed buffer";
        return false;
    }
    if (compressedBuffer)
        heap_caps_free(compressedBuffer);
    compressedBuffer = resized;
    compressedCapacity = capacity;
    return true;
}

/**
 * @brief Ensure the directory inflate buffer is allocated.
 *
 * @param bytes Required capacity.
 * @return True when the buffer is ready.
 */
bool PmtilesReader::ensureInflateBuffer(size_t bytes)
{
    if (inflateBuffer && inflateCapacity >= bytes)
        return true;
    uint8_t* resized = static_cast<uint8_t*>(allocPsramFirst(bytes));
    if (!resized)
    {
        errorText = "no memory for the directory buffer";
        return false;
    }
    if (inflateBuffer)
        heap_caps_free(inflateBuffer);
    inflateBuffer = resized;
    inflateCapacity = bytes;
    return true;
}

/**
 * @brief Release the working buffers and the inflate state.
 *
 * @details The archive stays open: the next directory or tile read allocates
 *          them again on demand.
 */
void PmtilesReader::releaseBuffers()
{
    dropReadAhead();
    if (compressedBuffer)
        heap_caps_free(compressedBuffer);
    compressedBuffer = nullptr;
    compressedCapacity = 0;

    if (inflateBuffer)
        heap_caps_free(inflateBuffer);
    inflateBuffer = nullptr;
    inflateCapacity = 0;

    if (inflateState)
        heap_caps_free(inflateState);
    inflateState = nullptr;
}
