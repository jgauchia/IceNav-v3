/**
 * @file lvglSetup.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL Screen implementation
 * @version 0.3.3
 * @date 2026-10
 */

#include "lvglSubjects.hpp"
#include "lvglSetup.hpp"
#include "../../../include/hal.hpp"
#include "display.hpp"
#include "power.hpp"
#include "input.hpp"
#include "i2c_espidf.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "gpsMath.hpp"

static const char *TAG = "LVGL";

/**
 * @brief Heading change that earns a repaint during a two-finger rotation.
 *
 * @details A rotated frame is composed per pixel and costs tens of milliseconds on both
 *          boards, while the touch is read every few milliseconds: asking for a repaint on
 *          every read queues frames faster than they can be painted and the gesture stretches
 *          instead of turning. The angle keeps accumulating on every read, so the view still
 *          tracks the fingers; only the repaint waits until the turn is worth one.
 */
static constexpr float ROTATE_REDRAW_DEGREES = 2.0f;

extern void triggerMapRedraw();

volatile bool twoFingerGesture = false; /**< True while two touch points are reported; suppresses single-finger scroll during pinch/rotate. */

SemaphoreHandle_t lvgl_mutex = NULL;

lv_display_t *display_drv; /**< LVGL display driver */

extern volatile uint32_t spikeSwapCalls;
extern volatile uint32_t spikeSwapUs;

static uint32_t spikeInvPendingPx = 0;
static uint32_t spikeInvPendingCount = 0;

#ifdef SPIKE_INV_WRAP
struct SpikeRect
{
    int16_t x1;
    int16_t y1;
    int16_t x2;
    int16_t y2;
    uint16_t count;
};
static SpikeRect spikeRects[6] = {};
static uint8_t spikeRectCount = 0;

extern "C" lv_result_t __real_lv_inv_area(lv_display_t* disp, const lv_area_t* area);
extern "C" lv_result_t __wrap_lv_inv_area(lv_display_t* disp, const lv_area_t* area)
{
    if (area != nullptr)
    {
        spikeInvPendingPx += lv_area_get_size(area);
        spikeInvPendingCount++;
        uint8_t found = spikeRectCount;
        for (uint8_t i = 0; i < spikeRectCount; i++)
        {
            if (spikeRects[i].x1 == area->x1 && spikeRects[i].y1 == area->y1 &&
                spikeRects[i].x2 == area->x2 && spikeRects[i].y2 == area->y2)
                found = i;
        }
        if (found == spikeRectCount && spikeRectCount < 6)
        {
            spikeRects[found] = {(int16_t)area->x1, (int16_t)area->y1, (int16_t)area->x2, (int16_t)area->y2, 0};
            spikeRectCount++;
        }
        if (found < spikeRectCount)
            spikeRects[found].count++;
    }
    return __real_lv_inv_area(disp, area);
}

enum SpikeDrawType : uint8_t
{
    SPIKE_DRAW_FILL,
    SPIKE_DRAW_BORDER,
    SPIKE_DRAW_SHADOW,
    SPIKE_DRAW_LABEL,
    SPIKE_DRAW_IMAGE,
    SPIKE_DRAW_MAP,
    SPIKE_DRAW_XFORM,
    SPIKE_DRAW_ARC,
    SPIKE_DRAW_LAYER,
    SPIKE_DRAW_MASK,
    SPIKE_DRAW_TYPES
};

struct SpikeDrawStat
{
    uint32_t us;
    uint32_t calls;
    uint32_t px;
};
static SpikeDrawStat spikeDraw[SPIKE_DRAW_TYPES] = {};

struct SpikeDrawRect
{
    uint8_t type;
    int16_t x1;
    int16_t y1;
    int16_t x2;
    int16_t y2;
    uint16_t count;
    int32_t infoA;
    int32_t infoB;
};
static SpikeDrawRect spikeDrawRects[8] = {};
static uint8_t spikeDrawRectCount = 0;

static void spikeDrawRect(SpikeDrawType type, const lv_area_t* area, int32_t infoA, int32_t infoB)
{
    uint8_t found = spikeDrawRectCount;
    for (uint8_t i = 0; i < spikeDrawRectCount; i++)
    {
        if (spikeDrawRects[i].type == type && spikeDrawRects[i].x1 == area->x1 && spikeDrawRects[i].y1 == area->y1 &&
            spikeDrawRects[i].x2 == area->x2 && spikeDrawRects[i].y2 == area->y2)
            found = i;
    }
    if (found == spikeDrawRectCount && spikeDrawRectCount < 8)
    {
        spikeDrawRects[found] = {(uint8_t)type, (int16_t)area->x1, (int16_t)area->y1, (int16_t)area->x2,
                                 (int16_t)area->y2, 0, infoA, infoB};
        spikeDrawRectCount++;
    }
    if (found < spikeDrawRectCount)
        spikeDrawRects[found].count++;
}

static void spikeDrawAdd(SpikeDrawType type, int64_t start, const lv_area_t* area)
{
    spikeDraw[type].us += (uint32_t)(esp_timer_get_time() - start);
    spikeDraw[type].calls++;
    if (area != nullptr)
        spikeDraw[type].px += lv_area_get_size(area);
}

extern "C" void __real_lv_draw_sw_fill(lv_draw_task_t* t, lv_draw_fill_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_fill(lv_draw_task_t* t, lv_draw_fill_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_fill(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_FILL, start, coords);
    if (lv_area_get_size(coords) >= 20000)
    {
        int32_t owner = 9;
        lv_obj_t* obj = dsc->base.obj;
        if (obj != nullptr)
        {
            if (lv_obj_get_class(obj) == &lv_tileview_class)
                owner = 1;
            else if (lv_obj_get_class(obj) == &lv_tileview_tile_class)
                owner = 2;
            else if (lv_obj_get_parent(obj) == nullptr)
                owner = 0;
        }
        spikeDrawRect(SPIKE_DRAW_FILL, coords, owner, (int32_t)(lv_area_get_size(&t->clip_area) / 1000));
    }
}

extern "C" void __real_lv_draw_sw_border(lv_draw_task_t* t, const lv_draw_border_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_border(lv_draw_task_t* t, const lv_draw_border_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_border(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_BORDER, start, coords);
}

extern "C" void __real_lv_draw_sw_box_shadow(lv_draw_task_t* t, const lv_draw_box_shadow_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_box_shadow(lv_draw_task_t* t, const lv_draw_box_shadow_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_box_shadow(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_SHADOW, start, coords);
}

extern "C" void __real_lv_draw_sw_label(lv_draw_task_t* t, const lv_draw_label_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_label(lv_draw_task_t* t, const lv_draw_label_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_label(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_LABEL, start, coords);
}

extern "C" void __real_lv_draw_sw_image(lv_draw_task_t* t, const lv_draw_image_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_image(lv_draw_task_t* t, const lv_draw_image_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_image(t, dsc, coords);
    SpikeDrawType type = SPIKE_DRAW_IMAGE;
    if (lv_area_get_size(coords) >= 100000)
        type = SPIKE_DRAW_MAP;
    else if (dsc->rotation != 0 || dsc->scale_x != LV_SCALE_NONE || dsc->scale_y != LV_SCALE_NONE)
        type = SPIKE_DRAW_XFORM;
    spikeDrawAdd(type, start, coords);
    if (type == SPIKE_DRAW_XFORM)
        spikeDrawRect(type, coords, dsc->scale_x, dsc->rotation);
}

extern "C" void __real_lv_draw_sw_arc(lv_draw_task_t* t, const lv_draw_arc_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_arc(lv_draw_task_t* t, const lv_draw_arc_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_arc(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_ARC, start, coords);
}

extern "C" void __real_lv_draw_sw_layer(lv_draw_task_t* t, const lv_draw_image_dsc_t* dsc, const lv_area_t* coords);
extern "C" void __wrap_lv_draw_sw_layer(lv_draw_task_t* t, const lv_draw_image_dsc_t* dsc, const lv_area_t* coords)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_layer(t, dsc, coords);
    spikeDrawAdd(SPIKE_DRAW_LAYER, start, coords);
}

extern "C" void __real_lv_draw_sw_mask_rect(lv_draw_task_t* t, const lv_draw_mask_rect_dsc_t* dsc);
extern "C" void __wrap_lv_draw_sw_mask_rect(lv_draw_task_t* t, const lv_draw_mask_rect_dsc_t* dsc)
{
    const int64_t start = esp_timer_get_time();
    __real_lv_draw_sw_mask_rect(t, dsc);
    spikeDrawAdd(SPIKE_DRAW_MASK, start, nullptr);
}
#endif

struct SpikeDisp
{
    uint32_t invPx;
    uint32_t invCount;
    uint32_t frameInvPx;
    uint32_t frameInvCount;
    uint32_t swapUs;
    uint32_t swapMax;
    uint32_t swapCalls;
    uint32_t swapBaseUs;
    uint32_t swapBaseCalls;
    uint32_t frames;
    uint32_t refrUs;
    uint32_t refrMax;
    uint32_t renderUs;
    uint32_t renderMax;
    uint32_t flushUs;
    uint32_t flushMax;
    uint32_t waitUs;
    uint32_t waitMax;
    uint32_t frameRenderUs;
    uint32_t frameFlushUs;
    uint32_t frameWaitUs;
    uint32_t preUs;
    uint32_t preMax;
    uint32_t postUs;
    uint32_t postMax;
    uint32_t framePreUs;
    uint32_t layUs;
    uint32_t layMax;
    uint32_t syncUs;
    uint32_t syncMax;
    uint32_t frameLayUs;
    uint32_t frameSyncUs;
    int64_t waitEndMark;
    bool waitSeen;
    int64_t renderEndMark;
    int64_t refrMark;
    int64_t renderMark;
    int64_t flushMark;
    int64_t waitMark;
    int64_t lastLogUs;
    bool rendered;
};
static SpikeDisp spikeDisp = {};

static void spikeDispAdd(uint32_t& sum, uint32_t& peak, uint32_t value)
{
    sum += value;
    if (value > peak)
        peak = value;
}

static void spikeDispCb(lv_event_t* event)
{
    const int64_t nowUs = esp_timer_get_time();
    switch (lv_event_get_code(event))
    {
        case LV_EVENT_REFR_START:
            spikeDisp.frameInvPx = spikeInvPendingPx;
            spikeDisp.frameInvCount = spikeInvPendingCount;
            spikeInvPendingPx = 0;
            spikeInvPendingCount = 0;
            spikeDisp.refrMark = nowUs;
            spikeDisp.swapBaseUs = spikeSwapUs;
            spikeDisp.swapBaseCalls = spikeSwapCalls;
            spikeDisp.rendered = false;
            spikeDisp.frameRenderUs = 0;
            spikeDisp.frameFlushUs = 0;
            spikeDisp.frameWaitUs = 0;
            spikeDisp.framePreUs = 0;
            spikeDisp.frameLayUs = 0;
            spikeDisp.frameSyncUs = 0;
            spikeDisp.waitSeen = false;
            spikeDisp.renderEndMark = nowUs;
            break;
        case LV_EVENT_RENDER_START:
            if (!spikeDisp.rendered)
            {
                spikeDisp.framePreUs = (uint32_t)(nowUs - spikeDisp.refrMark);
                if (spikeDisp.waitSeen)
                    spikeDisp.frameSyncUs = (uint32_t)(nowUs - spikeDisp.waitEndMark);
                else
                    spikeDisp.frameLayUs = spikeDisp.framePreUs;
            }
            spikeDisp.renderMark = nowUs;
            spikeDisp.rendered = true;
            break;
        case LV_EVENT_RENDER_READY:
            spikeDisp.frameRenderUs += (uint32_t)(nowUs - spikeDisp.renderMark);
            spikeDisp.renderEndMark = nowUs;
            break;
        case LV_EVENT_FLUSH_START:
            spikeDisp.flushMark = nowUs;
            break;
        case LV_EVENT_FLUSH_FINISH:
            spikeDisp.frameFlushUs += (uint32_t)(nowUs - spikeDisp.flushMark);
            break;
        case LV_EVENT_FLUSH_WAIT_START:
            if (!spikeDisp.rendered && !spikeDisp.waitSeen)
                spikeDisp.frameLayUs = (uint32_t)(nowUs - spikeDisp.refrMark);
            spikeDisp.waitMark = nowUs;
            break;
        case LV_EVENT_FLUSH_WAIT_FINISH:
            spikeDisp.frameWaitUs += (uint32_t)(nowUs - spikeDisp.waitMark);
            if (!spikeDisp.rendered && !spikeDisp.waitSeen)
            {
                spikeDisp.waitSeen = true;
                spikeDisp.waitEndMark = nowUs;
            }
            break;
        case LV_EVENT_REFR_READY:
            if (!spikeDisp.rendered)
                break;
            spikeDisp.frames++;
            spikeDispAdd(spikeDisp.refrUs, spikeDisp.refrMax, (uint32_t)(nowUs - spikeDisp.refrMark));
            spikeDispAdd(spikeDisp.renderUs, spikeDisp.renderMax, spikeDisp.frameRenderUs);
            spikeDispAdd(spikeDisp.flushUs, spikeDisp.flushMax, spikeDisp.frameFlushUs);
            spikeDispAdd(spikeDisp.waitUs, spikeDisp.waitMax, spikeDisp.frameWaitUs);
            spikeDispAdd(spikeDisp.layUs, spikeDisp.layMax, spikeDisp.frameLayUs);
            spikeDispAdd(spikeDisp.syncUs, spikeDisp.syncMax, spikeDisp.frameSyncUs);
            spikeDispAdd(spikeDisp.preUs, spikeDisp.preMax, spikeDisp.framePreUs);
            spikeDispAdd(spikeDisp.postUs, spikeDisp.postMax, (uint32_t)(nowUs - spikeDisp.renderEndMark));
            spikeDispAdd(spikeDisp.swapUs, spikeDisp.swapMax, spikeSwapUs - spikeDisp.swapBaseUs);
            spikeDisp.swapCalls += spikeSwapCalls - spikeDisp.swapBaseCalls;
            spikeDisp.invPx += spikeDisp.frameInvPx;
            spikeDisp.invCount += spikeDisp.frameInvCount;
            if (nowUs - spikeDisp.lastLogUs >= 1000000)
            {
                const float inv = 0.001f / (float)spikeDisp.frames;
                ESP_LOGI(TAG, "DISP n %u | refr %.1f/%.1f | render %.1f/%.1f | flush %.1f/%.1f | wait %.1f/%.1f | swap %.1f/%.1f x%.1f | inv %.1f%% x%.1f | pre %.1f/%.1f | post %.1f/%.1f | lay %.1f/%.1f | sync %.1f/%.1f",
                         (unsigned)spikeDisp.frames, spikeDisp.refrUs * inv, spikeDisp.refrMax * 0.001f,
                         spikeDisp.renderUs * inv, spikeDisp.renderMax * 0.001f, spikeDisp.flushUs * inv,
                         spikeDisp.flushMax * 0.001f, spikeDisp.waitUs * inv, spikeDisp.waitMax * 0.001f,
                         spikeDisp.swapUs * inv, spikeDisp.swapMax * 0.001f,
                         (float)spikeDisp.swapCalls / (float)spikeDisp.frames,
                         100.0f * (float)spikeDisp.invPx / ((float)spikeDisp.frames * (float)(TFT_WIDTH * TFT_HEIGHT)),
                         (float)spikeDisp.invCount / (float)spikeDisp.frames,
                         spikeDisp.preUs * inv, spikeDisp.preMax * 0.001f,
                         spikeDisp.postUs * inv, spikeDisp.postMax * 0.001f,
                         spikeDisp.layUs * inv, spikeDisp.layMax * 0.001f,
                         spikeDisp.syncUs * inv, spikeDisp.syncMax * 0.001f);
#ifdef SPIKE_INV_WRAP
                char rectText[200] = {};
                int used = 0;
                for (uint8_t i = 0; i < spikeRectCount && used < 160; i++)
                    used += snprintf(rectText + used, sizeof(rectText) - used, " (%d,%d)-(%d,%d)x%u",
                                     spikeRects[i].x1, spikeRects[i].y1, spikeRects[i].x2,
                                     spikeRects[i].y2, (unsigned)spikeRects[i].count);
                ESP_LOGI(TAG, "INV rects%s", rectText);
                spikeRectCount = 0;

                static const char* const drawNames[SPIKE_DRAW_TYPES] = {"fill", "border", "shadow", "label", "img",
                                                                          "map", "xform", "arc", "layer", "mask"};
                char drawText[240] = {};
                int drawUsed = 0;
                for (int i = 0; i < SPIKE_DRAW_TYPES; i++)
                    drawUsed += snprintf(drawText + drawUsed, sizeof(drawText) - drawUsed, " %s %.2f x%.1f %uk |",
                                         drawNames[i], spikeDraw[i].us * inv,
                                         (float)spikeDraw[i].calls / (float)spikeDisp.frames,
                                         (unsigned)(spikeDraw[i].px / spikeDisp.frames / 1000));
                ESP_LOGI(TAG, "DRAW%s", drawText);
                memset(spikeDraw, 0, sizeof(spikeDraw));

                char drawRectText[240] = {};
                int drawRectUsed = 0;
                for (uint8_t i = 0; i < spikeDrawRectCount && drawRectUsed < 200; i++)
                    drawRectUsed += snprintf(drawRectText + drawRectUsed, sizeof(drawRectText) - drawRectUsed,
                                             " %s (%d,%d)-(%d,%d) a%d b%d x%u |",
                                             (spikeDrawRects[i].type == SPIKE_DRAW_FILL) ? "fill" : "xform",
                                             spikeDrawRects[i].x1, spikeDrawRects[i].y1, spikeDrawRects[i].x2,
                                             spikeDrawRects[i].y2, (int)spikeDrawRects[i].infoA,
                                             (int)spikeDrawRects[i].infoB, (unsigned)spikeDrawRects[i].count);
                ESP_LOGI(TAG, "DRAWR%s", drawRectText);
                spikeDrawRectCount = 0;
#endif
                const int64_t keepMark = spikeDisp.refrMark;
                spikeDisp = {};
                spikeDisp.lastLogUs = nowUs;
                spikeDisp.refrMark = keepMark;
            }
            break;
        default:
            break;
    }
}

lv_obj_t *searchSatScreen; /**< Search Satellite Screen object. */
lv_obj_t *splashScr;       /**< Splash Screen object. */
lv_style_t styleThemeBkg;  /**< Main background style object. */
lv_style_t styleObjectBkg; /**< Object background style. */
lv_style_t styleAccent;    /**< Accent color style for checked states. */

lv_group_t *scrGroup;   /**< LVGL group for screen. */
lv_group_t *keyGroup;   /**< LVGL group for GPIO keys. */

uint32_t DOUBLE_TOUCH_EVENT; /**< Event identifier for double touch gesture. */

Maps mapView;

/**
 * @brief LVGL round callback for T4-S3
 */
static void lvglRounderCb(lv_event_t *event)
{
    lv_area_t *area = (lv_area_t*)lv_event_get_param(event);
    
    // make sure all coordinates are even
    if (area->x1 & 1)
        area->x1--;
    if (!(area->x2 & 1))
        area->x2++;
    if (area->y1 & 1)
        area->y1--;
    if (!(area->y2 & 1))
        area->y2++;
}

/**
 * @brief LVGL display flush callback.
 *
 * @details Updates the specified area of the display with the provided pixel map.
 * 			Flush callback for an LVGL display driver, and utilizes DMA for fast image transfer.
 *          On DSI panels (DIRECT mode) only the last flush of a frame presents it, with the full frame area.
 *
 * @param disp   Pointer to the LVGL display driver.
 * @param area   Area of the display to update.
 * @param px_map Pointer to the pixel data to be displayed.
 */
void IRAM_ATTR displayFlush(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#ifdef PANEL_BUS_DSI
    // DIRECT flushes every dirty area; only the last one presents the finished frame.
    if (!lv_display_flush_is_last(disp))
    {
        lv_display_flush_ready(disp);
        return;
    }
    DisplayArea flushArea = { 0, 0, (int32_t)lv_display_get_horizontal_resolution(disp) - 1,
                              (int32_t)lv_display_get_vertical_resolution(disp) - 1 };
#else
    DisplayArea flushArea = { area->x1, area->y1, area->x2, area->y2 };
#endif
    display().flush(flushArea, reinterpret_cast<uint16_t*>(px_map));
#ifdef PANEL_BUS_DSI
    // The swap is still pending: LVGL waits for it in displayFlushWait() before it draws again.
    if (static_cast<PANEL_TYPE *>(tft.getPanel())->swapPending())
        return;
#endif
    lv_display_flush_ready(disp);
}

/**
 * @brief LVGL flush wait callback.
 *
 * @details Blocks until the in-flight DMA transfer started by displayFlush has
 *          finished, before LVGL reuses a draw buffer. Overlaps rasterisation
 *          of the next frame with the previous DMA transfer.
 *
 * @param disp Pointer to the LVGL display driver.
 */
void displayFlushWait(lv_display_t *disp)
{
    LV_UNUSED(disp);
    display().waitFlushDone();
}

#ifdef PANEL_BUS_DSI
/**
 * @brief Binds LVGL directly to the two DSI panel framebuffers.
 *
 * @details LVGL renders into the framebuffer not currently being scanned;
 *          the completed frame is presented at the next DSI frame boundary.
 *
 * @return true if both panel framebuffers were bound.
 */
static bool bindDsiPanelBuffers()
{
    auto panel = static_cast<PANEL_TYPE *>(tft.getPanel());
    void *fb0 = nullptr;
    void *fb1 = nullptr;
    if (panel == nullptr || !panel->getFrameBuffers(&fb0, &fb1))
        return false;
    ESP_LOGI(TAG, "SPIKE L2 line %d B | fb %p %p | align128 %d", CONFIG_CACHE_L2_CACHE_LINE_SIZE,
             fb0, fb1, (int)((((uintptr_t)fb0 | (uintptr_t)fb1) & 127) == 0));
    if (((uintptr_t)fb0 & (LV_DRAW_BUF_ALIGN - 1)) != 0 ||
        ((uintptr_t)fb1 & (LV_DRAW_BUF_ALIGN - 1)) != 0)
    {
        ESP_LOGE(TAG, "DSI: panel framebuffers are not %d-byte aligned", LV_DRAW_BUF_ALIGN);
        return false;
    }
    const uint32_t size = (uint32_t)TFT_WIDTH * TFT_HEIGHT * lv_color_format_get_size(LV_COLOR_FORMAT_NATIVE);
    if (panel->lastPresentedIndex() == 0)
        lv_display_set_buffers(display_drv, (lv_color_t *)fb1, (lv_color_t *)fb0, size, LV_DISPLAY_RENDER_MODE_DIRECT);
    else
        lv_display_set_buffers(display_drv, (lv_color_t *)fb0, (lv_color_t *)fb1, size, LV_DISPLAY_RENDER_MODE_DIRECT);
    return true;
}

/**
 * @brief Binds the LVGL draw buffers that match the rotation.
 *
 * @details Without rotation the panel framebuffers are used; otherwise two PSRAM buffers.
 *
 * @param rotation Display rotation.
 */
static void bindBuffersForRotation(lv_display_rotation_t rotation)
{
    if (rotation == LV_DISPLAY_ROTATION_0)
        bindDsiPanelBuffers();
    else
    {
        static lv_color_t *rotatedBuf1 = nullptr;
        static lv_color_t *rotatedBuf2 = nullptr;
        const uint32_t size = (uint32_t)TFT_WIDTH * TFT_HEIGHT * lv_color_format_get_size(LV_COLOR_FORMAT_NATIVE);
        if (rotatedBuf1 == nullptr)
            rotatedBuf1 = (lv_color_t *)heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM);
        if (rotatedBuf2 == nullptr)
            rotatedBuf2 = (lv_color_t *)heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM);
        if (rotatedBuf1 != nullptr && rotatedBuf2 != nullptr)
            lv_display_set_buffers(display_drv, rotatedBuf1, rotatedBuf2, size, LV_DISPLAY_RENDER_MODE_FULL);
    }
}
#endif

/**
 * @brief Sets the display rotation and re-binds the LVGL draw buffers.
 *
 * @details Normal orientation uses the panel framebuffers directly; LVGL uses
 *          PSRAM buffers for rotated output, which needs a physical re-projection.
 *
 * @param rotation New display rotation.
 */
void lvglSetDisplayRotation(lv_display_rotation_t rotation)
{
#ifdef PANEL_BUS_DSI
    bindBuffersForRotation(rotation);
#endif
    lv_display_set_rotation(display_drv, rotation);
}

/**
 * @brief Re-binds the LVGL draw buffers without changing the rotation.
 *
 * @details The DSI panel frees and recreates its frame buffers on every sleep
 *          cycle, so the binding has to be refreshed after resume.
 */
void lvglRestoreDrawBuffers()
{
#ifdef PANEL_BUS_DSI
    bindBuffersForRotation(lv_display_get_rotation(display_drv));
#endif
}

/**
 * @brief Reads and processes LVGL touch input, handling gestures and events.
 *
 * @param indev_driver Pointer to the LVGL input device driver.
 * @param data Pointer to the structure that will be populated with touch data.
 */
void IRAM_ATTR touchRead(lv_indev_t *indev_driver, lv_indev_data_t *data)
{
    TouchPoint touchRaw[TOUCH_MAX_POINTS];
    static TouchPoint touchPrev[TOUCH_MAX_POINTS];
    static bool prevValid = false;
    static bool pinchActive = false;
    static int lastZoomDir = ZOOM_NONE;
    static bool rotationLocked = false;
    static bool zoomLocked = false;
    static unsigned long lastTime = 0;
    
    // Variables for drag detection
    static int16_t startX = -1;
    static int16_t startY = -1;
    static bool isDrag = false;
    static float lastRotRedrawHeading = 0.0f;
    const int DRAG_THRESHOLD = 30; // Increased threshold to 30px

    int count = 0;
    static lv_indev_state_t lastTouchState = LV_INDEV_STATE_RELEASED;
    static lv_point_t lastTouchPoint = {0, 0};

    // If the controller could not be read (e.g. shared bus busy), hold the last
    // reported state to avoid glitching the long-press timer.
    int read = input().readTouch(touchRaw, TOUCH_MAX_POINTS);
    if (read < 0)
    {
        data->state = lastTouchState;
        data->point = lastTouchPoint;
        return;
    }
    count = read;

    unsigned long now = millisIDF();
    float dt_ms = (now > lastTime) ? (float)(now - lastTime) : 1.0f;

    if (count == 0)
    {
        data->state = LV_INDEV_STATE_RELEASED;
        lastTouchState = LV_INDEV_STATE_RELEASED;
        startX = -1;

        if (pinchActive && lastZoomDir != 0)
        {
            if (lastZoomDir == ZOOM_IN)
                lv_obj_send_event(btnZoomIn,LV_EVENT_CLICKED,NULL);
            else if (lastZoomDir == ZOOM_OUT)
                lv_obj_send_event(btnZoomOut,LV_EVENT_CLICKED,NULL);
        }
        pinchActive = false;
        prevValid = false;
        lastZoomDir = ZOOM_NONE;
        if (twoFingerGesture && mapView.manualHeading != lastRotRedrawHeading)
        {
            // Whatever the threshold swallowed during the gesture lands in the last frame, so
            // the map settles on the angle the fingers left it at.
            lastRotRedrawHeading = mapView.manualHeading;
            mapView.redrawMap = true;
            triggerMapRedraw();
        }
        rotationLocked = false;
        zoomLocked = false;
        twoFingerGesture = false;
        lastTime = now;

        if (countTouchReleases)
        {
            countTouchReleases = false;

            if (!isDrag)
            {
                uint32_t touchReleaseTime = millisIDF();
                if (!firstTouchReleaseTime)
                {
                    firstTouchReleaseTime = touchReleaseTime;
                    lastTouchReleaseTime = touchReleaseTime;
                    numberTouchReleases++;
                }
                else if (touchReleaseTime - lastTouchReleaseTime >= TOUCH_DOUBLE_TAP_MIN_INTERVAL
                         && numberTouchReleases < 2)
                {
                    lastTouchReleaseTime = touchReleaseTime;
                    numberTouchReleases++;
                }
            }
            else
            {
                numberTouchReleases = 0;
                firstTouchReleaseTime = 0;
                lastTouchReleaseTime = 0;
            }
            isDrag = false;
        }

        if (firstTouchReleaseTime && millisIDF() - firstTouchReleaseTime > TOUCH_DOUBLE_TOUCH_INTERVAL)
        {
            if (numberTouchReleases == 2)
            {
                if (activeTile == MAP)
                    lv_obj_send_event(mapTile, (lv_event_code_t)DOUBLE_TOUCH_EVENT, NULL);
            }

            numberTouchReleases = 0;
            firstTouchReleaseTime = 0;
            lastTouchReleaseTime = 0;
        }
    }
    else
    {
        if (count == 1)
        {
#ifdef PANEL_BUS_DSI
            if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_90)
            {
                data->point.x = (TFT_WIDTH - 1) - touchRaw[count-1].x;
                data->point.y = (TFT_HEIGHT - 1) - touchRaw[count-1].y;
            }
            else
            {
                data->point.x = touchRaw[count-1].x;
                data->point.y = touchRaw[count-1].y;
            }
#else
            if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_0)
            {
                data->point.x = touchRaw[count-1].x;
                data->point.y = touchRaw[count-1].y;
            }
            else if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_270)
            {
                data->point.x = TFT_WIDTH - touchRaw[count-1].y;
                data->point.y = touchRaw[count-1].x;
            }
#endif

            if (startX == -1)
            {
                startX = data->point.x;
                startY = data->point.y;
                isDrag = false;
            }
            else if (!isDrag)
            {
                if (abs(data->point.x - startX) > DRAG_THRESHOLD || abs(data->point.y - startY) > DRAG_THRESHOLD)
                    isDrag = true;
            }

            countTouchReleases = true;
            pinchActive = false;
            prevValid = false;
            lastZoomDir = ZOOM_NONE;
            rotationLocked = false;
            zoomLocked = false;
            lastTime = now;
            data->state = LV_INDEV_STATE_PRESSED;
            lastTouchState = LV_INDEV_STATE_PRESSED;
            lastTouchPoint = data->point;
        }
        else if (count == 2)
        {
            countTouchReleases = false;
            numberTouchReleases = 0;
            firstTouchReleaseTime = 0;
            lastTouchReleaseTime = 0;
            twoFingerGesture = true;

            TouchPoint touchMapped[2];
#ifdef PANEL_BUS_DSI
            for (int i = 0; i < 2; i++)
            {
                if (lv_display_get_rotation(display_drv) == LV_DISPLAY_ROTATION_90)
                {
                    touchMapped[i].x = touchRaw[i].y;
                    touchMapped[i].y = (TFT_WIDTH - 1) - touchRaw[i].x;
                }
                else
                {
                    touchMapped[i].x = touchRaw[i].x;
                    touchMapped[i].y = touchRaw[i].y;
                }
            }
#else
            touchMapped[0] = touchRaw[0];
            touchMapped[1] = touchRaw[1];
#endif

            if (prevValid)
            {
                if (showMapToolBar && !zoomLocked)
                {
                    float rotDelta = pinchRotate(touchPrev, touchMapped);
                    if (rotDelta != 0.0f)
                    {
                        rotationLocked = true;
                        mapView.followGps = false;
                        mapView.manualHeading -= rotDelta;
                        if (mapView.manualHeading >= 360.0f) mapView.manualHeading -= 360.0f;
                        if (mapView.manualHeading <    0.0f) mapView.manualHeading += 360.0f;
                        float turned = mapView.manualHeading - lastRotRedrawHeading;
                        if (turned < 0.0f)
                            turned = -turned;
                        if (turned > 180.0f)
                            turned = 360.0f - turned;
                        if (turned >= ROTATE_REDRAW_DEGREES)
                        {
                            lastRotRedrawHeading = mapView.manualHeading;
                            mapView.redrawMap = true;
                            triggerMapRedraw();
                        }
                    }
                }
                if (!rotationLocked)
                {
                    zoom_dir zoomDir = pinchZoom(touchPrev, touchMapped, dt_ms);
                    if (zoomDir != ZOOM_NONE && showMapToolBar)
                    {
                        zoomLocked = true;
                        pinchActive = true;
                        lastZoomDir = zoomDir;
                    }
                }
            }
            touchPrev[0] = touchMapped[0];
            touchPrev[1] = touchMapped[1];
            prevValid = true;
            lastTime = now;
        }
    }
}

#ifdef TDECK_ESP32S3

/**
 * @brief Reads a key value from the T-DECK keyboard via I2C.
 *
 * @return The key value read from the keyboard.
 */
uint32_t keypadGetKey()
{
    uint8_t key_ch = 0;
    i2c.readBytesRaw(0x55, &key_ch, 1);
    return key_ch;
}

/**
 * @brief Reads key input from the T-DECK keyboard for LVGL input device.
 *
 * @param indev_driver Pointer to the LVGL input device driver.
 * @param data Pointer to the structure that will be populated with key data.
 */
void IRAM_ATTR keypadRead(lv_indev_t *indev_driver, lv_indev_data_t *data)
{
    static uint32_t last_key = 0;
    uint32_t act_key;
    act_key = keypadGetKey();
    if (act_key != 0) 
    {
        data->state = LV_INDEV_STATE_PRESSED;
        last_key = act_key;
    } 
    else 
        data->state = LV_INDEV_STATE_RELEASED;

    data->key = last_key;
}
#endif

#ifdef POWER_SAVE


/**
 * @brief Reads GPIO button state for LVGL input device.
 *
 * @param indev_driver Pointer to the LVGL input device driver.
 * @param data Pointer to the structure that will be populated with key data.
 */
void IRAM_ATTR gpioRead(lv_indev_t *indev_driver, lv_indev_data_t *data)
{
    uint8_t currentStat = gpioGetBut();

    if (currentStat == 0)
    {
        data->key = LV_KEY_ENTER;
        data->state = LV_INDEV_STATE_PRESSED;
    }
    else
    {
        data->key = 0;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/**
 * @brief Handles LVGL GPIO long press event for shutdown message and device power-off.
 *
 * @param event Pointer to the LVGL event structure.
 */
void gpioLongEvent(lv_event_t *event)
{
    showMsg(LV_SYMBOL_WARNING, " This device will shutdown shortly");
    vTaskDelay(2000);
    power().shutdown();
}

/**
 * @brief Handles LVGL GPIO short press event for sleep message and device suspend.
 *
 * @param event Pointer to the LVGL event structure.
 */
void gpioClickEvent(lv_event_t *event)
{
    showMsg(LV_SYMBOL_WARNING, " This device will sleep shortly");
    vTaskDelay(2000);
    power().suspend();
}

/**
 * @brief Reads the state of the GPIO button pin.
 *
 * @return The current state of the GPIO button pin (0 = pressed).
 */
uint8_t gpioGetBut()
{
    #ifdef INVERT_BOOT_PIN
        return !gpio_get_level((gpio_num_t)BOARD_BOOT_PIN);
    #else
        return gpio_get_level((gpio_num_t)BOARD_BOOT_PIN);
    #endif
}

#endif

/**
 * @brief Apply Custom Dark theme
 *
 * @param th
 * @param obj
 */
void applyModifyTheme(lv_theme_t *th, lv_obj_t *obj)
{
    LV_UNUSED(th);
    if (!lv_obj_check_type(obj, &lv_led_class))
    {
        if (!lv_obj_check_type(obj, &lv_button_class))
            lv_obj_add_style(obj, &styleThemeBkg, 0);
        if (lv_obj_check_type(obj, &lv_button_class))
            lv_obj_add_style(obj, &styleObjectBkg, 0);
        if (lv_obj_check_type(obj, &lv_switch_class))
        {
            lv_obj_add_style(obj, &styleObjectBkg, 0);
            lv_obj_add_style(obj, &styleAccent, LV_PART_MAIN | LV_STATE_CHECKED);
            lv_obj_add_style(obj, &styleAccent, LV_PART_INDICATOR | LV_STATE_CHECKED);
        }
    }
}

/**
 * @brief Apply Custom Dark theme styles to the given object.
 *
 * @details Assigns custom styles to various LVGL objects (button, switch, etc.)
 *
 * @param th  Pointer to the LVGL theme (unused).
 * @param obj Pointer to the LVGL object to style.
 */
void modifyTheme()
{
    /*Initialize the styles*/
    lv_style_init(&styleThemeBkg);
    lv_style_set_bg_color(&styleThemeBkg, lv_color_black());
    lv_style_set_border_color(&styleThemeBkg, lv_color_hex(objectColor));
    lv_style_init(&styleObjectBkg);
    lv_style_set_bg_color(&styleObjectBkg, lv_color_hex(objectColor));
    lv_style_set_border_color(&styleObjectBkg, lv_color_hex(objectColor));
    lv_style_init(&styleAccent);
    lv_style_set_bg_color(&styleAccent, lv_color_hex(accentColor));
    lv_style_set_border_color(&styleAccent, lv_color_hex(accentColor));
    
    /*Initialize the new theme from the current theme*/
    lv_theme_t *th_act = lv_display_get_theme(NULL);
    static lv_theme_t *th_new = nullptr;
    if (th_new == nullptr)
    {
        th_new = lv_theme_create();
        lv_theme_copy(th_new, th_act);
        lv_theme_set_parent(th_new, th_act);
        lv_theme_set_apply_cb(th_new, applyModifyTheme);
    }

    /*Assign the new theme to the current display*/
    lv_display_set_theme(NULL, th_new);
}

/**
 * @brief Setting up tick task for LVGL. Increments the LVGL tick counter.
 *
 * @param arg Pointer to optional argument (unused).
 */
void lvglTickTask(void *arg)
{
    (void)arg;
    lv_tick_inc(LV_TICK_PERIOD_MS);
}

/**
 * @brief Initialize LVGL, display, input devices, themes, and main screens.
 *
 * @details Initialize the LVGL library, sets up the display buffers using PSRAM or RAM,
 * 			configures input devices (touch, keypad, GPIO), applies the custom theme, creates main UI screens,
 * 			and starts the periodic timer for LVGL ticks.
 */
void initLVGL()
{
    lvgl_mutex = xSemaphoreCreateMutex();
    lv_init();
    initLvglSubjects();
    initSharedStyles();

    display_drv = lv_display_create(TFT_WIDTH, TFT_HEIGHT);
    lv_display_set_flush_cb(display_drv, displayFlush);
    lv_display_set_flush_wait_cb(display_drv, displayFlushWait);
    lv_display_add_event_cb(display_drv, spikeDispCb, LV_EVENT_ALL, nullptr);

    #ifdef T4_S3
        lv_display_add_event_cb(display_drv, lvglRounderCb, LV_EVENT_INVALIDATE_AREA, display_drv);
    #endif
    
    size_t DRAW_BUF_SIZE = 0;
    lv_color_t *drawBuf1 = nullptr;
    lv_color_t *drawBuf2 = nullptr;

    #if defined(BOARD_HAS_PSRAM) || defined(CONFIG_SPIRAM_SUPPORT)
        assert(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

        #ifdef T4_S3
            // T4_S3: Use half screen buffer to save PSRAM for the 1024x1024 map canvas
            DRAW_BUF_SIZE = (TFT_WIDTH * TFT_HEIGHT * sizeof(lv_color_t) / 2);
        #elif defined(PANEL_BUS_DSI)
            DRAW_BUF_SIZE = TFT_WIDTH * TFT_HEIGHT * lv_color_format_get_size(LV_COLOR_FORMAT_NATIVE);
        #else
            if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >= 4000000)
                // >4Mb PSRAM
                DRAW_BUF_SIZE = TFT_WIDTH * TFT_HEIGHT * sizeof(lv_color_t);
            else
                // 2Mb PSRAM
                DRAW_BUF_SIZE = (TFT_WIDTH * TFT_HEIGHT * sizeof(lv_color_t) / 8);
        #endif

        #ifdef PANEL_BUS_DSI
            if (!bindDsiPanelBuffers())
                ESP_LOGE(TAG, "DSI: failed to bind the two panel framebuffers");
        #else
            ESP_LOGV(TAG, "LVGL: allocating %u bytes PSRAM for draw buffers", DRAW_BUF_SIZE * 2);
            drawBuf1 = (lv_color_t *)heap_caps_aligned_alloc(64, DRAW_BUF_SIZE, MALLOC_CAP_SPIRAM);
            drawBuf2 = (lv_color_t *)heap_caps_aligned_alloc(64, DRAW_BUF_SIZE, MALLOC_CAP_SPIRAM);
            lv_display_set_buffers(display_drv, drawBuf1, drawBuf2, DRAW_BUF_SIZE, LV_DISPLAY_RENDER_MODE_PARTIAL);
        #endif
    #else
        DRAW_BUF_SIZE = (TFT_WIDTH * TFT_HEIGHT / 10) * sizeof(lv_color_t);
        ESP_LOGV(TAG, "LVGL: allocating %u bytes SRAM for draw buffer", DRAW_BUF_SIZE);
        drawBuf1 = (lv_color_t *)heap_caps_malloc(DRAW_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        lv_display_set_buffers(display_drv, drawBuf1, NULL, DRAW_BUF_SIZE, LV_DISPLAY_RENDER_MODE_PARTIAL);
    #endif

    // DSI presentation draws only the dirty areas into the full-frame buffers and page flips them.
    #ifdef PANEL_BUS_DSI
        lv_display_set_render_mode(display_drv, LV_DISPLAY_RENDER_MODE_DIRECT);
    #endif

    #ifdef TOUCH_INPUT
        lv_indev_t *indev_drv = lv_indev_create();
        lv_indev_set_type(indev_drv, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev_drv, touchRead);
    #endif

    #ifdef TDECK_ESP32S3  
        scrGroup = lv_group_create();
        lv_group_set_default(scrGroup);
        lv_indev_t *indev_keypad = lv_indev_create();
        lv_indev_set_type(indev_keypad, LV_INDEV_TYPE_KEYPAD);
        lv_indev_set_read_cb(indev_keypad, keypadRead);
        lv_indev_set_group(indev_keypad, lv_group_get_default());
    #endif

    #ifdef POWER_SAVE
        lv_indev_t *indev_gpio = lv_indev_create();
        lv_indev_set_type(indev_gpio, LV_INDEV_TYPE_KEYPAD);
        lv_indev_set_read_cb(indev_gpio, gpioRead);
        lv_indev_set_long_press_time(indev_gpio, longPressTime);

        keyGroup = lv_group_create();
        lv_group_add_obj(keyGroup,lv_screen_active());
        lv_indev_set_group(indev_gpio, keyGroup);

        lv_indev_add_event_cb(indev_gpio, gpioLongEvent, LV_EVENT_LONG_PRESSED, NULL);
        lv_indev_add_event_cb(indev_gpio, gpioClickEvent, LV_EVENT_SHORT_CLICKED, NULL);
    #endif

    modifyTheme();    
    //  Create Screens
    #ifdef SPLASH_FULLSCREEN
        createLVGLSplashScreen();
    #endif
    createSearchSatScr();
    createMainScr();
    createNotifyBar();
    createSettingsScr();
    #if defined(BATT_ADC_UNIT) || defined(WAVESHARE_P4_35) || defined(BME280) || defined(DPS310) || defined(ENABLE_IMU) || defined(ENABLE_COMPASS)
    createSensorScr();
    #endif
    createMapSettingsScr();
    createDeviceSettingsScr();
    createOptionsPanel();
    createGpxDetailScreen();
    createGpxListScreen();

    // Create and start a periodic timer interrupt to call lv_tick_inc 
    const esp_timer_create_args_t periodic_timer_args = { .callback = &lvglTickTask, .name = "periodic_gui" };
    esp_timer_handle_t periodic_timer;
    ESP_ERROR_CHECK(esp_timer_create(&periodic_timer_args, &periodic_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(periodic_timer, LV_TICK_PERIOD_MS * 1000));
}

/**
 * @brief Load GPS Main Screen
 */
void loadMainScreen()
{
    if (lv_display_get_rotation(display_drv) != LV_DISPLAY_ROTATION_0)
    {
#ifndef PANEL_BUS_DSI
        display().setRotation(0);
#endif
        lvglSetDisplayRotation(LV_DISPLAY_ROTATION_0);
    }
    isMainScreen = true;
    isScrolled = true;
    isSearchingSat = false;
    gpxAction = WPT_NONE;

    lv_obj_remove_flag(menuBtn,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(optionsScrim, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(optionsPanel, TFT_HEIGHT);
    if (mapView.isMapFound)
        lv_obj_remove_flag(navArrow, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(navArrow, LV_OBJ_FLAG_HIDDEN);

    lv_screen_load(mainScreen);

    /* Force notification to all observers even if values have not changed.
       lv_subject_set_int suppresses callbacks when the value is identical;
       widgets need to re-render their initial state after a screen transition. */
    notifyAllSubjects();
    triggerMapRedraw();
}
