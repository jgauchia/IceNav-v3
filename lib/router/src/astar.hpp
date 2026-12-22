/**
 * @file astar.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  A* routing algorithm with Haversine heuristic
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once
#include "routeReader.hpp"
#include "globalGpxDef.h"

TrackVector astarRoute(const RouteReader& graph, uint32_t srcNode, uint32_t dstNode, float maxSpeedKmh = 130.0f);
