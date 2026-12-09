/**
 * @file lvglSwapBlend.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Single-pass blend of the byte-swapped map image
 * @version 0.3.3
 * @date 2026-12
 */

#include <stdint.h>
#include "lvgl.h"
#include "esp_timer.h"

volatile uint32_t spikeSwapCalls = 0;
volatile uint32_t spikeSwapUs = 0;

/**
 * @brief Copies a byte-swapped RGB565 image into an RGB565 buffer, swapping while it copies.
 *
 * @details LVGL copies each row and then swaps it in place, reading the PSRAM destination back.
 *          Here each word is read once and written once. Strides are in bytes.
 *
 * @param dest Destination buffer.
 * @param destStride Destination row stride in bytes.
 * @param src Source image.
 * @param srcStride Source row stride in bytes.
 * @param width Pixels per row.
 * @param height Rows.
 * @return LV_RESULT_OK, the blend is always done here.
 */
extern "C" int icenavBlendSwapped(void * dest, int destStride, const void * src, int srcStride,
                                  int width, int height)
{
    const int64_t spikeStartUs = esp_timer_get_time();
    uint8_t * destRow = static_cast<uint8_t *>(dest);
    const uint8_t * srcRow = static_cast<const uint8_t *>(src);

    for (int32_t y = 0; y < height; y++)
    {
        uint16_t * dest16 = reinterpret_cast<uint16_t *>(destRow);
        const uint16_t * src16 = reinterpret_cast<const uint16_t *>(srcRow);
        int32_t count = width;

        if ((((uintptr_t)dest16 ^ (uintptr_t)src16) & 2u) == 0)
        {
            if (((uintptr_t)dest16 & 2u) != 0 && count > 0)
            {
                *dest16++ = (uint16_t)((*src16 >> 8) | (*src16 << 8));
                src16++;
                count--;
            }

            uint32_t * dest32 = reinterpret_cast<uint32_t *>(dest16);
            const uint32_t * src32 = reinterpret_cast<const uint32_t *>(src16);
            int32_t pairs = count / 2;

            while (pairs >= 4)
            {
                dest32[0] = ((src32[0] & 0xff00ff00u) >> 8) | ((src32[0] & 0x00ff00ffu) << 8);
                dest32[1] = ((src32[1] & 0xff00ff00u) >> 8) | ((src32[1] & 0x00ff00ffu) << 8);
                dest32[2] = ((src32[2] & 0xff00ff00u) >> 8) | ((src32[2] & 0x00ff00ffu) << 8);
                dest32[3] = ((src32[3] & 0xff00ff00u) >> 8) | ((src32[3] & 0x00ff00ffu) << 8);
                dest32 += 4;
                src32 += 4;
                pairs -= 4;
            }
            while (pairs > 0)
            {
                *dest32 = ((*src32 & 0xff00ff00u) >> 8) | ((*src32 & 0x00ff00ffu) << 8);
                dest32++;
                src32++;
                pairs--;
            }

            dest16 = reinterpret_cast<uint16_t *>(dest32);
            src16 = reinterpret_cast<const uint16_t *>(src32);
            count &= 1;
        }

        for (int32_t i = 0; i < count; i++)
            dest16[i] = (uint16_t)((src16[i] >> 8) | (src16[i] << 8));

        destRow += destStride;
        srcRow += srcStride;
    }
    spikeSwapUs += (uint32_t)(esp_timer_get_time() - spikeStartUs);
    spikeSwapCalls++;
    return LV_RESULT_OK;
}
