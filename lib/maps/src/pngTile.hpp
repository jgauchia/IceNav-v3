/**
 * @file pngTile.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  PNG map tile: read from the SD in one go and decoded from memory
 * @version 0.3.3
 * @date 2026-12
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include "mapCanvas.hpp"

/**
 * @brief Draws the PNG tiles of the raster map.
 *
 * @details Called with the map mutex held: the buffers, the worker and the decoder of LovyanGFX are shared.
 */
class PngTile
{
public:
    static void load(const char* path);
    static void startReadAhead(const char* path);
    static bool draw(MapCanvas& canvas, const char* path);
    static void releaseBuffers();

private:
    /// What is known of a file after trying to read it.
    enum class FileState : uint8_t
    {
        Unread,
        Ready,
        Missing
    };

    /// A file in memory, or on its way to it.
    struct TileFile
    {
        char path[64];
        uint8_t* buffer;
        size_t size;
        FileState state;
    };

    static void readFile(TileFile& file);
    static void readAheadJob(void* argument);
    static bool prepare(TileFile& file, const char* path);

    static TileFile current;
    static TileFile next;
};
