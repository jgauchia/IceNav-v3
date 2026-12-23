/**
 * @file routeReader.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  ROUTE.bin reader on top of a block cache in PSRAM, with turn-restriction support
 * @version 0.4.0
 * @date 2026-12
 */

#include "routeReader.hpp"
#include "storage.hpp"
#include "esp_log.h"
#include <algorithm>
#include <cmath>
#include <cstring>

extern Storage storage;

static constexpr float    SNAP_RADIUS_DEG = 0.3f; /**< Farthest road a coordinate is moved to */
static constexpr uint32_t ISOLATED_NODES  = 100;  /**< Smaller stretches lead nowhere: the largest seen has 69 nodes */
static constexpr uint32_t MAX_STRETCHES   = 16;   /**< Isolated stretches skipped around a coordinate */

/**
 * @brief Work out how many edges each cell has from where its data ends.
 *
 * @details edge_count has 16 bits and wraps around in dense cells, so it is never read.
 *
 * @param dataSize Bytes of the data block, up to the turn table.
 * @return false when the index does not match the data.
 */
bool RouteReader::buildEdgeBase(uint32_t dataSize)
{
    const size_t cells = cellIndex.size();
    cellEdgeBase.assign(cells + 1, 0);
    for (size_t i = 0; i < cells; ++i)
    {
        const uint32_t start     = cellIndex[i].data_offset;
        const uint32_t end       = (i + 1 < cells) ? cellIndex[i + 1].data_offset : dataSize;
        const uint32_t nodeBytes = cellIndex[i].node_count * sizeof(RouteNode);
        if (end <= start || end - start < nodeBytes || (end - start - nodeBytes) % sizeof(RouteEdge) != 0)
        {
            ESP_LOGE("ROUTEREADER", "Damaged file: cell %u goes from %u to %u",
                     (unsigned)i, (unsigned)start, (unsigned)end);
            return false;
        }
        cellEdgeBase[i + 1] = cellEdgeBase[i] + (end - start - nodeBytes) / sizeof(RouteEdge);
    }
    return true;
}

/**
 * @brief Load the cell index and the turn restrictions from ROUTE.bin.
 *
 * @details Nodes and edges are read on demand through the block cache.
 *
 * @param path ROUTE.bin file to open
 * @return true on success, false if file missing or format error
 */
bool RouteReader::load(const char* path)
{
    unload();

    file = storage.open(path, "rb");
    if (!file)
        return false;

    RouteFileHeader hdr;
    if (storage.readDirect(file, reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) != sizeof(hdr) ||
        memcmp(hdr.magic, ROUTE_MAGIC, 4) != 0)
    {
        unload();
        return false;
    }

    // Header and index, then the data block, then the turn table up to the end of the file.
    const size_t   fileSize   = storage.size(path);
    const uint64_t indexBytes = (uint64_t)hdr.cell_count * sizeof(CellIndexEntry);
    const uint64_t tableBytes = (uint64_t)hdr.turn_count * sizeof(TurnRestriction);
    if (fileSize < sizeof(hdr) + indexBytes + tableBytes)
    {
        ESP_LOGE("ROUTEREADER", "File too short or unknown size (%u B)", (unsigned)fileSize);
        unload();
        return false;
    }

    cellIndex.resize(hdr.cell_count);
    if (storage.readDirect(file, reinterpret_cast<uint8_t*>(cellIndex.data()), indexBytes) != indexBytes)
    {
        ESP_LOGE("ROUTEREADER", "Partial read of cell index (%u cells)", (unsigned)hdr.cell_count);
        unload();
        return false;
    }

    dataBaseOffset = sizeof(hdr) + (uint32_t)indexBytes;
    const uint32_t dataSize = fileSize - dataBaseOffset - (uint32_t)tableBytes;
    if (!buildEdgeBase(dataSize))
    {
        unload();
        return false;
    }

    turnRestrictions.resize(hdr.turn_count);
    if (hdr.turn_count > 0 &&
        storage.seekAndReadDirect(file, dataBaseOffset + dataSize,
                                  reinterpret_cast<uint8_t*>(turnRestrictions.data()), tableBytes) != tableBytes)
    {
        ESP_LOGE("ROUTEREADER", "Partial read of turn restriction table");
        turnRestrictions.clear();
    }

    // Sorted by via_node so that the turns of a node are found with a binary search.
    std::sort(turnRestrictions.begin(), turnRestrictions.end(),
              [](const TurnRestriction& a, const TurnRestriction& b)
              { return a.via_node < b.via_node; });

    cache.open(file, fileSize);
    loaded = true;
    return true;
}

/**
 * @brief First turn restriction whose via_node is not lower than the given one.
 *
 * @param viaNode Node to look for.
 * @return Position in the sorted table.
 */
std::vector<TurnRestriction>::const_iterator RouteReader::firstTurn(uint32_t viaNode) const
{
    return std::lower_bound(turnRestrictions.begin(), turnRestrictions.end(), viaNode,
                            [](const TurnRestriction& tr, uint32_t v)
                            { return tr.via_node < v; });
}

/**
 * @brief Tell whether any turn through a node is forbidden.
 *
 * @param viaNode Node of the turn.
 * @return True when the node has at least one restriction.
 */
bool RouteReader::hasTurns(uint32_t viaNode) const
{
    auto it = firstTurn(viaNode);
    return it != turnRestrictions.end() && it->via_node == viaNode;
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
    for (auto it = firstTurn(viaNode); it != turnRestrictions.end() && it->via_node == viaNode; ++it)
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
 * @brief Read a single node.
 *
 * @param gi Global node index
 * @param outNode Output node
 * @return true if successful
 */
bool RouteReader::getNode(uint32_t gi, RouteNode& outNode) const
{
    const uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
        return false;
    const uint32_t local = gi - cellIndex[ci].node_offset;
    return cache.read(dataBaseOffset + cellIndex[ci].data_offset + local * sizeof(RouteNode),
                      &outNode, sizeof(RouteNode));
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
 * @brief Find the closest graph node to the given coordinates.
 *
 * @details Searches the cells from near to far and stops when the next one is farther than the best node.
 *
 * @param lat     Latitude in degrees
 * @param lon     Longitude in degrees
 * @param skipped Nodes that are not wanted
 * @return Global node index, or NODE_NONE when there is no road around or on a read error
 */
uint32_t RouteReader::closestNode(float lat, float lon, const std::vector<uint32_t>& skipped) const
{
    static constexpr uint32_t CHUNK_NODES = 64;
    const float cosLat = cosf(lat * 3.14159265f / 180.f);
    uint32_t bestNode  = NODE_NONE;
    float    bestDist  = SNAP_RADIUS_DEG * SNAP_RADIUS_DEG;
    uint32_t lastCell  = 0;
    float    lastDist  = -1.f;

    while (true)
    {
        uint32_t ci       = UINT32_MAX;
        float    cellDist = bestDist;
        for (uint32_t i = 0; i < (uint32_t)cellIndex.size(); ++i)
        {
            const float south = cellIndex[i].lat_e4 / 10000.0f;
            const float west  = cellIndex[i].lon_e4 / 10000.0f;
            const float dlat  = std::max({0.f, south - lat, lat - (south + 0.05f)});
            const float dlon  = std::max({0.f, west - lon, lon - (west + 0.05f)}) * cosLat;
            const float d     = dlat * dlat + dlon * dlon;
            const bool  done  = d < lastDist || (d == lastDist && i <= lastCell);
            if (!done && d < cellDist)
            {
                ci       = i;
                cellDist = d;
            }
        }
        if (ci == UINT32_MAX)
            return bestNode;
        lastCell = ci;
        lastDist = cellDist;

        const CellIndexEntry& cell = cellIndex[ci];
        RouteNode chunk[CHUNK_NODES];
        for (uint32_t first = 0; first < cell.node_count; first += CHUNK_NODES)
        {
            const uint32_t count = std::min<uint32_t>(CHUNK_NODES, cell.node_count - first);
            if (!cache.read(dataBaseOffset + cell.data_offset + first * sizeof(RouteNode),
                            chunk, count * sizeof(RouteNode)))
                return NODE_NONE;
            for (uint32_t j = 0; j < count; ++j)
            {
                const float dlat = nodeLatDeg(cell.lat_e4, chunk[j].lat_off) - lat;
                const float dlon = (nodeLonDeg(cell.lon_e4, chunk[j].lon_off) - lon) * cosLat;
                const float d    = dlat * dlat + dlon * dlon;
                const uint32_t node = cell.node_offset + first + j;
                if (d < bestDist && std::find(skipped.begin(), skipped.end(), node) == skipped.end())
                {
                    bestDist = d;
                    bestNode = node;
                }
            }
        }
    }
}

/**
 * @brief Tell whether a node belongs to a stretch that is not joined to the road network.
 *
 * @param node    Global node index
 * @param stretch The nodes reached from it are added here
 * @return true when fewer than ISOLATED_NODES nodes can be reached
 */
bool RouteReader::isIsolated(uint32_t node, std::vector<uint32_t>& stretch) const
{
    const size_t first = stretch.size();
    stretch.push_back(node);
    for (size_t i = first; i < stretch.size(); ++i)
    {
        RouteEdge edges[MAX_EDGES_PER_NODE];
        uint32_t count = 0;
        uint32_t firstEdge = 0;
        if (!getEdgesForNode(stretch[i], edges, count, firstEdge))
            return false;
        for (uint32_t e = 0; e < count; ++e)
        {
            const uint32_t dst = edges[e].dst_node;
            if (cellForNode(dst) == UINT32_MAX || std::find(stretch.begin() + first, stretch.end(), dst) != stretch.end())
                continue;
            stretch.push_back(dst);
            if (stretch.size() - first >= ISOLATED_NODES)
                return false;
        }
    }
    return true;
}

/**
 * @brief Find the nearest node from which the road network can be reached.
 *
 * @param lat Latitude in degrees
 * @param lon Longitude in degrees
 * @return Global node index, or NODE_NONE when there is none close enough
 */
uint32_t RouteReader::nearestNode(float lat, float lon) const
{
    std::vector<uint32_t> skipped;
    for (uint32_t i = 0; i < MAX_STRETCHES; ++i)
    {
        const uint32_t node = closestNode(lat, lon, skipped);
        if (node == NODE_NONE || !isIsolated(node, skipped))
            return node;
    }
    return NODE_NONE;
}

/**
 * @brief Read all the edges of a node.
 *
 * @param gi        Global node index
 * @param buf       Caller-supplied buffer (must fit MAX_EDGES_PER_NODE entries)
 * @param count     Output: number of edges read
 * @param firstEdge Output: global index of the first one, as the turn restrictions use it
 * @return true on success (count may be 0 for leaf nodes)
 */
bool RouteReader::getEdgesForNode(uint32_t gi, RouteEdge* buf, uint32_t& count, uint32_t& firstEdge) const
{
    count     = 0;
    firstEdge = 0;
    const uint32_t ci = cellForNode(gi);
    if (ci == UINT32_MAX)
        return true;

    const CellIndexEntry& cell = cellIndex[ci];
    const uint32_t local       = gi - cell.node_offset;
    const uint32_t cellStart   = dataBaseOffset + cell.data_offset;

    // The edges of a node end where those of the next one start.
    RouteNode nodes[2];
    const bool isLast = local + 1 == cell.node_count;
    if (!cache.read(cellStart + local * sizeof(RouteNode), nodes, isLast ? sizeof(RouteNode) : sizeof(nodes)))
        return false;
    const uint32_t start  = nodes[0].edge_offset;
    const uint32_t end    = isLast ? cellEdgeCount(ci) : nodes[1].edge_offset;
    const uint32_t amount = end - start;
    if (amount > MAX_EDGES_PER_NODE)
    {
        ESP_LOGE("ROUTEREADER", "Truncated edge list for node %u (%u > %u)",
                 (unsigned)gi, (unsigned)amount, (unsigned)MAX_EDGES_PER_NODE);
        return true;
    }

    if (!cache.read(cellStart + cell.node_count * sizeof(RouteNode) + start * sizeof(RouteEdge),
                    buf, amount * sizeof(RouteEdge)))
        return false;
    count     = amount;
    firstEdge = cellEdgeBase[ci] + start;
    return true;
}

/**
 * @brief Unload all graph data, close the file and free the PSRAM of its cache.
 */
void RouteReader::unload()
{
    cache.clear();
    if (file)
    {
        storage.close(file);
        file = nullptr;
    }
    // Swapped with empty ones: clear() keeps the capacity, and with it the memory.
    decltype(cellIndex)().swap(cellIndex);
    decltype(turnRestrictions)().swap(turnRestrictions);
    decltype(cellEdgeBase)().swap(cellEdgeBase);
    dataBaseOffset = 0;
    loaded         = false;
}
