/**
 * @file lvglSubjects.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL Observer Pattern - Implementation of telemetry subjects
 * @version 0.4.0
 * @date 2026-12
 */

#include "lvglSubjects.hpp"
#include "freertos/task.h"
#include "../../gps/gps.hpp"
#include "../../bme/bme.hpp"
#include "../../sensors/src/sensors.hpp"
#include "../../settings/settings.hpp"
#include <time.h>

lv_subject_t subject_heading;
lv_subject_t subject_compass_heading;
lv_subject_t subject_compass_valid;
lv_subject_t subject_battery;
lv_subject_t subject_speed;
lv_subject_t subject_altitude;
lv_subject_t subject_lat;
lv_subject_t subject_lon;
lv_subject_t subject_time;
lv_subject_t subject_sats;
lv_subject_t subject_pdop;
lv_subject_t subject_hdop;
lv_subject_t subject_vdop;
lv_subject_t subject_sats_data_trigger;
lv_subject_t subject_fix_mode;
lv_subject_t subject_is_fixed;
lv_subject_t subject_wifi;
lv_subject_t subject_map_state;
lv_subject_t subject_map_offset_x;
lv_subject_t subject_map_offset_y;
lv_subject_t subject_sunrise;
lv_subject_t subject_rerouting;
lv_subject_t subject_climb_active;
lv_subject_t subject_climb_dist;
lv_subject_t subject_climb_gain;
lv_subject_t subject_climb_grade;
lv_subject_t subject_climb_idx;
lv_subject_t subject_climb_seg;
lv_subject_t subject_climb_total;
lv_subject_t subject_climb_cat;
lv_subject_t subject_climb_avg_grade;
lv_subject_t subject_climb_total_dist;
lv_subject_t subject_climb_total_gain;
lv_subject_t subject_climb_approaching;
lv_subject_t subject_map_3d;
lv_subject_t subject_nmea_debug_trigger;

#ifdef ENABLE_TEMP
lv_subject_t subject_temp;
#endif

volatile bool canMoveWidget = false;

/**
 * @brief Set an integer subject serialising the observer callbacks with lvgl_mutex.
 *
 * @details GPS and navigation tasks publish telemetry by setting subjects, and the observers
 *          they trigger run inside the publisher, not in the GUI task. Those observers write to
 *          LVGL objects, so without the mutex they race with lv_timer_handler on the other core.
 *          When the mutex cannot be taken the update is dropped instead of blocking the sensor
 *          task: the next cycle refreshes the same value.
 *
 * @param subject    Subject to update.
 * @param value      New integer value.
 * @param timeout_ms Wait budget for lvgl_mutex; 0 skips the update instead of waiting.
 * @return true when the value was applied, false when it was dropped.
 */
bool lvglSetSubjectInt(lv_subject_t *subject, int32_t value, uint32_t timeout_ms)
{
    if (lvgl_mutex == nullptr)
    {
        lv_subject_set_int(subject, value);
        return true;
    }

    if (xSemaphoreGetMutexHolder(lvgl_mutex) == xTaskGetCurrentTaskHandle())
    {
        lv_subject_set_int(subject, value);
        return true;
    }

    if (xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
        return false;

    lv_subject_set_int(subject, value);
    xSemaphoreGive(lvgl_mutex);
    return true;
}

/**
 * @brief Initialize all telemetry subjects
 */
void initLvglSubjects()
{
    lv_subject_init_int(&subject_heading, 0);
    lv_subject_init_int(&subject_compass_heading, 0);
    lv_subject_init_int(&subject_compass_valid, sensors().headingValid() ? 1 : 0);
    lv_subject_init_int(&subject_battery, 0);
    lv_subject_init_int(&subject_speed, 0);
    lv_subject_init_int(&subject_altitude, 0);
    lv_subject_init_int(&subject_lat, 0);
    lv_subject_init_int(&subject_lon, 0);
    lv_subject_init_int(&subject_time, 0);
    lv_subject_init_int(&subject_sats, 0);
    lv_subject_init_int(&subject_pdop, 0);
    lv_subject_init_int(&subject_hdop, 0);
    lv_subject_init_int(&subject_vdop, 0);
    lv_subject_init_int(&subject_sats_data_trigger, 0);
    lv_subject_init_int(&subject_fix_mode, 0);
    lv_subject_init_int(&subject_is_fixed, 0);
    lv_subject_init_int(&subject_wifi, 0);
    lv_subject_init_int(&subject_map_state, 0);
    lv_subject_init_int(&subject_map_offset_x, 0);
    lv_subject_init_int(&subject_map_offset_y, 0);
    lv_subject_init_int(&subject_sunrise, 0);
    lv_subject_init_int(&subject_rerouting, 0);
    lv_subject_init_int(&subject_climb_active, 0);
    lv_subject_init_int(&subject_climb_dist, 0);
    lv_subject_init_int(&subject_climb_gain, 0);
    lv_subject_init_int(&subject_climb_grade, 0);
    lv_subject_init_int(&subject_climb_idx,         0);
    lv_subject_init_int(&subject_climb_seg,         0);
    lv_subject_init_int(&subject_climb_total,       0);
    lv_subject_init_int(&subject_climb_cat,         0);
    lv_subject_init_int(&subject_climb_avg_grade,   0);
    lv_subject_init_int(&subject_climb_total_dist,  0);
    lv_subject_init_int(&subject_climb_total_gain,  0);
    lv_subject_init_int(&subject_climb_approaching, 0);
    lv_subject_init_int(&subject_map_3d, 0);
    lv_subject_init_int(&subject_nmea_debug_trigger, 0);

    #ifdef ENABLE_TEMP
    {
        if (sensors().hasAmbient())
        {
            AmbientData ambient;
            sensors().readAmbient(ambient);
            lv_subject_init_int(&subject_temp, (int32_t)(ambient.temperature + tempOffset));
        }
        else
            lv_subject_init_int(&subject_temp, 0);
    }
    #endif
}

/**
 * @brief Manually trigger all telemetry observers
 */
void notifyAllSubjects()
{
    lv_subject_notify(&subject_heading);
    lv_subject_notify(&subject_compass_heading);
    lv_subject_notify(&subject_compass_valid);
    lv_subject_notify(&subject_battery);
    lv_subject_notify(&subject_speed);
    lv_subject_notify(&subject_altitude);
    lv_subject_notify(&subject_lat);
    lv_subject_notify(&subject_lon);
    lv_subject_notify(&subject_time);
    lv_subject_notify(&subject_sats);
    lv_subject_notify(&subject_pdop);
    lv_subject_notify(&subject_hdop);
    lv_subject_notify(&subject_vdop);
    lv_subject_notify(&subject_sats_data_trigger);
    lv_subject_notify(&subject_fix_mode);
    lv_subject_notify(&subject_is_fixed);
    lv_subject_notify(&subject_wifi);
    lv_subject_notify(&subject_map_state);
    lv_subject_notify(&subject_map_offset_x);
    lv_subject_notify(&subject_map_offset_y);
    lv_subject_notify(&subject_sunrise);
    lv_subject_notify(&subject_climb_active);
    lv_subject_notify(&subject_climb_dist);
    lv_subject_notify(&subject_climb_gain);
    lv_subject_notify(&subject_climb_grade);

    #ifdef ENABLE_TEMP
    lv_subject_notify(&subject_temp);
    #endif
}
