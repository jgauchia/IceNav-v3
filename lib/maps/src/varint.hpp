/**
 * @file varint.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Unsigned LEB128 varint reader shared by the PMTiles reader and the MVT decoder
 * @version 0.3.3
 * @date 2026-12
 */

#pragma once

#include <cstdint>

/**
 * @brief Read an unsigned LEB128 varint from a memory buffer.
 *
 * @param p     Cursor, advanced past the varint.
 * @param end   End of the buffer.
 * @param value Output value.
 * @return True when a complete varint was read.
 */
inline bool readVarint(const uint8_t*& p, const uint8_t* end, uint64_t& value)
{
    uint64_t result = 0;
    int shift = 0;
    while (p < end && shift < 64)
    {
        const uint8_t byte = *p++;
        result |= (uint64_t)(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0)
        {
            value = result;
            return true;
        }
        shift += 7;
    }
    return false;
}
