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
 * @param src_lat   Source latitude in degrees
 * @param src_lon   Source longitude in degrees
 * @param dst_lat   Destination latitude in degrees
 * @param dst_lon   Destination longitude in degrees
 * @param out_track Output TrackVector filled with route waypoints
 * @return RouterResult::OK on success, error code otherwise
 */
RouterResult Router::route(float src_lat, float src_lon,
                           float dst_lat, float dst_lon,
                           TrackVector& out_track)
{
    // lock_guard also releases the lock when a std::bad_alloc unwinds
    const std::lock_guard<std::mutex> lock(routeLock);

    int64_t t_start = esp_timer_get_time();

    const char* graphPath = routeBinPath(navSet.routeSpeed);
    if (!loader.isLoaded() || strcmp(graphPath, loadedPath) != 0)
    {
        if (!loader.load(graphPath))
            return RouterResult::LOAD_ERROR;
        loadedPath = graphPath;
        ESP_LOGI(TAG_ROUTER, "graph loaded: %s", graphPath);
    }

    loader.preloadPoint(src_lat, src_lon);
    loader.preloadPoint(dst_lat, dst_lon);

    uint32_t src_node = loader.nearestNode(src_lat, src_lon);
    uint32_t dst_node = loader.nearestNode(dst_lat, dst_lon);

    ESP_LOGI(TAG_ROUTER, "route (%.5f,%.5f)->(%.5f,%.5f): nodes %u->%u",
             src_lat, src_lon, dst_lat, dst_lon, src_node, dst_node);

    if (src_node == NODE_NONE || dst_node == NODE_NONE)
    {
        ESP_LOGW(TAG_ROUTER, "No cached node near origin (%d) or destination (%d); route skipped",
                 (src_node != NODE_NONE), (dst_node != NODE_NONE));
        return RouterResult::NO_PATH;
    }

    out_track = astarRoute(loader, src_node, dst_node, (float)navSet.routeSpeed);

    int64_t t_end = esp_timer_get_time();
    int64_t elapsed_us = t_end - t_start;
    ESP_LOGI(TAG_ROUTER, "route (%.5f,%.5f)->(%.5f,%.5f): nodes %u->%u, %lld us (%lld ms), waypoints=%u",
             src_lat, src_lon, dst_lat, dst_lon,
             src_node, dst_node,
             elapsed_us, elapsed_us / 1000,
             (unsigned)out_track.size());

    if (out_track.empty())
        return RouterResult::NO_PATH;

    return RouterResult::OK;
}
