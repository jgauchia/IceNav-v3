/**
 * @file pngTile.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  PNG map tile: read from the SD in one go and decoded from memory
 * @version 0.3.3
 * @date 2026-12
 */

#include "pngTile.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <utility>
#include <lgfx/utility/lgfx_miniz.h>

#include "esp_heap_caps.h"
#include "storage.hpp"
#include "tileWorker.hpp"

/// Largest file read in one go; a bigger one is read in pieces, straight from the SD.
static constexpr size_t FILE_CAPACITY = 65536;
static constexpr uint32_t TILE_SIDE = 256;
/// Signature and IHDR chunk, with its CRC.
static constexpr size_t PNG_HEADER_BYTES = 33;
/// Bytes LovyanGFX hands to its inflator at a time.
static constexpr size_t LIBRARY_READ_BYTES = 512;
static constexpr uint32_t CHUNK_PLTE = 0x504C5445;
static constexpr uint32_t CHUNK_IDAT = 0x49444154;
static constexpr uint32_t CHUNK_IEND = 0x49454E44;
static constexpr uint32_t CHUNK_TRNS = 0x74524E53;

/// Working memory of the decoder, in PSRAM: the rows of a tile of 8 bits, each one after its filter byte.
struct Decoder
{
    lgfx_tinfl_decompressor inflator;
    uint8_t rows[(TILE_SIDE + 1) * TILE_SIDE];
};

static Decoder* decoder = nullptr;

PngTile::TileFile PngTile::current = {};
PngTile::TileFile PngTile::next = {};

/**
 * @brief Reader over a file in memory for LovyanGFX.
 *
 * @details A damaged file can ask to skip past its end: the position never leaves the buffer.
 */
struct MemoryFile : public lgfx::DataWrapper
{
    const uint8_t* data;
    size_t size;
    size_t position = 0;

    MemoryFile(const uint8_t* fileData, size_t fileSize) : data(fileData), size(fileSize) {}

    int read(uint8_t* buffer, uint32_t length) override
    {
        const size_t count = std::min((size_t)length, size - position);
        memcpy(buffer, data + position, count);
        position += count;
        return (int)count;
    }

    void skip(int32_t offset) override
    {
        // A chunk length over 2 GiB arrives as a negative offset.
        position += std::min((size_t)(uint32_t)offset, size - position);
    }

    bool seek(uint32_t offset) override
    {
        position = std::min((size_t)offset, size);
        return true;
    }

    void close() override {}

    int32_t tell() override
    {
        return (int32_t)position;
    }
};

/**
 * @brief Reads a big-endian 32-bit number.
 *
 * @param bytes First of its four bytes.
 * @return The number.
 */
static uint32_t readBe32(const uint8_t* bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
}

/**
 * @brief Paints the inflated rows with the colours of the palette.
 *
 * @details Never inlined: its table would stay in the stack while LovyanGFX draws.
 *
 * @param palette PLTE data, three bytes per colour.
 * @param colours Colours in the palette.
 * @param depth   Bits per pixel: 1, 4 or 8.
 * @param pixels  Tile to paint, RGB565 in framebuffer byte order.
 */
static __attribute__((noinline)) void paintRows(const uint8_t* palette, uint32_t colours, uint32_t depth, uint16_t* pixels)
{
    uint16_t lookup[256];
    memset(lookup, 0xFF, sizeof(lookup));
    for (uint32_t i = 0; i < colours; i++)
    {
        const uint8_t* rgb = palette + i * 3;
        const uint16_t colour = (uint16_t)(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
        lookup[i] = (uint16_t)((colour >> 8) | (colour << 8));
    }

    const size_t rowBytes = TILE_SIDE * depth / 8 + 1;
    const uint32_t mask = (1u << depth) - 1;
    for (uint32_t y = 0; y < TILE_SIDE; y++)
    {
        const uint8_t* in = decoder->rows + y * rowBytes + 1;
        uint16_t* out = pixels + y * TILE_SIDE;
        if (depth == 8)
        {
            for (uint32_t x = 0; x < TILE_SIDE; x++)
                out[x] = lookup[in[x]];
            continue;
        }
        for (uint32_t x = 0; x < TILE_SIDE; x++)
        {
            const uint32_t bit = x * depth;
            out[x] = lookup[(in[bit >> 3] >> (8 - depth - (bit & 7))) & mask];
        }
    }
}

/**
 * @brief Decodes a palette tile of 1, 4 or 8 bits, unfiltered, opaque and not interlaced.
 *
 * @details Nothing is painted unless the whole file is sound.
 *
 * @param file   File in memory.
 * @param size   Size of the file.
 * @param pixels Tile to paint.
 * @return False when the file is of any other kind or it is damaged.
 */
static bool drawPaletteTile(const uint8_t* file, size_t size, uint16_t* pixels)
{
    static const uint8_t HEAD[24] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13,
                                     'I', 'H', 'D', 'R', 0, 0, 1, 0, 0, 0, 1, 0};
    if (size < PNG_HEADER_BYTES || memcmp(file, HEAD, sizeof(HEAD)) != 0)
        return false;
    const uint32_t depth = file[24];
    if (depth != 1 && depth != 4 && depth != 8)
        return false;
    // Palette colour, and no interlacing.
    if (file[25] != 3 || file[26] != 0 || file[27] != 0 || file[28] != 0)
        return false;

    const size_t rowBytes = TILE_SIDE * depth / 8 + 1;
    const size_t tileBytes = rowBytes * TILE_SIDE;
    const uint8_t* palette = nullptr;
    uint32_t colours = 0;
    size_t produced = 0;
    size_t position = PNG_HEADER_BYTES;
    lgfx_tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
    lgfx_tinfl_init(&decoder->inflator);
    for (;;)
    {
        if (size - position < 12)
            return false;
        const uint32_t length = readBe32(file + position);
        const uint32_t type = readBe32(file + position + 4);
        const uint8_t* data = file + position + 8;
        if (length > size - position - 12)
            return false;
        position += (size_t)length + 12;

        if (type == CHUNK_IEND)
            break;
        if (type == CHUNK_TRNS)
            return false;
        if (type == CHUNK_PLTE)
        {
            if (palette != nullptr || length == 0 || length % 3 != 0 || length / 3 > (1u << depth))
                return false;
            palette = data;
            colours = length / 3;
        }
        else if (type == CHUNK_IDAT)
        {
            if (palette == nullptr || length == 0 || status == TINFL_STATUS_DONE)
                return false;
            size_t used = length;
            size_t made = tileBytes - produced;
            status = lgfx_tinfl_decompress(&decoder->inflator, data, &used, decoder->rows, decoder->rows + produced, &made,
                                           TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT |
                                               TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            produced += made;
            if (used != length || (status != TINFL_STATUS_DONE && status != TINFL_STATUS_NEEDS_MORE_INPUT))
                return false;
        }
    }
    if (status != TINFL_STATUS_DONE || produced != tileBytes)
        return false;
    for (uint32_t y = 0; y < TILE_SIDE; y++)
    {
        if (decoder->rows[y * rowBytes] != 0)
            return false;
    }

    paintRows(palette, colours, depth, pixels);
    return true;
}

/**
 * @brief Tells whether LovyanGFX would never return from a file.
 *
 * @details Its loop does not end when the compressed data stops before its IDAT chunks do, or never stops. The calls
 *          to the inflator are the same ones it makes, so both stop at the same byte.
 *
 * @param file File in memory.
 * @param size Size of the file.
 * @return True when the file must not reach LovyanGFX.
 */
static bool hangsLibrary(const uint8_t* file, size_t size)
{
    size_t position = PNG_HEADER_BYTES;
    size_t windowPosition = 0;
    lgfx_tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
    lgfx_tinfl_init(&decoder->inflator);
    while (position < size && size - position >= 8)
    {
        const uint32_t length = readBe32(file + position);
        const uint32_t type = readBe32(file + position + 4);
        position += 8;
        if (type == CHUNK_IEND)
            return false;
        // LovyanGFX inflates a chunk cut by the end of the file too.
        const size_t available = std::min((size_t)length, size - position);
        size_t inflated = 0;
        while (type == CHUNK_IDAT && inflated < available)
        {
            if (status == TINFL_STATUS_DONE)
                return true;
            size_t used = std::min(available - inflated, LIBRARY_READ_BYTES - inflated % LIBRARY_READ_BYTES);
            size_t made = TINFL_LZ_DICT_SIZE - windowPosition;
            status = lgfx_tinfl_decompress(&decoder->inflator, file + position + inflated, &used, decoder->rows,
                                           decoder->rows + windowPosition, &made,
                                           TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT);
            if (status < TINFL_STATUS_DONE)
                return false;
            // A damaged table that makes data out of nothing: no sound one fills the window without reading.
            if (used == 0 && made == TINFL_LZ_DICT_SIZE)
                return true;
            inflated += used;
            windowPosition = (windowPosition + made) % TINFL_LZ_DICT_SIZE;
        }
        // The next chunk starts after the CRC of this one.
        if (available < length || size - position - available < 4)
            return false;
        position += available + 4;
    }
    return false;
}

/**
 * @brief Sets the file to read and takes its buffer from PSRAM the first time.
 *
 * @param file File to prepare, not being read.
 * @param path Path of the tile.
 * @return False when there is no memory or the path is too long.
 */
bool PngTile::prepare(TileFile& file, const char* path)
{
    file.state = FileState::Unread;
    file.size = 0;
    file.path[0] = '\0';
    if (strlen(path) >= sizeof(file.path))
        return false;
    if (file.buffer == nullptr)
        file.buffer = static_cast<uint8_t*>(heap_caps_malloc(FILE_CAPACITY, MALLOC_CAP_SPIRAM));
    if (file.buffer == nullptr)
        return false;
    strcpy(file.path, path);
    return true;
}

/**
 * @brief Reads a prepared file whole.
 *
 * @details It stays unread when it does not fit or the SD fails.
 *
 * @param file File to read.
 */
void PngTile::readFile(TileFile& file)
{
    errno = 0;
    FILE* handle = storage.openCached(file.path);
    if (handle == nullptr && errno == ENOENT)
        file.state = FileState::Missing;
    if (handle == nullptr)
        return;

    file.size = storage.readDirect(handle, file.buffer, FILE_CAPACITY);
    if (file.size > 0 && file.size < FILE_CAPACITY)
        file.state = FileState::Ready;
    storage.close(handle);
}

/**
 * @brief Reads from the worker the tile startReadAhead() asked for.
 *
 * @param argument File to read, a TileFile.
 */
void PngTile::readAheadJob(void* argument)
{
    readFile(*static_cast<TileFile*>(argument));
}

/**
 * @brief Brings a tile to memory: the one read ahead, or straight from the SD.
 *
 * @param path Path of the tile that draw() gets next.
 */
void PngTile::load(const char* path)
{
    if (next.path[0] != '\0' && strcmp(next.path, path) == 0)
    {
        TileWorker::wait();
        std::swap(current, next);
        next.path[0] = '\0';
        if (current.state != FileState::Unread)
            return;
    }

    if (prepare(current, path))
        readFile(current);
}

/**
 * @brief Starts reading a tile while the caller decodes the one it has loaded.
 *
 * @details Nothing to cancel when the view changes: the file is only used for its own path.
 *
 * @param path Path of the tile.
 */
void PngTile::startReadAhead(const char* path)
{
    if (next.path[0] != '\0' && strcmp(next.path, path) == 0)
        return;

    TileWorker::wait();
    if (prepare(next, path) && !TileWorker::post(readAheadJob, &next))
        next.path[0] = '\0';
}

/**
 * @brief Gives the buffers back: only the PNG map uses them.
 */
void PngTile::releaseBuffers()
{
    if (current.buffer == nullptr && next.buffer == nullptr)
        return;

    TileWorker::wait();
    heap_caps_free(decoder);
    heap_caps_free(current.buffer);
    heap_caps_free(next.buffer);
    storage.releaseDirCache();
    decoder = nullptr;
    current = {};
    next = {};
}

/**
 * @brief Draws the loaded PNG tile at the origin of a canvas.
 *
 * @details The usual palette tiles are decoded here; any other PNG goes to LovyanGFX.
 *
 * @param canvas 256 px RGB565 canvas over the pixels of the tile.
 * @param path   Path load() was given.
 * @return False when the SD does not have it or it is damaged.
 */
bool PngTile::draw(MapCanvas& canvas, const char* path)
{
    if (current.state == FileState::Missing)
        return false;
    if (current.state == FileState::Ready)
    {
        if (decoder == nullptr)
            decoder = static_cast<Decoder*>(heap_caps_malloc(sizeof(Decoder), MALLOC_CAP_SPIRAM));
        if (decoder != nullptr)
        {
            if (drawPaletteTile(current.buffer, current.size, static_cast<uint16_t*>(canvas.getBuffer())))
                return true;
            if (hangsLibrary(current.buffer, current.size))
                return false;
        }
        MemoryFile file(current.buffer, current.size);
        return canvas.drawPng(static_cast<lgfx::DataWrapper*>(&file), 0, 0);
    }
    return canvas.drawPngFile(path, 0, 0);
}
