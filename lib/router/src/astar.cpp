/**
 * @file astar.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  A* routing algorithm implementation with turn restrictions.
 * @version 0.3.3
 * @date 2026-10
 */

#include "astar.hpp"
#include <queue>
#include <vector>
#include <algorithm>
#include <cmath>
#include <climits>
#include "esp_log.h"
#include "PsramAllocator.hpp"
#include "routeReader.hpp"

// Weight > 1 makes the heuristic inadmissible but drastically reduces node expansions.
// In urban graphs (actual speed ~40 km/h vs assumed 130 km/h), the unweighted h
// underestimates by ~3x, causing near-Dijkstra behavior. 1.5x keeps route quality
// within ~5% of optimal on real road networks. Not applied to the WALK profile:
// its h already reaches the real walking speed, so inflating it overestimates and
// the search terminates on a sub-optimal zig-zag route.
static const char *TAG_ASTAR = "ASTAR";

static constexpr float ASTAR_WEIGHT       = 1.5f;    /**< Heuristic inflation factor — trades optimality for speed. */
static constexpr float METERS_PER_DEGREE  = 111319.0f; /**< Approximate metres per degree of latitude at the equator. */

// Turn-penalty: when the path makes a turn sharper than 45 deg at a junction,
// add a fixed time cost (TURN_PENALTY_TENTHS). This keeps routes on the straight
// course in grids where several outgoing edges have equal cost (the WALK/BIKE
// profiles with flat speed tables): zig-zagging across both sidewalks through
// zebra crossings becomes more expensive than staying on one side.
// cos(45 deg): a turn is "sharp" when the cosine of the angle between the
// incoming and outgoing directions drops below this value (no acosf needed).
static constexpr float    TURN_MIN_ANGLE_COS    = 0.70710678f;
static constexpr uint32_t TURN_PENALTY_TENTHS   = 30u;   /**< 3 s extra per sharp turn (in tenths of second). */

// Sentinel: state that represents "no incoming edge" (route origin).
static constexpr uint32_t EDGE_NONE = UINT32_MAX;

// Sentinel: empty slot in the state table. Never a valid state key: a real key
// requires node < 2^32 and edgeIn < 2^32, so the all-ones value is free.
static constexpr uint64_t STATE_EMPTY = UINT64_MAX;

/**
 * @brief Builds the A* state key from a node and its incoming edge.
 *
 * @details The same node reached by another edge is a distinct state, as turn restrictions require.
 *
 * @param node Node index.
 * @param edgeIn Incoming edge index.
 * @return (node << 32) | edgeIn.
 */
static inline uint64_t stateKey(uint32_t node, uint32_t edgeIn)
{
    return ((uint64_t)node << 32) | edgeIn;
}

struct AStarState
{
    uint32_t f;
    uint32_t g;
    uint32_t node;
    uint32_t edgeIn;    // global edge index we arrived on; EDGE_NONE at source

    /**
     * @brief Orders states by estimated total cost for the priority queue.
     *
     * @param o State to compare with.
     * @return true when this state costs more.
     */
    bool operator>(const AStarState& o) const { return f > o.f; }
};

/**
 * @brief splitmix64 finalizer for state keys.
 *
 * @details The raw low bits alone would cluster badly in a power-of-two table.
 *
 * @param x State key.
 * @return Mixed hash.
 */
static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

/**
 * @brief Flat open-addressing hash table for A* states, backed by PSRAM.
 *
 * State key: (node << 32) | edgeIn (see stateKey). Each state keeps its g
 * cost, the key of its parent state (path reconstruction and turn-angle
 * checks) and an expanded flag in four parallel contiguous arrays. Linear
 * probing, doubling when the load factor reaches 0.6. One structure replaces
 * the three per-state hash containers: no per-element heap allocation and a
 * single probe per lookup instead of a bucket-chain walk.
 */
class StateTable
{
public:
    /**
     * @brief Creates the table.
     *
     * @param initialCapacity Minimum number of slots.
     */
    explicit StateTable(uint32_t initialCapacity)
    {
        rehash(initialCapacity);
    }

    /**
     * @brief Looks up the slot of a key.
     *
     * @param key State key.
     * @return Slot index, or UINT32_MAX when absent.
     */
    uint32_t findSlot(uint64_t key) const
    {
        uint32_t idx = (uint32_t)mix64(key) & mask;
        while (keys[idx] != STATE_EMPTY)
        {
            if (keys[idx] == key)
                return idx;
            idx = (idx + 1) & mask;
        }
        return UINT32_MAX;
    }

    /**
     * @brief g cost stored in a slot.
     *
     * @param slot Slot index.
     * @return Cost.
     */
    uint32_t gAt(uint32_t slot) const        { return gs[slot]; }

    /**
     * @brief Parent key stored in a slot.
     *
     * @param slot Slot index.
     * @return Parent state key.
     */
    uint64_t parentAt(uint32_t slot) const   { return parents[slot]; }

    /**
     * @brief Expanded flag of a slot.
     *
     * @param slot Slot index.
     * @return true when already expanded.
     */
    bool     expandedAt(uint32_t slot) const { return expd[slot] != 0; }

    /**
     * @brief Marks a slot as expanded.
     *
     * @param slot Slot index.
     */
    void     markExpandedAt(uint32_t slot)   { expd[slot] = 1; }

    /**
     * @brief g cost of a key.
     *
     * @param key State key.
     * @return Cost, or UINT32_MAX (INF) when absent.
     */
    uint32_t getG(uint64_t key) const
    {
        uint32_t slot = findSlot(key);
        return (slot != UINT32_MAX) ? gs[slot] : UINT32_MAX;
    }

    /**
     * @brief Parent state of a key.
     *
     * @param key State key.
     * @return Parent state key, or UINT64_MAX when absent.
     */
    uint64_t getPrev(uint64_t key) const
    {
        uint32_t slot = findSlot(key);
        return (slot != UINT32_MAX) ? parents[slot] : UINT64_MAX;
    }

    /**
     * @brief Inserts a key or updates its cost and parent.
     *
     * @param key State key.
     * @param g g cost.
     * @param parent Parent state key.
     */
    void upsert(uint64_t key, uint32_t g, uint64_t parent)
    {
        if (count * 5 >= (mask + 1) * 3)
            rehash((mask + 1) * 2);
        uint32_t idx = (uint32_t)mix64(key) & mask;
        while (keys[idx] != STATE_EMPTY && keys[idx] != key)
            idx = (idx + 1) & mask;
        if (keys[idx] == STATE_EMPTY)
        {
            keys[idx] = key;
            ++count;
        }
        gs[idx]      = g;
        parents[idx] = parent;
    }

private:
    /**
     * @brief Resizes to a power-of-two table and reinserts the entries.
     *
     * @param newCapacity Minimum number of slots.
     */
    void rehash(uint32_t newCapacity)
    {
        uint32_t cap = 1;
        while (cap < newCapacity)
            cap <<= 1;

        std::vector<uint64_t, PsramAllocator<uint64_t>> oldKeys;
        std::vector<uint32_t, PsramAllocator<uint32_t>> oldGs;
        std::vector<uint8_t, PsramAllocator<uint8_t>>   oldExpd;
        std::vector<uint64_t, PsramAllocator<uint64_t>> oldParents;
        oldKeys.swap(keys);
        oldGs.swap(gs);
        oldExpd.swap(expd);
        oldParents.swap(parents);

        mask  = cap - 1;
        count = 0;
        keys.resize(cap, STATE_EMPTY);
        gs.resize(cap);
        expd.assign(cap, 0);
        parents.resize(cap);

        for (uint32_t i = 0; i < oldKeys.size(); ++i)
        {
            if (oldKeys[i] == STATE_EMPTY)
                continue;
            uint32_t idx = (uint32_t)mix64(oldKeys[i]) & mask;
            while (keys[idx] != STATE_EMPTY)
                idx = (idx + 1) & mask;
            keys[idx]    = oldKeys[i];
            gs[idx]      = oldGs[i];
            expd[idx]    = oldExpd[i];
            parents[idx] = oldParents[i];
            ++count;
        }
    }

    std::vector<uint64_t, PsramAllocator<uint64_t>> keys;
    std::vector<uint32_t, PsramAllocator<uint32_t>> gs;
    std::vector<uint8_t, PsramAllocator<uint8_t>>   expd;
    std::vector<uint64_t, PsramAllocator<uint64_t>> parents;
    uint32_t mask  = 0;
    uint32_t count = 0;
};

/**
 * @brief Admissible heuristic: straight-line travel time at maximum road speed.
 *
 * @param node       Current global node index
 * @param dstLat     Destination latitude in degrees
 * @param dstLon     Destination longitude in degrees
 * @param cosDstLat  Cosine of the destination latitude (for longitude compensation)
 * @param graph      Loaded graph
 * @param maxSpeedMs Maximum speed in m/s for the active profile
 * @return Estimated cost in tenths of second, scaled by ASTAR_WEIGHT
 */
static uint32_t heuristic(uint32_t node, float dstLat, float dstLon, float cosDstLat,
                          const RouteReader& graph, float maxSpeedMs)
{
    float alat;
    float alon;
    if (!graph.getNodeCoords(node, alat, alon))
        return 0;
    float dlat  = dstLat - alat;
    float dlon  = (dstLon - alon) * cosDstLat;
    float dist  = sqrtf(dlat * dlat + dlon * dlon) * METERS_PER_DEGREE;
    // WALK (<=10 km/h): h at the profile speed is already tight, keep it admissible.
    float weight = (maxSpeedMs < 3.0f) ? 1.0f : ASTAR_WEIGHT;
    return (uint32_t)(dist / maxSpeedMs * 10.f * weight);
}

/**
 * @brief Compute an A* route between two global node indices.
 *
 * Uses state (node, incoming edge) so turn restrictions and a turn penalty can
 * be honoured. The cost of an outgoing edge `e` from state `u` is increased by
 * the fixed TURN_PENALTY_TENTHS when the angle between the incoming and outgoing
 * edges exceeds 45 degrees (checked via dot < cos(45 deg), no acosf).
 *
 * @param graph       Loaded graph (RouteReader::load() must have succeeded)
 * @param srcNode     Global index of the source node
 * @param dstNode     Global index of the destination node
 * @param maxSpeedKmh Maximum speed in km/h for the active profile
 * @return TrackVector with route waypoints, or empty if no path found
 */
TrackVector astarRoute(const RouteReader& graph, uint32_t srcNode, uint32_t dstNode, float maxSpeedKmh)
{
    float maxSpeedMs = maxSpeedKmh / 3.6f;
    const uint32_t INF = UINT32_MAX;

    TrackVector result;

    float dstLat;
    float dstLon;
    if (!graph.getNodeCoords(dstNode, dstLat, dstLon))
        return result;
    float cosDstLat = cosf(dstLat * 3.14159265f / 180.f);

    // One flat PSRAM table holds g cost, parent and expanded flag for every
    // state (see StateTable). Contiguous storage: no per-element heap
    // allocation and one probe per lookup.
    StateTable states(1u << 11);

    using PqStorage = std::vector<AStarState, PsramAllocator<AStarState>>;
    using PQ = std::priority_queue<AStarState, PqStorage, std::greater<AStarState>>;
    PqStorage pqStorage;
    pqStorage.reserve(2048);
    PQ pq(std::greater<AStarState>(), std::move(pqStorage));

    uint64_t srcKey = stateKey(srcNode, EDGE_NONE);
    states.upsert(srcKey, 0u, UINT64_MAX);
    pq.push({heuristic(srcNode, dstLat, dstLon, cosDstLat, graph, maxSpeedMs),
             0u, srcNode, EDGE_NONE});

    uint64_t dstKey = UINT64_MAX;
    uint32_t expandedStates = 0;

    static constexpr uint32_t MAX_EXPANDED_STATES = 150000;

    while (!pq.empty())
    {
        AStarState top = pq.top(); pq.pop();
        uint32_t u = top.node;
        uint32_t inEdge = top.edgeIn;
        uint64_t key = stateKey(u, inEdge);

        // Lazy deletion: discard stale priority-queue entries and states that
        // were already expanded (their g cost is final).
        uint32_t slot = states.findSlot(key);
        if (slot == UINT32_MAX || top.g > states.gAt(slot))
            continue;
        if (states.expandedAt(slot))
            continue;
        states.markExpandedAt(slot);
        if (++expandedStates > MAX_EXPANDED_STATES)
        {
            ESP_LOGW(TAG_ASTAR, "A* budget reached (%u states expanded); route abandoned", expandedStates);
            break;
        }
        if (u == dstNode)
        {
            dstKey = key;
            break;
        }

        RouteEdge edgeBuf[MAX_EDGES_PER_NODE];
        uint32_t edgeCount = 0;
        if (!graph.getEdgesForNode(u, edgeBuf, edgeCount))
            continue;

        uint32_t currentG = states.gAt(slot);

        // Previous node (source of the incoming edge) — for the turn penalty.
        // From the parent state key: (prevNode << 32) | prevEdge.
        uint32_t prevNode = u;
        {
            uint64_t parentKey = states.parentAt(slot);
            if (parentKey != UINT64_MAX)
                prevNode = (uint32_t)(parentKey >> 32);
        }

        float ulat;
        float ulon;
        bool haveUlat = graph.getNodeCoords(u, ulat, ulon);
        // cos(lat) for the turn vectors — hoisted once per expanded node.
        const float cosULat = haveUlat ? cosf(ulat * 3.14159265f / 180.f) : 0.f;

        // Turn penalty only matters at junctions (degree >= 3): on a degree-2
        // node the only other edge is straight ahead or a U-turn, never a sharp
        // turn, so skip the coordinate fetches and angle computation entirely.
        bool wantPenalty = (inEdge != EDGE_NONE && edgeCount > 2 &&
                            prevNode != u && haveUlat);
        float plat = 0.f;
        float plon = 0.f;
        if (wantPenalty && !graph.getNodeCoords(prevNode, plat, plon))
            wantPenalty = false;

        for (uint32_t ei = 0; ei < edgeCount; ++ei)
        {
            const RouteEdge& e = edgeBuf[ei];
            // Turn restriction: (inEdge -> u) through u forbidden?
            uint32_t eGlobal = graph.edgeGlobalForNode(u, ei);
            if (inEdge != EDGE_NONE &&
                graph.isTurnForbidden(u, inEdge, eGlobal))
                continue;

            uint32_t add = 0;
            if (wantPenalty)
            {
                float alat;
                float alon;
                if (graph.getNodeCoords(e.dst_node, alat, alon))
                {
                    // Sharp turn (>45 deg) iff the projected dot product of
                    // (incoming, outgoing) directions is below cos(45 deg).
                    float ax = (ulon - plon) * cosULat;
                    float ay = ulat - plat;
                    float bx = (alon - ulon) * cosULat;
                    float by = alat - ulat;
                    float na = sqrtf(ax * ax + ay * ay);
                    float nb = sqrtf(bx * bx + by * by);
                    if (na > 1e-6f && nb > 1e-6f &&
                        (ax * bx + ay * by) / (na * nb) < TURN_MIN_ANGLE_COS)
                        add = TURN_PENALTY_TENTHS;
                }
            }

            uint32_t ng = currentG + e.cost + add;
            uint64_t nkey = stateKey(e.dst_node, eGlobal);
            uint32_t neighborG = states.getG(nkey);
            if (ng < neighborG)
            {
                states.upsert(nkey, ng, key);
                uint32_t h = heuristic(e.dst_node, dstLat, dstLon,
                                       cosDstLat, graph, maxSpeedMs);
                pq.push({ng + h, ng, e.dst_node, eGlobal});
            }

        }
    }

    if (dstKey == UINT64_MAX || states.getG(dstKey) == INF)
        return result;

    uint64_t cur = dstKey;
    while (cur != UINT64_MAX)
    {
        uint32_t n = (uint32_t)(cur >> 32);
        float nlat;
        float nlon;
        if (!graph.getNodeCoords(n, nlat, nlon))
            break;
        wayPoint wp{};
        wp.lat = nlat;
        wp.lon = nlon;
        result.push_back(wp);
        uint64_t parentKey = states.getPrev(cur);
        cur = (parentKey != UINT64_MAX) ? parentKey : UINT64_MAX;
    }
    std::reverse(result.begin(), result.end());
    return result;
}
