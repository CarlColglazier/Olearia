#pragma once

#include <cstddef>
#include <cstdint>

namespace olearia
{

/**
 * @brief Standard IEEE 802.3 CRC-32 matching Python zlib.crc32().
 */
inline uint32_t ComputeCrc32(const uint8_t* data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for(size_t i = 0; i < len; i++)
    {
        crc ^= static_cast<uint32_t>(data[i]);
        for(int bit = 0; bit < 8; bit++)
        {
            const uint32_t mask = -(crc & 1u);
            crc                 = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

} // namespace olearia
