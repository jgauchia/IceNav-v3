/**
 * @file navDialogs.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - Navigation menu, arrival notice and end of the navigation
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <lvgl.h>

bool isNavigating();
void endNavigation();
void notifyArrival();
void createNavDialogs(lv_event_cb_t recordCb);
void showNavMenu(lv_obj_t *anchor);
void askReplaceNavigation(const char *name, void (*onAccept)());
