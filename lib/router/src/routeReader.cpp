/**
 * @file routeReader.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  ROUTE.bin paged route reader with on-demand PSRAM cache and turn-restriction support
 * @version 0.4.0
 * @date 2026-12
 */

#include "routeReader.hpp"
#include "storage.hpp"
#include "esp_log.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include "esp_heap_caps.h"

extern Storage storage;

/**
 * @brief Load the cell index from ROUTE.bin.
 *
 * Only the index is held in internal RAM. Cell node/edge data is loaded on-demand
 * into a PSRAM page cache (PAGE_CACHE_MAX entries, LRU eviction).
 *
 * @param path ROUTE.bin file to open
 * @return true on success, false if file missing or format error
 */
bool RouteReader::load(const char* path)
{
    unload();

    FILE* f = storage.open(path, "rb");
    if (!f)
        return false;

    RouteFileHeader hdr;
    if (storage.readDirect(f, reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) != sizeof(hdr))
    {
        storage.close(f);
        return false;
    }

    if (memcmp(hdr.magic, ROUTE_MAGIC, 4) != 0)
    {
        storage.close(f);
        return false;
    }

    cellIndex.resize(hdr.cell_count);
    size_t indexBytes = hdr.cell_count * sizeof(CellIndexEntry);
    if (storage.readDirect(f, reinterpret_cast<uint8_t*>(cellIndex.data()), indexBytes) != indexBytes)
    {
        ESP_LOGE("ROUTEREADER", "Partial read of cell index (%u cells)", hdr.cell_count);
        storage.close(f);
        return false;
    }

    // Data block starts immediately after header + index.
    dataBaseOffset = sizeof(RouteFileHeader) + hdr.cell_count * sizeof(CellIndexEntry);

    // Global edge base per cell (cumulative edge_count) — used to map a cell-local
    // edge to its global index for turn restrictions.
    cellEdgeBase.assign(hdr.cell_count, 0);
    uint32_t edgeAcc = 0;
    for (uint32_t i = 0; i < hdr.cell_count; ++i)
    {
        cellEdgeBase[i] = edgeAcc;
        edgeAcc += cellIndex[i].edge_count;
    }

    // Read the turn-restriction table appended after the data block.
    turnRestrictions.clear();
    if (hdr.turn_count > 0)
    {
        turnRestrictions.resize(hdr.turn_count);
        size_t tableBytes = hdr.turn_count * sizeof(TurnRestriction);
        // Data block size = sum over cells of (nodes*sizeof + edges*sizeof);
        // seek and read exactly at dataBaseOffset + totalData.
        uint32_t totalData = 0;
        for (uint32_t i = 0; i < hdr.cell_count; ++i)
            totalData += cellIndex[i].node_count * sizeof(RouteNode)
                       + cellIndex[i].edge_count * sizeof(RouteEdge);
        if (storage.seekAndReadDirect(f, dataBaseOffset + totalData,
                                reinterpret_cast<uint8_t*>(turnRestrictions.data()),
                                tableBytes) != tableBytes)
        {
            ESP_LOGE("ROUTEREADER", "Partial read of turn restriction table");
            turnRestrictions.clear();
        }
    }

    // Sort by via_node so isTurnForbidden can binary-search a small range per node
    // instead of scanning the whole table for every expanded edge.
    std::sort(turnRestrictions.begin(), turnRestrictions.end(),
              [](const TurnRestriction& a, const TurnRestriction& b)
              { return a.via_node < b.via_node; });

    file   = f;
    loaded = true;

    return true;
}

/**
 * @brief Absolute global edge index for a cell-local edge offset.
 *
 * @param cellIdx Cell index.
 * @param relEdge Edge offset inside the cell.
 * @return Global edge index.
 */
uint32_t RouteReader::edgeGlobalOffset(uint32_t cellIdx, uint32_t relEdge) const
{
    if (cellIdx >= (uint32_t)cellEdgeBase.size())
        return UINT32_MAX;
    return cellEdgeBase[cellIdx] + relEdge;
}

/**
 * @brief Global edge index for a node-local edge offset.
 *
 * Resolves the owning cell of global node gi, then adds the local edge offset.
 *
 * @param gi      Global node index.
 * @param relEdge Edge offset of the node.
 * @return Global edge index.
 */
uint32_t RouteReader::edgeGlobalForNode(uint32_t gi, uint32_t relEdge) const
{
    uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
        return UINT32_MAX;
    return edgeGlobalOffset(ci, relEdge);
}

/**
 * @brief Check whether the turn (inEdge -> outEdge) through viaNode is forbidden.
 *
 * The table is sorted by via_node at load time; only the small range of entries
 * sharing viaNode is scanned (typically 1-2 entries per intersection).
 *
 * @param viaNode Node of the turn.
 * @param inEdge  Edge that arrives.
 * @param outEdge Edge that leaves.
 * @return True when the turn is forbidden.
 */
bool RouteReader::isTurnForbidden(uint32_t viaNode, uint32_t inEdge, uint32_t outEdge) const
{
    auto it = std::lower_bound(turnRestrictions.begin(), turnRestrictions.end(), viaNode,
                               [](const TurnRestriction& tr, uint32_t v)
                               { return tr.via_node < v; });
    for (; it != turnRestrictions.end() && it->via_node == viaNode; ++it)
    {
        if (it->in_edge == inEdge && it->out_edge == outEdge)
            return true;
    }
    return false;
}

/**
 * @brief Return the cellIndex index for the cell owning global node gi.
 *
 * Uses binary search on node_offset (cellIndex is sorted ascending by it).
 *
 * @param gi Global node index.
 * @return Index in cellIndex of the owning cell.
 */
uint32_t RouteReader::cellForNode(uint32_t gi) const
{
    if (cellIndex.empty())
        return UINT32_MAX;

    // Find the last cell whose node_offset <= gi.
    uint32_t lo = 0;
    uint32_t hi = (uint32_t)cellIndex.size() - 1;
    while (lo < hi)
    {
        uint32_t mid = lo + (hi - lo + 1) / 2;
        if (cellIndex[mid].node_offset <= gi)
            lo = mid;
        else
            hi = mid - 1;
    }

    const CellIndexEntry& c = cellIndex[lo];
    return (gi >= c.node_offset && gi < c.node_offset + c.node_count) ? lo : UINT32_MAX;
}

/**
 * @brief Evict the page with the lowest LRU stamp from pageCache.
 */
void RouteReader::evictLRU() const
{
    if (pageCache.empty())
        return;

    uint32_t oldestKey   = 0;
    uint32_t oldestStamp = UINT32_MAX;

    for (const auto& kv : pageCache)
    {
        if (kv.second.lruStamp < oldestStamp)
        {
            oldestStamp = kv.second.lruStamp;
            oldestKey   = kv.first;
        }
    }
    pageCache.erase(oldestKey);
}

/**
 * @brief Load a cell's nodes and edges into the page cache.
 *
 * Evicts the LRU page if the cache is full. Returns nullptr if the load fails
 * or there is insufficient PSRAM.
 *
 * @param cellIdx Index into cellIndex
 * @return Pointer to the loaded PageData, or nullptr on failure
 */
RouteReader::PageData* RouteReader::fetchPage(uint32_t cellIdx) const
{
    auto it = pageCache.find(cellIdx);
    if (it != pageCache.end())
    {
        it->second.lruStamp = ++lruClock;
        return &it->second;
    }

    if (!file)
        return nullptr;

    const CellIndexEntry& c = cellIndex[cellIdx];
    size_t nodeBytes = c.node_count * sizeof(RouteNode);
    size_t edgeBytes = c.edge_count * sizeof(RouteEdge);
    size_t needed    = nodeBytes + edgeBytes;

    if (pageCache.size() >= PAGE_CACHE_MAX)
        evictLRU();

    // Checked after the potential eviction
    size_t avail = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (needed + (64 * 1024) > avail)
        return nullptr;

    PageData page;
    page.lruStamp = ++lruClock;

    try
    {
        page.nodes.resize(c.node_count);
        page.edges.resize(c.edge_count);
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }

    uint32_t fileOffset = dataBaseOffset + c.data_offset;
    size_t nodeRead = 0;
    size_t edgeRead = 0;
    if (c.node_count > 0)
        nodeRead = storage.seekAndReadDirect(file, fileOffset,
                            reinterpret_cast<uint8_t*>(page.nodes.data()), nodeBytes);

    if (c.edge_count > 0)
        edgeRead = storage.seekAndReadDirect(file, fileOffset + nodeBytes,
                            reinterpret_cast<uint8_t*>(page.edges.data()), edgeBytes);

    if (nodeRead != nodeBytes || edgeRead != edgeBytes)
    {
        ESP_LOGE("ROUTEREADER", "Partial read of cell %u (nodes %u/%u, edges %u/%u)",
                 (unsigned)cellIdx, (unsigned)nodeRead, (unsigned)nodeBytes,
                 (unsigned)edgeRead, (unsigned)edgeBytes);
        return nullptr;
    }

    auto res = pageCache.emplace(cellIdx, std::move(page));
    if (!res.second)
        return nullptr;
    return &res.first->second;
}

/**
 * @brief Preload the single cell that contains the given lat/lon point.
 *
 * Used before nearestNode() to ensure the cell is in PSRAM cache.
 *
 * @param lat Latitude in degrees
 * @param lon Longitude in degrees
 */
void RouteReader::preloadPoint(float lat, float lon) const
{
    int32_t latE4 = (int32_t)(floorf(lat * 10000.f / 500.f) * 500.f);
    int32_t lonE4 = (int32_t)(floorf(lon * 10000.f / 500.f) * 500.f);

    for (uint32_t i = 0; i < (uint32_t)cellIndex.size(); ++i)
    {
        if (cellIndex[i].lat_e4 == latE4 && cellIndex[i].lon_e4 == lonE4)
        {
            fetchPage(i);
            return;
        }
    }
}

/**
 * @brief Read a single node — from page cache if available, otherwise from SD.
 *
 * @param gi Global node index
 * @param outNode Output node
 * @return true if successful
 */
bool RouteReader::getNode(uint32_t gi, RouteNode& outNode) const
{
    uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
        return false;

    PageData* page = fetchPage(ci);
    if (page)
    {
        uint32_t local = gi - cellIndex[ci].node_offset;
        outNode = page->nodes[local];
        return true;
    }

    // Fallback: read directly from SD using the cell's data_offset.
    if (!file)
        return false;
    const CellIndexEntry& cb = cellIndex[ci];
    uint32_t local = gi - cb.node_offset;
    uint32_t fileOff = dataBaseOffset + cb.data_offset + local * sizeof(RouteNode);
    return storage.seekAndReadDirect(file, fileOff,
                               reinterpret_cast<uint8_t*>(&outNode),
                               sizeof(RouteNode)) == sizeof(RouteNode);
}

/**
 * @brief Read a single node's absolute coordinates (rebuilt from int16 cell offsets).
 *
 * @param gi    Global node index
 * @param lat   Output latitude in degrees
 * @param lon   Output longitude in degrees
 * @return true if successful
 */
bool RouteReader::getNodeCoords(uint32_t gi, float& lat, float& lon) const
{
    uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
        return false;

    RouteNode n;
    if (!getNode(gi, n))
        return false;

    const CellIndexEntry& c = cellIndex[ci];
    lat = nodeLatDeg(c.lat_e4, n.lat_off);
    lon = nodeLonDeg(c.lon_e4, n.lon_off);
    return true;
}

/**
 * @brief Find the nearest graph node to the given coordinates.
 *
 * Searches only pages already in the PSRAM cache to avoid SD I/O and cache
 * eviction. Tries ±0.3° first; expands to ±1.0° if no cached page is found.
 *
 * @param lat Latitude in degrees
 * @param lon Longitude in degrees
 * @return Global node index of the nearest node, or NODE_NONE when no cached
 *         page is close enough to the coordinates
 */
uint32_t RouteReader::nearestNode(float lat, float lon) const
{
    uint32_t bestI   = NODE_NONE;
    float    bestD   = 1e30f;
    float    cosLat  = cosf(lat * 3.14159265f / 180.f);

    // Two-pass: tight radius first, wider only if nothing found in cache.
    static constexpr float RADII[2] = { 0.3f, 1.0f };

    for (float radius : RADII)
    {
        for (uint32_t ci = 0; ci < (uint32_t)cellIndex.size(); ++ci)
        {
            const CellIndexEntry& cell = cellIndex[ci];
            float cellLat = cell.lat_e4 / 10000.0f;
            float cellLon = cell.lon_e4 / 10000.0f;

            if (cellLat > lat + radius || cellLat + 0.1f < lat - radius)
                continue;
            if (cellLon > lon + radius || cellLon + 0.1f < lon - radius)
                continue;

            // Only search pages already in PSRAM — never trigger an SD load here.
            auto it = pageCache.find(ci);
            if (it == pageCache.end())
                continue;
            const PageData& page = it->second;

            // Cell centre (degrees), precomputed once per cell.
            const float cellCenterLat = (cell.lat_e4 + 250) / 10000.0f;
            const float cellCenterLon = (cell.lon_e4 + 250) / 10000.0f;
            constexpr float STEP_DEG = 0.05f / 65536.0f;

            for (uint32_t j = 0; j < cell.node_count; ++j)
            {
                const RouteNode& n = page.nodes[j];
                float dlat = cellCenterLat + n.lat_off * STEP_DEG - lat;
                float dlon = (cellCenterLon + n.lon_off * STEP_DEG - lon) * cosLat;
                float d    = dlat * dlat + dlon * dlon;
                if (d < bestD)
                {
                    bestD = d;
                    bestI = cell.node_offset + j;
                }
            }
        }

        if (bestD < 1e30f) break;  // found something — skip wider pass
    }

    return bestI;
}

/**
 * @brief Read all edges for a node — from page cache if available, otherwise from SD.
 *
 * @param gi    Global node index
 * @param buf   Caller-supplied buffer (must fit MAX_EDGES_PER_NODE entries)
 * @param count Output: number of edges read
 * @return true on success (count may be 0 for leaf nodes)
 */
bool RouteReader::getEdgesForNode(uint32_t gi, RouteEdge* buf, uint32_t& count) const
{
    uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
    {
        count = 0;
        return true;
    }

    const CellIndexEntry& cell  = cellIndex[ci];
    uint32_t localIdx           = gi - cell.node_offset;

    PageData* page = fetchPage(ci);

    uint32_t relEStart;
    uint32_t relEEnd;

    if (page)
    {
        relEStart = page->nodes[localIdx].edge_offset;
        if (localIdx + 1 < cell.node_count)
            relEEnd = page->nodes[localIdx + 1].edge_offset;
        else
            relEEnd = cell.edge_count;

        count = relEEnd - relEStart;
        if (count > MAX_EDGES_PER_NODE)
        {
            ESP_LOGE("ROUTEREADER", "Truncated edge list for node %u (%u > %u)",
                     (unsigned)gi, (unsigned)count, (unsigned)MAX_EDGES_PER_NODE);
            count = 0;
            return true;
        }

        memcpy(buf, &page->edges[relEStart], count * sizeof(RouteEdge));
        return true;
    }

    // Fallback: read from SD without page cache
    if (!file)
    {
        count = 0;
        return false;
    }

    RouteNode n;
    RouteNode nxt;
    if (!getNode(gi, n))
    {
        count = 0;
        return false;
    }
    relEStart = n.edge_offset;

    if (localIdx + 1 < cell.node_count)
    {
        if (getNode(gi + 1, nxt))
            relEEnd = nxt.edge_offset;
        else
            relEEnd = relEStart;
    }
    else
        relEEnd = cell.edge_count;

    count = relEEnd - relEStart;
    if (count > MAX_EDGES_PER_NODE)
    {
        ESP_LOGE("ROUTEREADER", "Truncated edge list for node %u (%u > %u)",
                 (unsigned)gi, (unsigned)count, (unsigned)MAX_EDGES_PER_NODE);
        count = 0;
        return true;
    }

    // Edge block starts after the node block within this cell's data_offset.
    size_t bytes = count * sizeof(RouteEdge);
    uint32_t edgesStart = dataBaseOffset + cell.data_offset
                        + cell.node_count * sizeof(RouteNode)
                        + relEStart * sizeof(RouteEdge);
    return storage.seekAndReadDirect(file, edgesStart,
                               reinterpret_cast<uint8_t*>(buf),
                               bytes) == bytes;
}

/**
 * @brief Unload all graph data, close FILE*, and free PSRAM page cache.
 */
void RouteReader::unload()
{
    if (file)
    {
        storage.close(file);
        file = nullptr;
    }
    // Swapped with empty ones: clear() keeps the capacity, and with it the memory.
    decltype(cellIndex)().swap(cellIndex);
    decltype(turnRestrictions)().swap(turnRestrictions);
    decltype(cellEdgeBase)().swap(cellEdgeBase);
    decltype(pageCache)().swap(pageCache);
    lruClock          = 0;
    dataBaseOffset    = 0;
    loaded            = false;
}
