/**
 * @file router.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Router implementation — combines RouteReader and A*
 * @version 0.3.3
 * @date 2026-10
 */

#include "router.hpp"
#include "esp_timer.h"
#include "esp_log.h"
#include "settings.hpp"
#include "PsramAllocator.hpp"
#include <cstring>

static const char* TAG_ROUTER = "ROUTER";

Router router;

/**
 * @brief Compute an A* route from source to destination coordinates.
 *
 * Loads the graph of the active profile when needed and preloads src↔dst bbox pages.
 * Finds the nearest graph node to each coordinate, runs A*, and returns
 * the resulting TrackVector.
 *
 * @details Called from the GUI task and from navTask, so calls are serialised.
 *
 * @param srcLat   Source latitude in degrees
 * @param srcLon   Source longitude in degrees
 * @param dstLat   Destination latitude in degrees
 * @param dstLon   Destination longitude in degrees
 * @param outTrack Output TrackVector filled with route waypoints
 * @return RouterResult::OK on success, error code otherwise
 */
RouterResult Router::route(float srcLat, float srcLon,
                           float dstLat, float dstLon,
                           TrackVector& outTrack)
{
    // lock_guard also releases the lock when a std::bad_alloc unwinds
    const std::lock_guard<std::mutex> lock(routeLock);

    // Without PSRAM to spare the graph does not stay between routes: it takes about 1 MB from the map.
    struct GraphRelease
    {
        RouteReader& graph;
        ~GraphRelease()
        {
            if (!hasSparePsram())
                graph.unload();
        }
    } release{loader};

    int64_t tStart = esp_timer_get_time();

    const char* graphPath = routeBinPath(navSet.routeSpeed);
    if (!loader.isLoaded() || strcmp(graphPath, loadedPath) != 0)
    {
        if (!loader.load(graphPath))
            return RouterResult::LOAD_ERROR;
        loadedPath = graphPath;
        ESP_LOGI(TAG_ROUTER, "graph loaded: %s", graphPath);
    }

    loader.preloadPoint(srcLat, srcLon);
    loader.preloadPoint(dstLat, dstLon);

    uint32_t srcNode = loader.nearestNode(srcLat, srcLon);
    uint32_t dstNode = loader.nearestNode(dstLat, dstLon);

    ESP_LOGI(TAG_ROUTER, "route (%.5f,%.5f)->(%.5f,%.5f): nodes %u->%u",
             srcLat, srcLon, dstLat, dstLon, srcNode, dstNode);

    if (srcNode == NODE_NONE || dstNode == NODE_NONE)
    {
        ESP_LOGW(TAG_ROUTER, "No cached node near origin (%d) or destination (%d); route skipped",
                 (srcNode != NODE_NONE), (dstNode != NODE_NONE));
        return RouterResult::NO_PATH;
    }

    outTrack = astarRoute(loader, srcNode, dstNode, (float)navSet.routeSpeed);

    int64_t tEnd = esp_timer_get_time();
    int64_t elapsedUs = tEnd - tStart;
    ESP_LOGI(TAG_ROUTER, "route (%.5f,%.5f)->(%.5f,%.5f): nodes %u->%u, %lld us (%lld ms), waypoints=%u",
             srcLat, srcLon, dstLat, dstLon,
             srcNode, dstNode,
             elapsedUs, elapsedUs / 1000,
             (unsigned)outTrack.size());

    if (outTrack.empty())
        return RouterResult::NO_PATH;

    return RouterResult::OK;
}
