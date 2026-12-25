/**
 * @file displayS3.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief ESP32-S3 display implementation (LovyanGFX)
 * @version 0.4.0
 * @date 2026-12
 */

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3

#include "display.hpp"
#include "mapCanvas.hpp"
#include "tft.hpp"
#include "panelSelect.hpp"

#include <string.h>

#ifdef T4_S3
#include "LILYGO_T4_S3.hpp"
#endif

#ifdef PANEL_SWAPPED_RENDER
static constexpr bool FLUSH_SWAPS_BYTES = false;
#else
static constexpr bool FLUSH_SWAPS_BYTES = true;
#endif

/**
 * @class DisplayS3
 * @brief Layer-0 display implementation for ESP32-S3 boards over LovyanGFX.
 *
 * @details Wraps the existing global tft object and its helpers. The flush path
 *          starts the DMA transfer and returns; LVGL waits for the previous
 *          transfer through waitFlushDone() before reusing a draw buffer,
 *          overlapping rasterisation with the in-flight DMA.
 */
class DisplayS3 : public IDisplay
{
public:
    /**
     * @brief Initializes the panel.
     */
    void init() override
    {
        initTFT();
    }

    /**
     * @brief Display width in the current rotation.
     *
     * @return Width in pixels.
     */
    uint16_t width() const override
    {
        return tft.width();
    }

    /**
     * @brief Display height in the current rotation.
     *
     * @return Height in pixels.
     */
    uint16_t height() const override
    {
        return tft.height();
    }

    /**
     * @brief Sets the backlight level.
     *
     * @param value Brightness value.
     */
    void setBrightness(uint8_t value) override
    {
        tft.setBrightness(value);
    }

    /**
     * @brief Sets the panel rotation.
     *
     * @param rotation Rotation index.
     */
    void setRotation(uint8_t rotation) override
    {
        tft.setRotation(rotation);
    }

    /**
     * @brief Fills the whole screen with one color.
     *
     * @param color Fill color.
     */
    void clear(uint32_t color) override
    {
        tft.fillScreen(color);
    }

    /**
     * @brief Wakes the display and restores the backlight.
     *
     * @param brightness Brightness to restore.
     */
    void sleepOn(uint8_t brightness) override
    {
        tftOn(brightness);
    }

    /**
     * @brief Turns the display off before sleeping.
     */
    void sleepOff() override
    {
        tftOff();
    }

    /**
     * @brief Sends a rendered area to the panel and copies it to the capture buffer when one is set.
     *
     * @param area Area to update.
     * @param pixels Pixel data of the area.
     */
    void flush(const DisplayArea &area, uint16_t *pixels) override
    {
        uint32_t w = area.x2 - area.x1 + 1;
        uint32_t h = area.y2 - area.y1 + 1;
        tft.waitDMA();
        if (captureBuffer != nullptr)
        {
            // The capture holds native RGB565, whatever order the flushed pixels are in.
            for (uint32_t y = 0; y < h; ++y)
            {
                uint16_t *row = captureBuffer + (area.y1 + y) * captureWidth + area.x1;
                if (FLUSH_SWAPS_BYTES)
                    memcpy(row, pixels + y * w, w * sizeof(uint16_t));
                else
                    for (uint32_t x = 0; x < w; ++x)
                        row[x] = __builtin_bswap16(pixels[y * w + x]);
            }
        }
        #ifdef T4_S3
            tft.setAddrWindow(area.x1, area.y1, w, h);
            tft.pushPixelsDMA(pixels, w * h, true);
        #else
            tft.setSwapBytes(FLUSH_SWAPS_BYTES);
            #ifdef SPI_SHARED
                // Panel and SD share the bus: hold the transaction open until the transfer
                // ends, or the SD driver can retake the bus while the DMA tail is in flight.
                tft.startWrite();
                tft.setAddrWindow(area.x1, area.y1, w, h);
                tft.pushImageDMA(area.x1, area.y1, w, h, pixels);
                tft.waitDMA();
                tft.endWrite();
            #else
                tft.setAddrWindow(area.x1, area.y1, w, h);
                tft.pushImageDMA(area.x1, area.y1, w, h, pixels);
            #endif
            tft.setSwapBytes(false);
        #endif
    }

    /**
     * @brief Blocks until the pending transfer finishes.
     */
    void waitFlushDone() override
    {
        tft.waitDMA();
    }

    /**
     * @brief Starts copying every flushed area into a buffer.
     *
     * @param buffer Destination buffer.
     * @param width Buffer width in pixels.
     * @return Always true.
     */
    bool beginCapture(uint16_t *buffer, uint16_t width, uint16_t height) override
    {
        (void)height;
        captureBuffer = buffer;
        captureWidth = width;
        return true;
    }

    /**
     * @brief Stops the screen capture.
     */
    void endCapture() override
    {
        captureBuffer = nullptr;
        captureWidth = 0;
    }

private:
    uint16_t *captureBuffer = nullptr;
    uint16_t captureWidth = 0;
};

/**
 * @brief Provides the S3 display implementation as the Layer-1 .
 *
 * @return The S3 display implementation.
 */
IDisplay &display()
{
    static DisplayS3 instance;
    return instance;
}

/**
 * @brief Returns the global LovyanGFX device map canvases attach to.
 *
 * @details Lets the map renderer create canvases without referencing the board display object.
 *
 * @return The board display device.
 */
LovyanGFX *mapCanvasParent()
{
    return &tft;
}

#endif // CONFIG_IDF_TARGET_ESP32S3
