/**
 * @file gpxScr.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  LVGL - GPX list screen
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include "mainScr.hpp"
#include "storage.hpp"
#include "gpxParser.hpp"
#include "optionsPanel.hpp"

extern char gpxFileFolder[128];  /**< GPX file folder path */
extern bool gpxTrack;         /**< Track mode flag */
extern bool gpxWaypoint;      /**< Waypoint mode flag */

void loadMainScreen();
void updateWaypoint(uint8_t action);

void gpxListEvent(lv_event_t * event);
void createGpxListScreen();
void updateGpxListScreen();
void setGpxListTitle(const char *title);
void restoreDestination();
