/**
 * @file astar.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  A* routing algorithm implementation with turn restrictions.
 * @version 0.4.0
 * @date 2026-12
 */

#include "astar.hpp"
#include <deque>
#include <queue>
#include <vector>
#include <cmath>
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

// Sentinel: no state, both for the origin's parent and for the end of a chain.
static constexpr uint32_t STATE_NONE = UINT32_MAX;

/**
 * @brief Growing array of uint32_t split in cache blocks, so it never needs a large free area.
 */
class BlockArray
{
public:
    /**
     * @brief Creates an empty array.
     *
     * @param source Cache that hands out the blocks.
     */
    explicit BlockArray(RouteCache& source)
        : cache(source), shift(source.shift() - 2), mask((1u << shift) - 1) {}
    BlockArray(const BlockArray&) = delete;
    BlockArray& operator=(const BlockArray&) = delete;
    ~BlockArray() { release(); }

    /** @brief Element at a position below the reserved count. */
    uint32_t& operator[](uint32_t i) const { return blocks[i >> shift][i & mask]; }

    /**
     * @brief Makes room for a number of elements.
     *
     * @param count Elements needed in total.
     */
    void reserve(uint32_t count)
    {
        while (((uint32_t)blocks.size() << shift) < count)
        {
            blocks.push_back(nullptr);
            blocks.back() = reinterpret_cast<uint32_t*>(cache.takeBlock());
        }
    }

    /** @brief Frees every block. */
    void release()
    {
        for (uint32_t* block : blocks)
            heap_caps_free(block);
        blocks.clear();
    }

private:
    std::vector<uint32_t*, PsramAllocator<uint32_t*>> blocks;
    RouteCache& cache;
    uint32_t    shift;
    uint32_t    mask;
};

/**
 * @brief A* states: a node and the edge used to reach it, with its cost and its parent.
 *
 * @details States are stored in order of creation and never move, so they are named by their position.
 *          Those of the same node are chained, and a hash table finds the chain of a node.
 */
class StateTable
{
public:
    /**
     * @brief Creates the table.
     *
     * @param source Cache that hands out the memory.
     */
    explicit StateTable(RouteCache& source)
        : nodes(source), edges(source), costs(source), parents(source), nexts(source), heads(source)
    {
        setCapacity(1u << 10);
    }

    uint32_t node(uint32_t state) const   { return nodes[state]; }              /**< Node of a state */
    uint32_t edgeIn(uint32_t state) const { return edges[state]; }              /**< Edge a state arrives by */
    uint32_t cost(uint32_t state) const   { return costs[state]; }              /**< Cost from the origin */
    uint32_t size() const                 { return count; }                     /**< Number of states */

    /** @brief State before this one in the route, STATE_NONE at the origin. */
    uint32_t parent(uint32_t state) const
    {
        const uint32_t index = parents[state] & ~EXPANDED;
        return index == NO_PARENT ? STATE_NONE : index;
    }

    /** @brief Marks a state as expanded. Returns false when it already was. */
    bool expand(uint32_t state)
    {
        if (parents[state] & EXPANDED)
            return false;
        parents[state] |= EXPANDED;
        return true;
    }

    /** @brief How a new arrival at a node compares with the known ones. */
    enum class Arrival
    {
        USEFUL,    /**< It may give a better route */
        DOMINATED, /**< Another edge arrives so much cheaper that only a forbidden turn could justify it */
        WORSE      /**< The same edge already arrives as cheap */
    };

    /**
     * @brief Compares an arrival with the known states of its node.
     *
     * @param nodeId Node reached.
     * @param edge   Edge used.
     * @param g      Cost of the arrival.
     * @return How it compares.
     */
    Arrival compare(uint32_t nodeId, uint32_t edge, uint32_t g) const
    {
        Arrival result = Arrival::USEFUL;
        for (uint32_t state = heads[slotOf(nodeId)]; state != STATE_NONE; state = nexts[state])
        {
            if (edges[state] == edge)
            {
                if (costs[state] <= g)
                    return Arrival::WORSE;
            }
            else if (costs[state] + TURN_PENALTY_TENTHS <= g)
                result = Arrival::DOMINATED;
        }
        return result;
    }

    /**
     * @brief Adds a state or lowers the cost of the existing one.
     *
     * @param nodeId Node reached.
     * @param edge   Edge used, EDGE_NONE at the origin.
     * @param g      Cost from the origin.
     * @param from   Parent state, STATE_NONE at the origin.
     * @return The state.
     */
    uint32_t store(uint32_t nodeId, uint32_t edge, uint32_t g, uint32_t from)
    {
        const uint32_t parentBits = from == STATE_NONE ? NO_PARENT : from;
        uint32_t slot = slotOf(nodeId);
        for (uint32_t state = heads[slot]; state != STATE_NONE; state = nexts[state])
        {
            if (edges[state] != edge)
                continue;
            costs[state]   = g;
            parents[state] = parentBits | (parents[state] & EXPANDED);
            return state;
        }

        if (heads[slot] == STATE_NONE && ++nodeCount > capacity / 4 * 3)
        {
            setCapacity(capacity * 2);
            slot = slotOf(nodeId);
        }
        const uint32_t state = count;
        for (BlockArray* field : {&nodes, &edges, &costs, &parents, &nexts})
            field->reserve(count + 1);
        nodes[state]   = nodeId;
        edges[state]   = edge;
        costs[state]   = g;
        parents[state] = parentBits;
        nexts[state]   = heads[slot];
        heads[slot]    = state;
        ++count;
        return state;
    }

private:
    static constexpr uint32_t EXPANDED  = 0x80000000u; // top bit of parents
    static constexpr uint32_t NO_PARENT = 0x7FFFFFFFu;

    /**
     * @brief Slot of the chain of a node, or the empty slot where it would go.
     *
     * @param nodeId Node to look for.
     * @return Slot in heads.
     */
    uint32_t slotOf(uint32_t nodeId) const
    {
        // Fibonacci hashing: nearby nodes have consecutive numbers and would cluster.
        uint32_t slot = (nodeId * 2654435769u) >> slotShift;
        while (heads[slot] != STATE_NONE && nodes[heads[slot]] != nodeId)
            slot = (slot + 1) & (capacity - 1);
        return slot;
    }

    /**
     * @brief Resizes the hash table and links every state again.
     *
     * @param slots Number of slots, a power of two.
     */
    void setCapacity(uint32_t slots)
    {
        capacity  = slots;
        slotShift = 32 - __builtin_ctz(slots);
        heads.release();
        heads.reserve(slots);
        for (uint32_t i = 0; i < slots; ++i)
            heads[i] = STATE_NONE;
        for (uint32_t state = 0; state < count; ++state)
        {
            const uint32_t slot = slotOf(nodes[state]);
            nexts[state] = heads[slot];
            heads[slot]  = state;
        }
    }

    BlockArray nodes;
    BlockArray edges;
    BlockArray costs;
    BlockArray parents;
    BlockArray nexts;
    BlockArray heads;
    uint32_t   capacity  = 0;
    uint32_t   slotShift = 0;
    uint32_t   count     = 0;
    uint32_t   nodeCount = 0;
};

/** @brief Entry of the priority queue. */
struct QueueEntry
{
    uint32_t f;     /**< Estimated total cost */
    uint32_t state; /**< State to expand */

    /**
     * @brief Orders entries by estimated total cost.
     *
     * @param o Entry to compare with.
     * @return true when this entry costs more.
     */
    bool operator>(const QueueEntry& o) const { return f > o.f; }
};

/**
 * @brief Admissible heuristic: straight-line travel time at maximum road speed.
 *
 * @param lat        Latitude of the node in degrees
 * @param lon        Longitude of the node in degrees
 * @param dstLat     Destination latitude in degrees
 * @param dstLon     Destination longitude in degrees
 * @param cosDstLat  Cosine of the destination latitude (for longitude compensation)
 * @param maxSpeedMs Maximum speed in m/s for the active profile
 * @return Estimated cost in tenths of second, scaled by ASTAR_WEIGHT
 */
static uint32_t heuristic(float lat, float lon, float dstLat, float dstLon, float cosDstLat, float maxSpeedMs)
{
    float dlat  = dstLat - lat;
    float dlon  = (dstLon - lon) * cosDstLat;
    float dist  = sqrtf(dlat * dlat + dlon * dlon) * METERS_PER_DEGREE;
    // WALK (<=10 km/h): h at the profile speed is already tight, keep it admissible.
    float weight = (maxSpeedMs < 3.0f) ? 1.0f : ASTAR_WEIGHT;
    return (uint32_t)(dist / maxSpeedMs * 10.f * weight);
}

/**
 * @brief Tell whether the turn from one direction to another is sharper than 45 degrees.
 *
 * @param ax Incoming direction, east.
 * @param ay Incoming direction, north.
 * @param bx Outgoing direction, east.
 * @param by Outgoing direction, north.
 * @return true for a sharp turn; false when any of them is too short to tell.
 */
static bool isSharpTurn(float ax, float ay, float bx, float by)
{
    const float na = sqrtf(ax * ax + ay * ay);
    const float nb = sqrtf(bx * bx + by * by);
    return na > 1e-6f && nb > 1e-6f && (ax * bx + ay * by) / (na * nb) < TURN_MIN_ANGLE_COS;
}

/**
 * @brief Compute an A* route between two global node indices.
 *
 * Uses state (node, incoming edge) so turn restrictions and a turn penalty can
 * be honoured. The cost of an outgoing edge `e` from state `u` is increased by
 * the fixed TURN_PENALTY_TENTHS when the angle between the incoming and outgoing
 * edges exceeds 45 degrees (checked via dot < cos(45 deg), no acosf).
 * An arrival that costs more than another one plus that penalty is discarded,
 * unless the node has forbidden turns.
 *
 * @param graph       Loaded graph (RouteReader::load() must have succeeded)
 * @param srcNode     Global index of the source node
 * @param dstNode     Global index of the destination node
 * @param maxSpeedKmh Maximum speed in km/h for the active profile
 * @return TrackVector with route waypoints, or empty if no path found
 */
TrackVector astarRoute(const RouteReader& graph, uint32_t srcNode, uint32_t dstNode, float maxSpeedKmh)
{
    static constexpr uint32_t MAX_EXPANDED_STATES = 150000;
    const float maxSpeedMs = maxSpeedKmh / 3.6f;

    TrackVector result;

    float srcLat;
    float srcLon;
    float dstLat;
    float dstLon;
    if (!graph.getNodeCoords(srcNode, srcLat, srcLon) || !graph.getNodeCoords(dstNode, dstLat, dstLon))
        return result;
    const float cosDstLat = cosf(dstLat * 3.14159265f / 180.f);

    StateTable states(graph.blockCache());
    std::priority_queue<QueueEntry, std::deque<QueueEntry, PsramAllocator<QueueEntry>>, std::greater<QueueEntry>> queue;
    queue.push({heuristic(srcLat, srcLon, dstLat, dstLon, cosDstLat, maxSpeedMs),
                states.store(srcNode, EDGE_NONE, 0, STATE_NONE)});

    auto isUseful = [&](uint32_t node, uint32_t edge, uint32_t g)
    {
        const StateTable::Arrival arrival = states.compare(node, edge, g);
        return arrival == StateTable::Arrival::USEFUL ||
               (arrival == StateTable::Arrival::DOMINATED && graph.hasTurns(node));
    };

    uint32_t dstState = STATE_NONE;
    uint32_t expandedStates = 0;

    while (!queue.empty())
    {
        const uint32_t state = queue.top().state;
        queue.pop();
        // A state is queued again when its cost drops; only the first, cheapest one counts.
        if (!states.expand(state))
            continue;
        if (++expandedStates > MAX_EXPANDED_STATES)
        {
            ESP_LOGW(TAG_ASTAR, "A* budget reached (%u states expanded); route abandoned", (unsigned)expandedStates);
            break;
        }
        const uint32_t u = states.node(state);
        if (u == dstNode)
        {
            dstState = state;
            break;
        }

        RouteEdge edgeBuf[MAX_EDGES_PER_NODE];
        uint32_t edgeCount = 0;
        uint32_t firstEdge = 0;
        float ulat;
        float ulon;
        if (!graph.getEdgesForNode(u, edgeBuf, edgeCount, firstEdge) || !graph.getNodeCoords(u, ulat, ulon))
            continue;

        const uint32_t currentG  = states.cost(state);
        const uint32_t inEdge    = states.edgeIn(state);
        const uint32_t prevState = states.parent(state);
        const float    cosULat   = cosf(ulat * 3.14159265f / 180.f);
        const bool     turnsHere = inEdge != EDGE_NONE && graph.hasTurns(u);

        // Turn penalty only matters at junctions (degree >= 3): on a degree-2
        // node the only other edge is straight ahead or a U-turn, never a sharp
        // turn, so skip the coordinate fetches and angle computation entirely.
        float plat = 0.f;
        float plon = 0.f;
        const bool wantPenalty = prevState != STATE_NONE && edgeCount > 2 && states.node(prevState) != u &&
                                 graph.getNodeCoords(states.node(prevState), plat, plon);

        for (uint32_t ei = 0; ei < edgeCount; ++ei)
        {
            const RouteEdge& e = edgeBuf[ei];
            const uint32_t edge = firstEdge + ei;
            if (turnsHere && graph.isTurnForbidden(u, inEdge, edge))
                continue;

            // Checked before reading the coordinates, which may cost an SD read.
            uint32_t g = currentG + e.cost;
            if (!isUseful(e.dst_node, edge, g))
                continue;

            // A node that is not in the file is the far end of a one-way street: it leads nowhere.
            float alat;
            float alon;
            if (!graph.getNodeCoords(e.dst_node, alat, alon))
                continue;

            if (wantPenalty && isSharpTurn((ulon - plon) * cosULat, ulat - plat, (alon - ulon) * cosULat, alat - ulat))
            {
                g += TURN_PENALTY_TENTHS;
                if (!isUseful(e.dst_node, edge, g))
                    continue;
            }

            const uint32_t next = states.store(e.dst_node, edge, g, state);
            queue.push({g + heuristic(alat, alon, dstLat, dstLon, cosDstLat, maxSpeedMs), next});
        }
    }

    if (dstState == STATE_NONE)
        return result;

    size_t length = 0;
    for (uint32_t state = dstState; state != STATE_NONE; state = states.parent(state))
        ++length;
    result.resize(length);
    for (uint32_t state = dstState; state != STATE_NONE; state = states.parent(state))
    {
        wayPoint& wp = result[--length];
        if (!graph.getNodeCoords(states.node(state), wp.lat, wp.lon))
            return TrackVector();
    }
    return result;
}
