/**
 * @file varint.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Varint readers shared by the map engine, its sources and the PMTiles reader
 * @version 0.4.0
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

/**
 * @brief Read the raw value of a varint of up to five bytes; no zigzag decoding.
 *
 * @param p   Cursor, advanced past the varint.
 * @param end End of the buffer.
 * @param out Output value.
 * @return True when a complete varint was read.
 */
template <typename Byte, typename Value>
inline bool readVarint32(Byte*& p, const uint8_t* end, Value& out)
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

/**
 * @brief Decode a zigzag-encoded value.
 *
 * @param n Encoded value.
 * @return Signed value.
 */
inline int32_t decodeZigZag(int32_t n)
{
    return (n >> 1) ^ -(n & 1);
}
