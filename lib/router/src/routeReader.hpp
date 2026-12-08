/**
 * @file routeReader.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  ROUTE.bin paged route reader with on-demand PSRAM cache
 * @version 0.3.3
 * @date 2026-10
 */

#pragma once
#include <cstdio>
#include <cstdint>
#include <vector>
#include <unordered_map>
#include "routeBinFormat.hpp"
#include "PsramAllocator.hpp"

static constexpr uint32_t MAX_EDGES_PER_NODE = 64;

// Maximum number of pages (subcells) to keep in PSRAM cache simultaneously.
// Each page holds nodes + edges for one 0.05°×0.05° cell.
// At ~1 MB free PSRAM and ~10-20 KB/page average, 48 pages ≈ 500–960 KB.
static constexpr uint32_t PAGE_CACHE_MAX = 48;

/** @brief Paged reader of ROUTE.bin with an LRU cache of cells in PSRAM. */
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
    bool     getEdgesForNode(uint32_t gi, RouteEdge* buf, uint32_t& count) const;
    void     preloadPoint(float lat, float lon) const;

    // Turn restrictions (global edge index space).
    uint32_t edgeGlobalOffset(uint32_t cellIdx, uint32_t relEdge) const;
    uint32_t edgeGlobalForNode(uint32_t gi, uint32_t relEdge) const;
    bool     isTurnForbidden(uint32_t viaNode, uint32_t inEdge, uint32_t outEdge) const;

private:
    /** @brief Nodes and edges of one cached cell. */
    struct PageData
    {
        std::vector<RouteNode, PsramAllocator<RouteNode>> nodes;
        std::vector<RouteEdge, PsramAllocator<RouteEdge>> edges;
        uint32_t lruStamp;      // incremented on each access
    };

    using PageMap = std::unordered_map<uint32_t, PageData,
                        std::hash<uint32_t>, std::equal_to<uint32_t>,
                        PsramAllocator<std::pair<const uint32_t, PageData>>>;

    std::vector<CellIndexEntry> cellIndex;
    std::vector<TurnRestriction> turnRestrictions;
    std::vector<uint32_t>       cellEdgeBase;   // global edge index base per cell
    mutable PageMap             pageCache;
    mutable uint32_t            lruClock = 0;

    mutable FILE*   file               = nullptr;
    uint32_t        dataBaseOffset     = 0;  // byte offset in file where cell data blocks start
    bool            loaded             = false;

    // Returns cell index for the global node gi, or UINT32_MAX if not found.
    uint32_t cellForNode(uint32_t gi) const;

    // Ensures the page for cellIdx is loaded in pageCache. Returns pointer or nullptr.
    PageData* fetchPage(uint32_t cellIdx) const;

    // Evict the least-recently-used page.
    void evictLRU() const;

};

