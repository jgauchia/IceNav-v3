/**
 * @file routeReader.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  ROUTE.bin reader on top of a block cache in PSRAM
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once
#include <cstdio>
#include <cstdint>
#include <vector>
#include "routeBinFormat.hpp"
#include "routeCache.hpp"

static constexpr uint32_t MAX_EDGES_PER_NODE = 64;

/** @brief Reader of ROUTE.bin: keeps the cell index and the turn table, and reads the rest on demand. */
class RouteReader
{
public:
    bool     load(const char* path);
    void     unload();
    /** @brief True once a graph file has been loaded. */
    bool     isLoaded() const { return loaded; }

    uint32_t nearestNode(float lat, float lon) const;
    bool     getNode(uint32_t gi, RouteNode& outNode) const;
    bool     getNodeCoords(uint32_t gi, float& lat, float& lon) const;
    bool     getEdgesForNode(uint32_t gi, RouteEdge* buf, uint32_t& count, uint32_t& firstEdge) const;

    // Turn restrictions (global edge index space).
    bool     hasTurns(uint32_t viaNode) const;
    bool     isTurnForbidden(uint32_t viaNode, uint32_t inEdge, uint32_t outEdge) const;

    /** @brief Cache of the file, which also hands out the memory of the route search. */
    RouteCache& blockCache() const { return cache; }

private:
    std::vector<CellIndexEntry>  cellIndex;
    std::vector<TurnRestriction> turnRestrictions; // sorted by via_node
    std::vector<uint32_t>        cellEdgeBase;     // global edge index base per cell, plus the total at the end
    mutable RouteCache           cache;

    FILE*    file           = nullptr;
    uint32_t dataBaseOffset = 0;  // byte offset in file where cell data blocks start
    bool     loaded         = false;

    // Fills cellEdgeBase from the data offsets. Returns false when the file is damaged.
    bool buildEdgeBase(uint32_t dataSize);

    /** @brief Number of edges of a cell. */
    uint32_t cellEdgeCount(uint32_t cellIdx) const { return cellEdgeBase[cellIdx + 1] - cellEdgeBase[cellIdx]; }

    // Returns cell index for the global node gi, or UINT32_MAX if not found.
    uint32_t cellForNode(uint32_t gi) const;

    // First turn restriction whose via_node is not lower than the given one.
    std::vector<TurnRestriction>::const_iterator firstTurn(uint32_t viaNode) const;

    uint32_t closestNode(float lat, float lon, const std::vector<uint32_t>& skipped) const;
    bool     isIsolated(uint32_t node, std::vector<uint32_t>& stretch) const;
};
