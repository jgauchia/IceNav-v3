/**
 * @file dirCache.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Cache of the SD directories for the files that are searched one after another
 * @version 0.3.3
 * @date 2026-12
 */

#pragma once

#include <cstdint>
#include "sdmmc_cmd.h"

/**
 * @brief Keeps in memory the directory sectors FatFs goes through to find a file.
 *
 * @details Sits between FatFs and the driver of the card. Only the searches between beginSearch() and endSearch() read
 *          from it; every write goes straight to the card and drops what it changes.
 */
class DirCache
{
public:
    static void attach(sdmmc_card_t* card);
    static void detach();
    static void beginSearch();
    static void endSearch();
    static void release();
};
