/**
 * @file displayP4.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief ESP32-P4 display implementation (LovyanGFX)
 * @version 0.3.3
 * @date 2026-10
 */

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4

#include "display.hpp"
#include "mapCanvas.hpp"
#include "tft.hpp"
#include "panelSelect.hpp"
#include "esp_log.h"

#include <string.h>

#ifdef PANEL_BUS_DSI
    #include <esp_lcd_panel_ops.h>
    #include "esp_heap_caps.h"
    static const char *TAG = "DISPLAY";
#endif

/**
 * @class DisplayP4
 * @brief Layer-0 display implementation for ESP32-P4 boards over LovyanGFX.
 *
 */
class DisplayP4 : public IDisplay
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
        #ifdef PANEL_BUS_DSI
            // ESP_LOGE is compiled out by CORE_DEBUG_LEVEL=0, ESP_LOG_LEVEL is runtime filtered.
            if (!static_cast<PANEL_TYPE *>(tft.getPanel())->resumeDpi())
                ESP_LOG_LEVEL(ESP_LOG_ERROR, TAG, "DSI panel resume failed");
        #endif
        tftOn(brightness);
    }

    /**
     * @brief Turns the display off before sleeping.
     */
    void sleepOff() override
    {
        tftOff();
        #ifdef PANEL_BUS_DSI
            // Deleting the panel frees the framebuffers, so the last flush must be complete.
            tft.waitDisplay();
            // The bridge fetches the framebuffer all the time, so light sleep needs it released.
            static_cast<PANEL_TYPE *>(tft.getPanel())->suspendDpi();
        #endif
    }

    /**
     * @brief Sends a rendered area to the panel and copies it to the capture buffer when one is set.
     *
     * @param area Area to update.
     * @param pixels Pixel data of the area.
     */
    void flush(const DisplayArea &area, uint16_t *pixels) override
    {
        #ifdef PANEL_BUS_DSI
            // LVGL renders into the non-scanning DPI framebuffer and presents
            // it at a frame boundary, avoiding a full-frame PSRAM copy.
            // area reflects the logical (post-rotation) dimensions.
            int32_t w = area.x2 - area.x1 + 1;
            int32_t h = area.y2 - area.y1 + 1;
            
            if (w == tft.height() && h == tft.width())
            {
                // Rotated 270 degrees (Logical is 800x480, physical is 480x800)
                // Persistent buffer reused across frames avoids 768 KB PSRAM churn per flush.
                uint32_t rotSize = (uint32_t)tft.width() * (uint32_t)tft.height() * 2;
                if (rotBufSize != rotSize)
                {
                    if (rotBuf != nullptr)
                        heap_caps_free(rotBuf);
                    rotBuf = (uint16_t*)heap_caps_malloc(rotSize, MALLOC_CAP_SPIRAM);
                    rotBufSize = (rotBuf != nullptr) ? rotSize : 0;
                }
                if (rotBuf != nullptr)
                {
                    for (int y = 0; y < h; y++)
                    {
                        for (int x = 0; x < w; x++)
                        {
                            int dstX = tft.width() - 1 - y;
                            int dstY = x;
                            rotBuf[dstX + dstY * tft.width()] = pixels[x + y * w];
                        }
                    }
                    esp_lcd_panel_draw_bitmap(static_cast<PANEL_TYPE *>(tft.getPanel())->panelHandle(), 0, 0, tft.width(), tft.height(), rotBuf);
                    tft.waitDisplay();
                    if (captureBuffer != nullptr)
                        memcpy(captureBuffer, rotBuf, captureWidth * captureHeight * sizeof(uint16_t));
                    return;
                }
            }
            if (captureBuffer != nullptr)
                captureArea(area, pixels);
            esp_lcd_panel_draw_bitmap(static_cast<PANEL_TYPE *>(tft.getPanel())->panelHandle(), 0, 0, tft.width(), tft.height(), pixels);
            auto panel = static_cast<PANEL_TYPE *>(tft.getPanel());
            if (panel->notePresented(pixels))
                panel->armSwapWait();
        #else
            uint32_t w = area.x2 - area.x1 + 1;
            uint32_t h = area.y2 - area.y1 + 1;
            tft.waitDMA();
            tft.waitDisplay();
            if (captureBuffer != nullptr)
                captureArea(area, pixels);
            tft.setSwapBytes(true);
            tft.setAddrWindow(area.x1, area.y1, w, h);
            tft.pushImageDMA(area.x1, area.y1, w, h, pixels);
            tft.setSwapBytes(false);
        #endif
    }

    /**
     * @brief Blocks until the pending transfer finishes.
     */
    void waitFlushDone() override
    {
        #ifdef PANEL_BUS_DSI
            tft.waitDisplay();
        #else
            tft.waitDMA();
        #endif
    }

    /**
     * @brief Starts copying every flushed area into a buffer.
     *
     * @param buffer Destination buffer.
     * @param width Buffer width in pixels.
     * @param height Buffer height in pixels.
     * @return Always true.
     */
    bool beginCapture(uint16_t *buffer, uint16_t width, uint16_t height) override
    {
        captureBuffer = buffer;
        captureWidth = width;
        captureHeight = height;
        return true;
    }

    /**
     * @brief Stops the screen capture.
     */
    void endCapture() override
    {
        captureBuffer = nullptr;
        captureWidth = 0;
        captureHeight = 0;
    }

private:
    /**
     * @brief Copies a flushed area into the capture buffer.
     *
     * @param area Area being flushed.
     * @param pixels Pixel data of the area.
     */
    void captureArea(const DisplayArea &area, uint16_t *pixels)
    {
        uint32_t w = area.x2 - area.x1 + 1;
        uint32_t h = area.y2 - area.y1 + 1;
        for (uint32_t y = 0; y < h; ++y)
            memcpy(captureBuffer + (area.y1 + y) * captureWidth + area.x1, pixels + y * w, w * sizeof(uint16_t));
    }

    uint16_t *captureBuffer = nullptr;
    uint16_t captureWidth = 0;
    uint16_t captureHeight = 0;
    uint16_t *rotBuf = nullptr;
    uint32_t rotBufSize = 0;
};

/**
 * @brief Provides the P4 display implementation as the Layer-1 .
 *
 * @return The P4 display implementation.
 */
IDisplay &display()
{
    static DisplayP4 instance;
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

#endif // CONFIG_IDF_TARGET_ESP32P4
