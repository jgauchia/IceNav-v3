/**
 * @file navigation.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief Navigation functions
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <stdint.h>
#include <vector>
#include "globalGpxDef.h"
#include "gpsMath.hpp"
#include "lvgl.h"

/**
 * @brief Navigation configuration parameters
 *
 * @details Contains configurable parameters for navigation behavior.
 *          These values were previously hardcoded and are now configurable.
 */
struct NavConfig 
{
    int searchWindow = 100;          /**< Window size for local search in findClosestTrackPoint */
    float offTrackThreshold = 50.0f; /**< Distance threshold for off-track detection (meters) */
    int maxBackwardJump = 8;         /**< Maximum backward positions to prevent GPS noise jumps */
    uint32_t rerouteOffTimeMs = 30000u;  /**< Sustained off-track time that triggers an auto reroute (ms) */
    float    rerouteOffDistM  = 200.0f;  /**< Off-track travelled distance that triggers an auto reroute (meters) */
    uint32_t rerouteCooldownMs = 60000u; /**< Minimum gap between auto reroutes (ms) */
};

/**
 * @brief Persistent navigation state for turn-by-turn guidance.
 *
 * @details This structure maintains the state of the navigation system during GPX-based turn-by-turn routing.
 *          It tracks both current and upcoming turn indices and handles off-track situations gracefully.
 *          
 *          Fields:
 *          - lastTrackIdx: Index of the last closest track point matched to the user's current position.
 *          - lastSegment: Index of the first point of the track segment the user is on.
 *          - distAlong: Distance from the start of the track to the user, along the track, in meters.
 *          - nextTurnIdx: Index of the next turn point in the list of detected turns.
 *          - lastValidTurnIdx: Backup index of the last valid nextTurnIdx before going off-track, used to restore state.
 *          - isOffTrack: Flag indicating whether the user is currently considered off the track.
 *
 *          This structure should persist across navigation updates to manage context and prevent redundant alerts.
 */
struct NavState
{
    int lastTrackIdx = 0;
    int lastSegment = 0;
    float distAlong = 0.0f;
    int nextTurnIdx = 0;
    int lastValidTurnIdx = 0;
    bool isOffTrack = false;
    bool isFinished = false;
};

/** @brief Distance to the destination that counts as arrived (meters). */
inline constexpr float ARRIVAL_DIST_M = 30.0f;

/**
 * @brief Progress along the followed track, to tell its end from its start.
 */
struct ArrivalState
{
    bool started = false;    /**< The GPX track has been reached, the approach route does not count */
    bool circular = false;   /**< The track ends where it starts */
    bool wentAway = false;   /**< The user has been away from the end */
    bool reached = false;    /**< Arrival detected, waiting for the GUI thread to close the navigation */
    float remaining = 0.0f;  /**< Distance left when the track was reached (meters) */
    float travelled = 0.0f;  /**< Distance covered on the track since then (meters) */
    float refLat = 0.0f;     /**< Last position added to travelled (degrees) */
    float refLon = 0.0f;     /**< Last position added to travelled (degrees) */
};

void resetNavigationUI();
int findClosestTrackPoint(float userLat, float userLon, const TrackVector& track, int lastIdx, const NavConfig& config = NavConfig{});
void handleOffTrackCondition(float distToTrack, NavState& state, int closestIdx, const NavConfig& config = NavConfig{});
void advanceTurnIndex(const std::vector<TurnPoint>& turns, NavState& state);
void updateNavigation
(
    float userLat, float userLon,
    const TrackVector& track,
    const std::vector<TurnPoint>& turns,
    NavState& state,
    float minAngleForCurve,
    float warnDist,
    const NavConfig& config = NavConfig{}
);
bool isTrackArrival(float userLat, float userLon, const TrackVector& track, int gpxStart, const NavState& state, ArrivalState& arrival);
bool isRouteArrival(float userLat, float userLon, const TrackVector& track, const NavState& state, ArrivalState& arrival);
