/**
 * @file lvglSwapBlend.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL blend hooks: byte-swapped map image and half opacity fills
 * @version 0.4.0
 * @date 2026-12
 */

#include <stdint.h>
#include "lvgl.h"

static constexpr int HALF_OPA = 128;

/**
 * @brief Averages two RGB565 pixel pairs channel by channel, rounding down.
 *
 * @details Gives the same value as lv_color_16_16_mix() at half opacity.
 *
 * @param under Destination pixels.
 * @param color Colour repeated in both halves.
 * @return Mixed pixels.
 */
static inline uint32_t halfMix(uint32_t under, uint32_t color)
{
    return (under & color) + (((under ^ color) & 0xf7def7deu) >> 1);
}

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
    return LV_RESULT_OK;
}

/**
 * @brief Swaps the bytes of both pixels of a word.
 *
 * @param pixels Two RGB565 pixels.
 * @return Byte-swapped pixels.
 */
static inline uint32_t swapPair(uint32_t pixels)
{
    return ((pixels & 0xff00ff00u) >> 8) | ((pixels & 0x00ff00ffu) << 8);
}

/**
 * @brief Averages framebuffer pixels with a native colour, whatever order the framebuffer holds.
 *
 * @param under Destination pixels.
 * @param color Native colour repeated in both halves.
 * @return Mixed pixels, in the order of the framebuffer.
 */
template <bool Swapped>
static inline uint32_t halfOver(uint32_t under, uint32_t color)
{
    if (Swapped)
        return swapPair(halfMix(swapPair(under), color));
    return halfMix(under, color);
}

/**
 * @brief Mixes one framebuffer pixel with a native colour at any coverage.
 *
 * @param under Destination pixel.
 * @param color Native colour.
 * @param mix Coverage of the colour.
 * @return Mixed pixel, in the order of the framebuffer.
 */
template <bool Swapped>
static inline uint16_t maskOver(uint16_t under, uint16_t color, uint8_t mix)
{
    if (Swapped)
        return (uint16_t)swapPair(lv_color_16_16_mix(color, (uint16_t)swapPair(under), mix));
    return lv_color_16_16_mix(color, under, mix);
}

/**
 * @brief Fills a rectangle of an RGB565 buffer at half opacity.
 *
 * @param dest Destination buffer.
 * @param destStride Destination row stride in bytes.
 * @param width Pixels per row.
 * @param height Rows.
 * @param color RGB565 fill colour.
 * @param opa Fill opacity.
 * @return LV_RESULT_INVALID at any other opacity, so that LVGL blends it.
 */
template <bool Swapped>
static int blendHalf(void * dest, int destStride, int width, int height, int color, int opa)
{
    if (opa != HALF_OPA)
        return LV_RESULT_INVALID;

    const uint32_t color32 = (uint32_t)color | ((uint32_t)color << 16);
    uint8_t * destRow = static_cast<uint8_t *>(dest);

    for (int32_t y = 0; y < height; y++)
    {
        uint16_t * dest16 = reinterpret_cast<uint16_t *>(destRow);
        int32_t count = width;

        if (((uintptr_t)dest16 & 2u) != 0 && count > 0)
        {
            *dest16 = (uint16_t)halfOver<Swapped>(*dest16, (uint16_t)color);
            dest16++;
            count--;
        }

        uint32_t * dest32 = reinterpret_cast<uint32_t *>(dest16);
        for (int32_t pairs = count / 2; pairs > 0; pairs--)
        {
            *dest32 = halfOver<Swapped>(*dest32, color32);
            dest32++;
        }

        if ((count & 1) != 0)
        {
            dest16 = reinterpret_cast<uint16_t *>(dest32);
            *dest16 = (uint16_t)halfOver<Swapped>(*dest16, (uint16_t)color);
        }
        destRow += destStride;
    }
    return LV_RESULT_OK;
}

/**
 * @brief Fills the masked rows of a half opacity rectangle, as its rounded corners need.
 *
 * @details LVGL draws those rows with the opacity already in the mask. A row is taken only when its middle
 *          is at half opacity; the output matches LVGL's for any mask value.
 *
 * @param dest Destination buffer.
 * @param destStride Destination row stride in bytes.
 * @param mask Coverage per pixel.
 * @param maskStride Mask row stride in bytes.
 * @param width Pixels per row.
 * @param height Rows.
 * @param color RGB565 fill colour.
 * @return LV_RESULT_INVALID for other masks, so that LVGL blends them.
 */
template <bool Swapped>
static int blendHalfMasked(void * dest, int destStride, const void * mask, int maskStride,
                           int width, int height, int color)
{
    const uint8_t * maskRow = static_cast<const uint8_t *>(mask);
    if (width <= 0 || maskRow[width / 2] != HALF_OPA)
        return LV_RESULT_INVALID;

    const uint16_t color16 = (uint16_t)color;
    const uint32_t color32 = (uint32_t)color16 | ((uint32_t)color16 << 16);
    uint8_t * destRow = static_cast<uint8_t *>(dest);

    for (int32_t y = 0; y < height; y++)
    {
        uint16_t * dest16 = reinterpret_cast<uint16_t *>(destRow);
        int32_t x = 0;

        while (x < width)
        {
            if (((uintptr_t)(dest16 + x) & 2u) == 0 && x + 1 < width && maskRow[x] == HALF_OPA
                && maskRow[x + 1] == HALF_OPA)
            {
                uint32_t * dest32 = reinterpret_cast<uint32_t *>(dest16 + x);
                *dest32 = halfOver<Swapped>(*dest32, color32);
                x += 2;
                continue;
            }
            if (maskRow[x] == HALF_OPA)
                dest16[x] = (uint16_t)halfOver<Swapped>(dest16[x], color16);
            else
                dest16[x] = maskOver<Swapped>(dest16[x], color16, maskRow[x]);
            x++;
        }
        destRow += destStride;
        maskRow += maskStride;
    }
    return LV_RESULT_OK;
}

/** @brief Half opacity fill of a native RGB565 buffer; see blendHalf(). */
extern "C" int icenavBlendHalf(void * dest, int destStride, int width, int height, int color, int opa)
{
    return blendHalf<false>(dest, destStride, width, height, color, opa);
}

/** @brief Half opacity fill of a byte-swapped RGB565 buffer; see blendHalf(). */
extern "C" int icenavBlendHalfSwapped(void * dest, int destStride, int width, int height, int color, int opa)
{
    return blendHalf<true>(dest, destStride, width, height, color, opa);
}

/** @brief Masked half opacity fill of a native RGB565 buffer; see blendHalfMasked(). */
extern "C" int icenavBlendHalfMasked(void * dest, int destStride, const void * mask, int maskStride,
                                     int width, int height, int color)
{
    return blendHalfMasked<false>(dest, destStride, mask, maskStride, width, height, color);
}

/** @brief Masked half opacity fill of a byte-swapped RGB565 buffer; see blendHalfMasked(). */
extern "C" int icenavBlendHalfMaskedSwapped(void * dest, int destStride, const void * mask, int maskStride,
                                            int width, int height, int color)
{
    return blendHalfMasked<true>(dest, destStride, mask, maskStride, width, height, color);
}
