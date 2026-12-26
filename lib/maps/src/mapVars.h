/**
 * @file mapVars.h
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Maps variables and structures
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

inline constexpr const char *mapRenderFolder = "/sdcard/MAP/%u/%u/%u.png"; /**< Render Maps file folder */
inline constexpr const char *mapVectorFolder = "/sdcard/NAVMAP/Z%u.nav";  /**< Vector Maps file folder */
inline constexpr const char *pmtilesFolder   = "/sdcard/PMTILES/Z%u.pmtiles"; /**< Optional PMTiles base map folder */
inline constexpr const char *noMapFile       = "/spiffs/gfx/NOMAP.png";   /**< No map image file */
inline constexpr const char *map_scale[]     = {"5000 Km", "2500 Km", "1500 Km",
                                                 "700 Km", "350 Km", "150 Km",
                                                 "100 Km", "40 Km", "20 Km",
                                                 "10 Km", "5 Km", "2,5 Km",
                                                 "1,5 Km", "700 m", "350 m",
                                                 "150 m", "80 m", "40 m",
                                                 "20 m", "10 m"
                                                }; /**< Scale label for map */

/** Tile enqueue order of a 3x3 grid: corners first, then edges, center last. */
static constexpr int8_t GRID_SPIRAL_ORDER[9][2] =
    {{0,0},{2,0},{0,2},{2,2},{0,1},{1,0},{2,1},{1,2},{1,1}};