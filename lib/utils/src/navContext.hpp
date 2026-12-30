/**
 * @file navContext.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Shared navigation state aggregate
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <atomic>
#include <vector>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "navigation.hpp"
#include "climbAnalyzer.hpp"

/**
 * @brief Shared navigation state aggregate
 *
 * @details Groups the loaded track, its spatial index, detected turn points, climb profile,
 *          navigation progress and A* routing request state. Writing trackData or its derived
 *          members takes lvgl_mutex and routeMutex; reading takes either. Order: lvgl, map, route.
 */
struct NavContext
{
    TrackVector trackData;                  /**< Loaded track/route waypoints (PSRAM) */
    std::vector<TrackSegment> trackIndex;   /**< Spatial index of track segments */
    std::vector<TurnPoint> turnPoints;      /**< Detected turn points along the track */
    ClimbAnalyzer climbAnalyzer;            /**< Climb profile analyzer */
    NavState navState;                      /**< Navigation progress state */
    ArrivalState arrival;                   /**< Progress towards the end; survives a rejoin, unlike navState */
    float routeDstLat = 0.0f;               /**< Router destination latitude */
    float routeDstLon = 0.0f;               /**< Router destination longitude */
    char destName[64] = {};                 /**< Name of the waypoint or track being followed */
    std::atomic<bool> rerouteRequested {false}; /**< Flag to trigger A* route calculation */
    std::atomic<bool> wptNavActive {false};     /**< Waypoint navigation active: auto-reroute on deviation applies only to routed waypoint destinations */
    std::atomic<bool> trkNavActive {false};     /**< GPX track navigation active: a sustained deviation triggers an automatic rejoin to the nearest track point */
    int trackGpxStart = 0;                  /**< Index of the first GPX track point inside trackData (earlier points belong to the approach route) */
    SemaphoreHandle_t routeMutex = nullptr; /**< Track data lock for readers and writers */
};

extern NavContext navCtx;
