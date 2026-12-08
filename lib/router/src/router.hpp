/**
 * @file router.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Public router interface — load graph and compute A* route
 * @version 0.3.3
 * @date 2026-10
 */

#pragma once
#include <mutex>
#include "routeReader.hpp"
#include "astar.hpp"
#include "globalGpxDef.h"

/** @brief Outcome of a route request. */
enum class RouterResult
{
    OK,
    NO_PATH,
    LOAD_ERROR,
};

/** @brief Computes A* routes, loading the graph of the active profile; route() is serialised. */
class Router
{
public:
    RouterResult route(float srcLat, float srcLon,
                       float dstLat, float dstLon,
                       TrackVector& outTrack);

private:
    RouteReader loader;
    const char* loadedPath = "";  /**< Graph file currently held by the loader */
    std::mutex routeLock; /**< Serialises route() across tasks */
};

extern Router router;
