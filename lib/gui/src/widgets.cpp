/**
 * @file widgets.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Widgets
 * @version 0.4.0
 * @date 2026-12
 */

#include "widgets.hpp"
#include "lvglSubjects.hpp"
#include "sunrise.h"
#include "sunset.h"
#include "navarrow.h"
#include "zoom.h"
#include "altit.h"
#include "pin.h"
#include "speedIcon.h"
#include "mapspeed.h"
#include "esp_heap_caps.h"

lv_obj_t *compassHeading;
lv_obj_t *compassImg;
lv_obj_t *latitude;
lv_obj_t *longitude;
lv_obj_t *altitude;
lv_obj_t *speedLabel;
lv_obj_t *sunriseLabel;
lv_obj_t *sunsetLabel;
lv_obj_t *navArrow;
lv_obj_t *zoomLabel;
lv_obj_t *zoomWidget;
lv_obj_t *mapSpeedLabel;
lv_obj_t *mapSpeed;
lv_obj_t *miniCompass;
lv_obj_t *mapCompassImg;
static lv_obj_t *mapCompassWarn;
static lv_obj_t *compassArrow;
static lv_obj_t *compassWarn;
lv_obj_t *scaleWidget;
lv_obj_t *scaleLabel;
lv_obj_t *turnByTurn;
lv_obj_t *turnDistLabel;
lv_obj_t *turnUnitLabel;
lv_obj_t *turnImg;
lv_obj_t *climbOverlay;
lv_obj_t *climbDistLabel;
lv_obj_t *climbGainLabel;
lv_obj_t *climbGradeLabel;
lv_obj_t *climbCanvas;
lv_obj_t *climbSegLabel        = nullptr;
lv_obj_t *climbCatLabel        = nullptr;
lv_obj_t *climbTotalDistLabel  = nullptr;
lv_obj_t *climbTotalGainLabel  = nullptr;
lv_obj_t *climbAvgGradeLabel   = nullptr;

LV_IMG_DECLARE(straight);
LV_IMG_DECLARE(slleft);
LV_IMG_DECLARE(slright);
LV_IMG_DECLARE(tleft);
LV_IMG_DECLARE(tright);
LV_IMG_DECLARE(uleft);
LV_IMG_DECLARE(uright);
LV_IMG_DECLARE(finish);
LV_IMG_DECLARE(outtrack);

/**
 * @brief Pre-scaled copy of an icon source.
 */
struct ScaledIcon
{
    const void *src;      /**< Original image source (descriptor or file path) */
    int32_t scale;        /**< LVGL scale the copy was rendered at */
    lv_draw_buf_t buf;    /**< ARGB8888 buffer holding the scaled icon */
};

static constexpr int scaledIconSlots = 17;      /**< Icons that can be pre-scaled */
static ScaledIcon scaledIcons[scaledIconSlots]; /**< Pre-scaled icon cache */
static int scaledIconCount = 0;                 /**< Used cache slots */

/**
 * @brief Render an icon once at the given scale into a PSRAM buffer.
 *
 * @details Returns the cached copy if it exists; nullptr at 1x, or if the source cannot be read, the cache is
 *          full or PSRAM is not available.
 *
 * @param src Image source (descriptor or file path).
 * @param scale LVGL scale (LV_SCALE_NONE = 1x).
 * @return Draw buffer with the scaled icon, or nullptr.
 */
static lv_draw_buf_t *getScaledIcon(const void *src, int32_t scale)
{
    if (scale == LV_SCALE_NONE)
        return nullptr;
    for (int i = 0; i < scaledIconCount; i++)
    {
        if (scaledIcons[i].src == src && scaledIcons[i].scale == scale)
            return &scaledIcons[i].buf;
    }
    if (scaledIconCount >= scaledIconSlots)
        return nullptr;

    lv_image_header_t header;
    if (lv_image_decoder_get_info(src, &header) != LV_RESULT_OK)
        return nullptr;

    uint32_t width = header.w * scale / LV_SCALE_NONE;
    uint32_t height = header.h * scale / LV_SCALE_NONE;
    if (width == 0 || height == 0)
        return nullptr;
    uint32_t stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_ARGB8888);
    uint32_t dataSize = stride * height;
    void *data = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, dataSize, MALLOC_CAP_SPIRAM);
    if (data == nullptr)
        return nullptr;

    ScaledIcon *icon = &scaledIcons[scaledIconCount];
    lv_draw_buf_init(&icon->buf, width, height, LV_COLOR_FORMAT_ARGB8888, stride, data, dataSize);
    lv_draw_buf_clear(&icon->buf, NULL);

    lv_obj_t *canvas = lv_canvas_create(lv_layer_sys());
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_HIDDEN);
    lv_canvas_set_draw_buf(canvas, &icon->buf);
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);
    dsc.src = src;
    dsc.scale_x = scale;
    dsc.scale_y = scale;
    lv_area_t area = {0, 0, (int32_t)header.w - 1, (int32_t)header.h - 1};
    lv_draw_image(&layer, &dsc, &area);
    lv_canvas_finish_layer(canvas, &layer);
    lv_obj_delete(canvas);

    icon->src = src;
    icon->scale = scale;
    scaledIconCount++;
    return &icon->buf;
}

/**
 * @brief Extend the draw area of a pre-scaled icon that overflows its object.
 *
 * @param e LVGL event (LV_EVENT_REFR_EXT_DRAW_SIZE).
 */
static void scaledIconExtDrawEvent(lv_event_t *e)
{
    lv_obj_t *img = (lv_obj_t *)lv_event_get_current_target(e);
    int32_t width = lv_image_get_src_width(img);
    int32_t height = lv_image_get_src_height(img);
    if (lv_image_get_rotation(img) != 0)
        width = height = lv_sqrt32(width * width + height * height) + 1;
    int32_t overflowX = (width - lv_obj_get_width(img) + 1) / 2;
    int32_t overflowY = (height - lv_obj_get_height(img) + 1) / 2;
    int32_t overflow = LV_MAX(overflowX, overflowY);
    if (overflow > 0)
        lv_event_set_ext_draw_size(e, overflow);
}

/**
 * @brief Set an image source drawn at the given scale, rendering the scaled copy once.
 *
 * @details The object keeps the size and position it had with lv_image_set_scale(), so layouts and touch areas do
 *          not change. Falls back to lv_image_set_scale() if the copy cannot be made.
 *
 * @param img LVGL image object.
 * @param src Image source (descriptor or file path).
 * @param scale LVGL scale (LV_SCALE_NONE = 1x).
 */
void setScaledIcon(lv_obj_t *img, const void *src, int32_t scale)
{
    lv_draw_buf_t *buf = getScaledIcon(src, scale);
    if (buf == nullptr)
    {
        lv_image_set_src(img, src);
        lv_image_set_scale(img, scale);
        return;
    }

    lv_image_header_t header;
    lv_image_decoder_get_info(src, &header);
    lv_image_set_src(img, buf);
    lv_image_set_scale(img, LV_SCALE_NONE);
    // lv_image centres its content, as the old pivot-centred scale did
    lv_obj_set_size(img, header.w, header.h);
    lv_obj_remove_event_cb(img, scaledIconExtDrawEvent);
    lv_obj_add_event_cb(img, scaledIconExtDrawEvent, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
    lv_obj_refresh_ext_draw_size(img);
}

/**
 * @brief Set the turn-by-turn icon.
 *
 * @param src Turn icon image descriptor.
 */
void setTurnIcon(const void *src)
{
    setScaledIcon(turnImg, src, iconScale);
}

/**
 * @brief Registers the standard drag/edit/unselect event callbacks on a widget object.
 *
 * @param obj  LVGL object to register events on.
 * @param tag  String tag passed as user data to drag and unselect callbacks.
 */
static void registerWidgetEvents(lv_obj_t *obj, const char *tag)
{
    lv_obj_add_event_cb(obj, editWidget, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(obj, dragWidget, LV_EVENT_PRESSING, (char *)tag);
    lv_obj_add_event_cb(obj, unselectWidget, LV_EVENT_RELEASED, (char *)tag);
}

/**
 * @brief Observer callback for compass updates
 * 
 * @details Updates both the heading label and the compass image rotation, only while the reading is valid.
 * 
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void compassObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    if (lv_subject_get_int(&subject_compass_valid) == 0)
        return;

    int32_t heading_val = lv_subject_get_int(&subject_compass_heading);
    lv_label_set_text_fmt(compassHeading, "%5d\xC2\xB0", (int)heading_val);
    lv_image_set_rotation(compassImg, -(heading_val * 10));
}

/**
 * @brief Shows one of two objects and hides the other.
 *
 * @param shown Object to show.
 * @param hidden Object to hide.
 */
static void swapVisible(lv_obj_t *shown, lv_obj_t *hidden)
{
    lv_obj_remove_flag(shown, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(hidden, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Creates the icon shown while the compass has no valid reading.
 *
 * @param parent Widget that holds it.
 * @return Icon, hidden.
 */
static lv_obj_t *createCompassWarning(lv_obj_t *parent)
{
    lv_obj_t *icon = lv_label_create(parent);
    lv_label_set_text_static(icon, LV_SYMBOL_WARNING);
    lv_obj_set_style_text_font(icon, fontVeryLarge, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(0xFFB300), 0);
    lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
    return icon;
}

/**
 * @brief Observer callback for the validity of the compass, in the compass widget.
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void compassValidObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    const bool valid = lv_subject_get_int(subject) != 0;
    swapVisible(valid ? compassArrow : compassWarn, valid ? compassWarn : compassArrow);
    lv_obj_set_style_opa(compassImg, valid ? LV_OPA_COVER : LV_OPA_30, 0);
    if (valid)
        compassObserverCb(observer, subject);
    else
        lv_label_set_text_static(compassHeading, "---\xC2\xB0");
}

/**
 * @brief Observer callback for position updates (Atomic & Thread-safe)
 * 
 * @details Formats and updates Latitude or Longitude labels from scaled integers.
 * 
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void positionObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    lv_obj_t *label = (lv_obj_t *)lv_observer_get_target_obj(observer);
    int32_t val = lv_subject_get_int(subject);
    float f = (float)val / 1000000.0f;
    
    if (subject == &subject_lat)
        lv_label_set_text(label, latFormatString(f));
    else
        lv_label_set_text(label, lonFormatString(f));
}

/**
 * @brief Edit Screen Event (drag widgets)
 * 
 * @param event Pointer to the LVGL event structure  
 */
void editWidget(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_LONG_PRESSED)
        canMoveWidget = true;
}

/**
 * @brief Unselect widget
 *
 * @param event Pointer to the LVGL event structure
 */
void unselectWidget(lv_event_t *event)
{
    if (canMoveWidget)
    {
        lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(event);
        if (widgetSelected)
        {
            objUnselect(obj);
            char *widget = (char *)lv_event_get_user_data(event);
            saveWidgetPos(widget, newX, newY);
            widgetSelected = false;
        }
        canMoveWidget = false;
        lv_obj_add_flag(tilesScreen, LV_OBJ_FLAG_SCROLLABLE);
    }
}

/**
 * @brief Drag widget event
 *
 * @param event Pointer to the LVGL event structure
 */
void dragWidget(lv_event_t *event)
{
    if (canMoveWidget)
    {
        lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(event);
        if (!widgetSelected)
        {
            objSelect(obj);
            lv_obj_remove_flag(tilesScreen, LV_OBJ_FLAG_SCROLLABLE);
            widgetSelected = true;
        }
        
        lv_indev_t *indev = lv_indev_active();
        if (indev == NULL)
            return;
            
        lv_point_t vect;
        lv_indev_get_vect(indev, &vect);
        int32_t x = lv_obj_get_x(obj) + vect.x;
        int32_t y = lv_obj_get_y(obj) + vect.y;
        int32_t width = lv_obj_get_width(obj);
        int32_t height = lv_obj_get_height(obj);
        
        if (x > 0 && y > 0 && (x + width) < TFT_WIDTH && (y + height) < TFT_HEIGHT - 25)
        {
            lv_obj_set_pos(obj, x, y);
            newX = x;
            newY = y;
        }
    }
}

/**
 * @brief Position widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void positionWidget(lv_obj_t *screen)
{
    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_set_height(obj, 40 * scale);
    lv_obj_set_pos(obj, coordPosX, coordPosY);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(obj, 6 * scale, 0);
    lv_obj_set_style_pad_right(obj, 8 * scale, 0);
    lv_obj_set_style_pad_gap(obj, 8 * scale, 0);
    lv_obj_set_style_pad_all(obj, 2 * scale, 0);

    LV_IMG_DECLARE(pin);
    lv_obj_t *img = lv_image_create(obj);
    lv_image_set_src(img, &pin);
    lv_image_set_scale(img, iconScale);

    lv_obj_t *colCoords = lv_obj_create(obj);
    lv_obj_remove_style_all(colCoords);
    lv_obj_remove_flag(colCoords, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(colCoords, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(colCoords, LV_SIZE_CONTENT);
    lv_obj_set_height(colCoords, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(colCoords, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(colCoords, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(colCoords, 0, 0);

    latitude = lv_label_create(colCoords);
    lv_obj_set_style_text_font(latitude, fontMedium, 0);
    lv_subject_add_observer_obj(&subject_lat, positionObserverCb, latitude, NULL);

    longitude = lv_label_create(colCoords);
    lv_obj_set_style_text_font(longitude, fontMedium, 0);
    lv_subject_add_observer_obj(&subject_lon, positionObserverCb, longitude, NULL);

    lv_obj_set_width(obj, LV_SIZE_CONTENT);
    
    objUnselect(obj);
    registerWidgetEvents(obj, "Coords_");
}

/**
 * @brief Compass widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void compassWidget(lv_obj_t *screen)
{
    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_set_size(obj, 200 * scale, 200 * scale);
    lv_obj_set_pos(obj, compassPosX, compassPosY);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    
    LV_IMG_DECLARE(arrow);
    lv_obj_t *img = lv_image_create(obj);
    lv_image_set_src(img, &arrow);
    lv_obj_align(img, LV_ALIGN_CENTER, 0, (int)(-30 * scale));
    lv_image_set_scale(img, iconScale);
    lv_obj_update_layout(img);
    compassArrow = img;
    compassWarn = createCompassWarning(obj);
    lv_obj_align(compassWarn, LV_ALIGN_CENTER, 0, (int)(-30 * scale));

    LV_IMG_DECLARE(bruj);
    compassImg = lv_image_create(obj);
    lv_image_set_src(compassImg, &bruj);
    lv_image_set_scale(compassImg, iconScale);
    lv_obj_update_layout(compassImg);
    lv_obj_align_to(compassImg, obj, LV_ALIGN_CENTER, 0, 0);   
    lv_image_set_pivot(compassImg, 100, 100);
    
    compassHeading = lv_label_create(obj);
    lv_obj_set_height(compassHeading, LV_SIZE_CONTENT);
    lv_obj_align(compassHeading, LV_ALIGN_CENTER, 0, (int)(20 * scale));
    lv_obj_set_style_text_font(compassHeading, fontVeryLarge, 0);
    lv_label_set_text_static(compassHeading, "---\xC2\xB0");
    
    lv_subject_add_observer_obj(&subject_compass_heading, compassObserverCb, obj, NULL);
    lv_subject_add_observer_obj(&subject_compass_valid, compassValidObserverCb, obj, NULL);
    
    objUnselect(obj);
    registerWidgetEvents(obj, "Compass_");
}

/**
 * @brief Altitude widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void altitudeWidget(lv_obj_t *screen)
{
    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_set_height(obj, 40 * scale);
    lv_obj_set_pos(obj, altitudePosX, altitudePosY);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(obj, 8 * scale, 0);
    lv_obj_set_style_pad_gap(obj, 12 * scale, 0);

    LV_IMG_DECLARE(altit);
    lv_obj_t *img = lv_image_create(obj);
    lv_image_set_src(img, &altit);
    lv_image_set_scale(img, iconScale);
    lv_obj_update_layout(img);

    int calculatedWidth;
    calculatedWidth = (int)(52.0f * scale + 4.0f * fontLargeMedium->line_height);
    lv_obj_set_width(obj, calculatedWidth);

    altitude = lv_label_create(obj);
    lv_obj_set_style_text_font(altitude, fontLargeMedium, 0);
    lv_label_bind_text(altitude, &subject_altitude, "%d m.");
    lv_obj_update_layout(altitude);
    
    objUnselect(obj);
    registerWidgetEvents(obj, "Altitude_");
}

/**
 * @brief Speed widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void speedWidget(lv_obj_t *screen)
{
    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_set_height(obj, 40 * scale);
    lv_obj_set_pos(obj, speedPosX, speedPosY);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(obj, 8 * scale, 0);
    lv_obj_set_style_pad_gap(obj, 12 * scale, 0);

    LV_IMG_DECLARE(speedIcon);
    lv_obj_t *img = lv_image_create(obj);
    lv_image_set_src(img, &speedIcon);
    lv_image_set_scale(img, iconScale);
    lv_obj_update_layout(img);

    int calculatedWidth;
    calculatedWidth = (int)(52.0f * scale + 5.0f * fontLargeMedium->line_height);
    lv_obj_set_width(obj, calculatedWidth);

    speedLabel = lv_label_create(obj);
    lv_obj_set_style_text_font(speedLabel, fontLargeMedium, 0);
    lv_label_bind_text(speedLabel, &subject_speed, "%d Km/h");
    lv_obj_update_layout(speedLabel);
    
    objUnselect(obj);
    registerWidgetEvents(obj, "Speed_");
}

/**
 * @brief Sunrise/Sunset widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void sunWidget(lv_obj_t *screen)
{
    LV_IMG_DECLARE(sunrise);
    LV_IMG_DECLARE(sunset);

    int calculatedWidth;
    calculatedWidth = (int)(40.0f * scale + 3.2f * fontMedium->line_height);

    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_set_size(obj, calculatedWidth, 60 * scale);
    lv_obj_set_pos(obj, sunPosX, sunPosY);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(obj, 2 * scale, 0);
    lv_obj_set_style_pad_all(obj, 2 * scale, 0);

    lv_obj_t *rowRise = lv_obj_create(obj);
    lv_obj_remove_style_all(rowRise);
    lv_obj_remove_flag(rowRise, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(rowRise, LV_PCT(100));
    lv_obj_set_height(rowRise, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(rowRise, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rowRise, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(rowRise, 12 * scale, 0);

    lv_obj_t *imgRise = lv_image_create(rowRise);
    lv_image_set_src(imgRise, &sunrise);
    lv_image_set_scale(imgRise, iconScale);

    sunriseLabel = lv_label_create(rowRise);
    lv_obj_set_style_text_font(sunriseLabel, fontMedium, 0);
    lv_label_set_text_static(sunriseLabel, "--:--");

    lv_obj_t *rowSet = lv_obj_create(obj);
    lv_obj_remove_style_all(rowSet);
    lv_obj_remove_flag(rowSet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(rowSet, LV_PCT(100));
    lv_obj_set_height(rowSet, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(rowSet, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rowSet, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(rowSet, 12 * scale, 0);

    lv_obj_t *imgSet = lv_image_create(rowSet);
    lv_image_set_src(imgSet, &sunset);
    lv_image_set_scale(imgSet, iconScale);

    sunsetLabel = lv_label_create(rowSet);
    lv_obj_set_style_text_font(sunsetLabel, fontMedium, 0);
    lv_label_set_text_static(sunsetLabel, "--:--");

    objUnselect(obj);
    registerWidgetEvents(obj, "Sun_");
}

/**
 * @brief Map navigation arrow widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void navArrowWidget(lv_obj_t *screen)
{
    LV_IMG_DECLARE(navarrow);
    navArrow = lv_image_create(screen);
    setScaledIcon(navArrow, &navarrow, iconScale);
    lv_obj_align(navArrow, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(navArrow, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Map zoom widget
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created
 */
void mapZoomWidget(lv_obj_t *screen)
{
    const lv_font_t *widgetFont;
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    widgetFont = &lv_font_montserrat_22;
#else
    widgetFont = &lv_font_montserrat_20;
#endif

    zoomWidget = lv_obj_create(screen);
    lv_obj_set_size(zoomWidget, (int)(64 * scale), (int)(32 * scale));
    lv_obj_remove_flag(zoomWidget, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(zoomWidget, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(zoomWidget, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(zoomWidget, &styleMapWidget, 0);
    LV_IMG_DECLARE(zoomIcon);
    lv_obj_t *img = lv_image_create(zoomWidget);
    setScaledIcon(img, &zoomIcon, iconScale);
    zoomLabel = lv_label_create(zoomWidget);
    lv_obj_set_style_text_font(zoomLabel, widgetFont, 0);
    lv_label_set_text_fmt(zoomLabel, "%2d", zoom);
    lv_obj_add_flag(zoomWidget, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Create and configure the map speed widget.
 *
 * @param screen Pointer to the LVGL screen object where the map speed widget will be created.
 */
void mapSpeedWidget(lv_obj_t *screen)
{
    const lv_font_t *widgetFont;
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    widgetFont = &lv_font_montserrat_22;
#else
    widgetFont = &lv_font_montserrat_20;
#endif

    mapSpeed = lv_obj_create(screen);
    lv_obj_set_size(mapSpeed, (int)(100 * scale), (int)(32 * scale));
    lv_obj_remove_flag(mapSpeed, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(mapSpeed, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mapSpeed, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(mapSpeed, &styleMapWidget, 0);
    lv_obj_align(mapSpeed, LV_ALIGN_BOTTOM_LEFT, 0, -1);
    lv_obj_t *img = lv_image_create(mapSpeed);
    LV_IMG_DECLARE(mapspeed);
    setScaledIcon(img, &mapspeed, iconScale);
    mapSpeedLabel = lv_label_create(mapSpeed);
    lv_obj_set_style_text_font(mapSpeedLabel, widgetFont, 0);
    lv_label_set_text_fmt(mapSpeedLabel, "%3d", 0);
    lv_obj_add_flag(mapSpeed, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Observer callback for map mini-compass
 *
 * @details Updates the map mini compass image rotation based on the current heading. On a map moved by hand,
 *          placeNavArrow() turns it with the map.
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject containing the heading.
 */
static void miniCompassObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    lv_obj_t *img = (lv_obj_t *)lv_observer_get_target_obj(observer);
    if (img == NULL) 
        return;

    if (mapSet.compassRotation && lv_subject_get_int(&subject_map_state) == MAP_MODE_FOLLOW)
    {
        int32_t heading_val = lv_subject_get_int(subject);
        lv_image_set_rotation(img, -(heading_val * 10));
    }
}

/**
 * @brief Observer callback for the validity of the compass, in the map mini-compass.
 *
 * @details The warning takes the place of the rose, and only when the compass turns the map.
 *
 * @param observer Pointer to the observer.
 * @param subject Pointer to the subject.
 */
static void miniCompassValidObserverCb(lv_observer_t *observer, lv_subject_t *subject)
{
    const bool warn = mapSet.mapRotationComp && lv_subject_get_int(subject) == 0;
    swapVisible(warn ? mapCompassWarn : mapCompassImg, warn ? mapCompassImg : mapCompassWarn);
}

/**
 * @brief Map compass widget
 *
 * @param screen Pointer to the LVGL screen object where the map compass widget will be created.
 */
void mapCompassWidget(lv_obj_t *screen)
{
    miniCompass = lv_obj_create(screen);
    lv_obj_set_size(miniCompass, (int)(60 * scale), (int)(60 * scale));
    lv_obj_remove_flag(miniCompass, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_style(miniCompass, &styleMapWidget, 0);
    lv_obj_align(miniCompass, LV_ALIGN_TOP_RIGHT, 0, 0);
    mapCompassImg = lv_image_create(miniCompass);
    LV_IMG_DECLARE(compassMap);
    lv_image_set_src(mapCompassImg, &compassMap);
    lv_image_set_scale(mapCompassImg, iconScale);
    lv_obj_set_align(mapCompassImg, LV_ALIGN_CENTER);
    lv_obj_add_flag(miniCompass, LV_OBJ_FLAG_HIDDEN);
    lv_subject_add_observer_obj(&subject_heading, miniCompassObserverCb, mapCompassImg, NULL);
    mapCompassWarn = createCompassWarning(miniCompass);
    lv_obj_center(mapCompassWarn);
    lv_subject_add_observer_obj(&subject_compass_valid, miniCompassValidObserverCb, miniCompass, NULL);
}

/**
 * @brief Map scale widget
 *
 * @param screen Pointer to the LVGL screen object where the map scale widget will be created.
 */
void mapScaleWidget(lv_obj_t *screen)
{
    scaleWidget = lv_obj_create(screen);
    lv_obj_set_size(scaleWidget, (int)(100 * scale), (int)(32 * scale));
    lv_obj_remove_flag(scaleWidget, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(scaleWidget, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scaleWidget, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(scaleWidget, &styleMapWidget, 0);
    lv_obj_align(scaleWidget, LV_ALIGN_BOTTOM_LEFT, (int)(102 * scale), -1);
    lv_obj_add_flag(scaleWidget, LV_OBJ_FLAG_HIDDEN);
    scaleLabel = lv_label_create(scaleWidget);
    lv_obj_set_style_text_font(scaleLabel, fontSmall, 0);
    lv_label_set_text_fmt(scaleLabel, "%s", map_scale[zoom]);
    lv_obj_t *scaleBar = lv_scale_create(scaleWidget);
    lv_scale_set_mode(scaleBar, LV_SCALE_MODE_HORIZONTAL_BOTTOM);
    lv_scale_set_label_show(scaleBar, false);
    lv_obj_set_size(scaleBar, (int)(60 * scale), (int)(10 * scale));
    lv_scale_set_total_tick_count(scaleBar, 2);
    lv_scale_set_major_tick_every(scaleBar, 2);
    lv_scale_set_range(scaleBar, 10, 20);
}

/**
 * @brief Turn By Turn Navigation widget
 *
 * @param screen Pointer to the LVGL screen object where the navigation widget will be created.
 */
void turnByTurnWidget(lv_obj_t *screen)
{
    turnByTurn = lv_obj_create(screen);
    lv_obj_set_size(turnByTurn, (int)(60 * scale), (int)(100 * scale));
    lv_obj_remove_flag(turnByTurn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(turnByTurn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(turnByTurn, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(turnByTurn, &styleMapWidget, 0);
    lv_obj_align(turnByTurn, LV_ALIGN_TOP_RIGHT, 0, (int)(65 * scale));
    turnImg = lv_image_create(turnByTurn);
    // Turn icons are swapped from navTask: render every copy here, in the GUI context
    const lv_image_dsc_t *turnIcons[] = {&slleft, &slright, &tleft, &tright, &uleft, &uright, &finish, &outtrack};
    for (const lv_image_dsc_t *icon : turnIcons)
        getScaledIcon(icon, iconScale);
    setTurnIcon(&straight);
    const lv_font_t *widgetFont;
#if defined(EXTRA_LARGE_SCREEN) || defined(T4_S3)
    widgetFont = &lv_font_montserrat_22;
#else
    widgetFont = &lv_font_montserrat_18;
#endif

    turnDistLabel = lv_label_create(turnByTurn);
    lv_obj_set_style_text_font(turnDistLabel, widgetFont, 0);
    lv_label_set_text_static(turnDistLabel, "0");
    turnUnitLabel = lv_label_create(turnByTurn);
    lv_obj_set_style_text_font(turnUnitLabel, widgetFont, 0);
    lv_label_set_text_static(turnUnitLabel, "m");
    lv_obj_add_flag(turnByTurn, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief climb overlay widget
 *
 * @details Semi-transparent bar anchored at the bottom of the map tile.
 *          Shows remaining climb distance, elevation gain, current grade,
 *          and an elevation-profile canvas. Hidden by default; shown/hidden
 *          by the climb observer in mainScr.cpp.
 *
 * @param screen Pointer to the LVGL screen object where the widget will be created.
 */
void climbWidget(lv_obj_t *screen)
{
    static const int canvasH   = (int)(70 * scale);
    static const int padV      = (int)(4 * scale);
    static const int bottomOff = (int)(37 * scale);
    static const int canvasW   = TFT_WIDTH - 8;

    climbOverlay = lv_obj_create(screen);
    lv_obj_set_width(climbOverlay, TFT_WIDTH);
    lv_obj_set_height(climbOverlay, LV_SIZE_CONTENT);
    lv_obj_remove_flag(climbOverlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(climbOverlay, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_style(climbOverlay, &styleMapWidget, 0);
    lv_obj_set_style_pad_ver(climbOverlay, padV, 0);
    lv_obj_set_style_pad_hor(climbOverlay, (int)(4 * scale), 0);
    lv_obj_set_flex_flow(climbOverlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(climbOverlay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(climbOverlay, padV, 0);
    lv_obj_align(climbOverlay, LV_ALIGN_BOTTOM_MID, 0, -bottomOff);

    // Static row: total dist | total gain | avg grade | category | segment N/M
    lv_obj_t *rowStatic = lv_obj_create(climbOverlay);
    lv_obj_set_width(rowStatic, lv_pct(100));
    lv_obj_set_height(rowStatic, LV_SIZE_CONTENT);
    lv_obj_remove_flag(rowStatic, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(rowStatic, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_opa(rowStatic, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rowStatic, 0, 0);
    lv_obj_set_style_pad_all(rowStatic, 0, 0);
    lv_obj_set_flex_flow(rowStatic, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rowStatic, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    auto makeLabel = [](lv_obj_t *parent, lv_obj_t *&out, const lv_font_t *font, const char *initText)
    {
        out = lv_label_create(parent);
        lv_obj_set_style_text_font(out, font, 0);
        lv_obj_set_style_text_color(out, lv_color_white(), 0);
        lv_label_set_text_static(out, initText);
    };

    makeLabel(rowStatic, climbTotalDistLabel,  fontSmall,  "---km");
    makeLabel(rowStatic, climbTotalGainLabel,  fontSmall,  "---m D+");
    makeLabel(rowStatic, climbAvgGradeLabel,   fontSmall,  "avg -.-");
    makeLabel(rowStatic, climbCatLabel,        fontSmall,  "");
    makeLabel(rowStatic, climbSegLabel,        fontSmall,  "-/-");

    // Dynamic row: remaining dist | remaining gain | current grade
    lv_obj_t *row = lv_obj_create(climbOverlay);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    makeLabel(row, climbDistLabel,  fontMedium, LV_SYMBOL_UP " ---m");
    makeLabel(row, climbGainLabel,  fontMedium, "--m D+");
    makeLabel(row, climbGradeLabel, fontMedium, "-.-% ");

    // Elevation profile canvas — buffer set by buildClimbProfile() in mainScr.cpp
    climbCanvas = lv_canvas_create(climbOverlay);
    lv_obj_set_width(climbCanvas, canvasW);
    lv_obj_set_height(climbCanvas, canvasH);
    lv_obj_set_style_bg_opa(climbCanvas, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(climbCanvas, 0, 0);

    lv_obj_add_flag(climbOverlay, LV_OBJ_FLAG_HIDDEN);
}
