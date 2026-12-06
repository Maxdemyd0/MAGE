// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Road network built from a CityDesc: roads -> directed lanes, intersection connector lanes with
// conflict sets, signal plans, sidewalks + crossings (pedestrian graph), parking spots and points of
// interest. Immutable after Build(), so every query is thread safe.

#include "city/CityDesc.h"
#include "city/SpatialGrid.h"

#include <array>

namespace mage::city {

enum class Turn : uint8_t { Straight, Left, Right, UTurn };

struct RoadStep {
    RoadId road = kNone;
    uint8_t dir = 0; // 0: a -> b, 1: b -> a
    bool operator==(const RoadStep& o) const { return road == o.road && dir == o.dir; }
};

struct Lane {
    LaneId id = kNone;
    bool connector = false;
    RoadId road = kNone;     // road lanes: the road. connectors: kNone
    NodeId node = kNone;     // connectors: the intersection
    NodeId fromNode = kNone, toNode = kNone;
    uint8_t dir = 0;
    int index = 0;           // road lanes: 0 = kerb lane ... lanesPerDir-1 = innermost
    float width = 3.4f;
    float speedLimit = 13.9f;
    float length = 0.0f;
    std::vector<Vec2> pts;
    std::vector<float> cum;  // cumulative length per point
    std::vector<LaneId> next;      // successors (road lane -> connectors, connector -> one road lane)
    // connectors
    std::vector<LaneId> conflicts;
    std::vector<CrossingId> crossings; // node-end crossings the connector passes over
    LaneId inLane = kNone, outLane = kNone;
    Turn turn = Turn::Straight;
    int priority = 2;
    // road lanes: signal phase of the approach to toNode (-1: none) and mid-block crossing zones
    int signalPhase = -1;
    struct Zone { CrossingId crossing; float s0, s1; };
    std::vector<Zone> zones;

    Vec2 PosAt(float s) const;
    Vec2 DirAt(float s) const;
};

struct Road {
    RoadDesc d;
    Vec2 a{0, 0}, b{0, 0}, dir{1, 0};
    float length = 0.0f;
    float halfWidth = 0.0f;      // carriageway half width
    float setback[2] = {0, 0};   // stop line distance from node a / node b
    std::vector<LaneId> lanes[2];
    CrossingId endCrossing[2] = {kNone, kNone};
    bool Exists(int dir) const { return dir == 0 || !d.oneWay; }
};

struct Node {
    NodeDesc d;
    std::vector<RoadId> roads;      // sorted by angle (ccw)
    std::vector<uint8_t> roadEnd;   // parallel: 0 if the road starts here, 1 if it ends here
    std::vector<int> roadPhase;     // parallel: signal phase of that road approach (-1: unsignalized)
    std::vector<LaneId> connectors;
    float setback = 4.0f;
    bool signalized = false;
    int phaseCount = 0;
};

struct Crossing {
    CrossingId id = kNone;
    RoadId road = kNone;
    NodeId node = kNone;       // kNone for mid-block crossings
    int end = 2;               // 0/1: at the a/b end, 2: mid-block
    float roadDist = 0.0f;     // distance of the centre from node a along the road
    float width = 3.0f;        // size of the zone along the road
    Vec2 center{0, 0};
    float span = 0.0f;         // carriageway width to cross
    PedVertexId vRight = kNone, vLeft = kNone; // sidewalk vertices on the right/left of the a->b direction
    uint32_t edge = kNone;
    int signalPhase = -1;      // phase of the road approach at the node (-1: unsignalized/mid)
    std::vector<LaneId> lanes; // mid-block: road lanes whose zone this crossing occupies
};

struct PedEdge {
    PedVertexId a = kNone, b = kNone;
    float length = 0.0f;
    CrossingId crossing = kNone;
    RoadId road = kNone;
};

struct Poi {
    Vec2 pos{0, 0};
    PoiKind kind = PoiKind::Shop;
    bool shelter = false;
    PedVertexId vertex = kNone;
};

struct ParkingSpot {
    ParkingId id = kNone;
    RoadId road = kNone;
    uint8_t dir = 0;
    LaneId lane = kNone;
    float s = 0.0f;
    float length = 6.0f;
    Vec2 pos{0, 0}, heading{1, 0};
};

struct RouteQuery {
    RoadStep start;
    bool goalIsEdge = true;      // true: reach goalEdge; false: reach goalNode
    RoadStep goalEdge;
    NodeId goalNode = kNone;
    bool forceLoop = false;      // start == goal still needs a full loop
    const std::vector<float>* roadPenalty = nullptr; // extra seconds per road (blocked roads are large)
};

class RoadNetwork {
public:
    bool Build(const CityDesc& desc, std::string* error = nullptr);
    const CityDesc& Desc() const { return m_desc; }          // expanded (curves tessellated into segments)
    const CityDesc& OriginalDesc() const { return m_original; }

    const std::vector<Node>& Nodes() const { return m_nodes; }
    const std::vector<Road>& Roads() const { return m_roads; }
    const std::vector<Lane>& Lanes() const { return m_lanes; }
    const std::vector<Crossing>& Crossings() const { return m_crossings; }
    const std::vector<ParkingSpot>& Parking() const { return m_parking; }
    const std::vector<Poi>& Pois() const { return m_pois; }
    const std::vector<Vec2>& PedVertices() const { return m_pedVerts; }
    const std::vector<PedEdge>& PedEdges() const { return m_pedEdges; }
    const std::vector<std::vector<uint32_t>>& PedAdjacency() const { return m_pedAdj; }
    Vec2 BoundsMin() const { return m_bmin; }
    Vec2 BoundsMax() const { return m_bmax; }

    NodeId StepFromNode(RoadStep s) const { return s.dir == 0 ? m_roads[s.road].d.a : m_roads[s.road].d.b; }
    NodeId StepToNode(RoadStep s) const { return s.dir == 0 ? m_roads[s.road].d.b : m_roads[s.road].d.a; }

    // Closest lane (road or connector) to p within maxDist; returns kNone if none. s: position on it.
    LaneId NearestLane(Vec2 p, float maxDist, float* sOut = nullptr) const;
    void LanesNear(Vec2 p, float radius, std::vector<LaneId>& out) const;
    // Closest pedestrian vertex to p (linear scan fallback beyond the grid); kNone if no vertices.
    PedVertexId NearestPedVertex(Vec2 p) const;

    // Edge based A*: never makes U-turns except at dead ends. steps[0] is the start edge.
    bool FindRoute(const RouteQuery& q, std::vector<RoadStep>& steps) const;
    // Pedestrian A* over the sidewalk graph (crossings cost extra). Thread safe (thread-local scratch).
    bool FindPedPath(PedVertexId from, PedVertexId to, std::vector<PedVertexId>& verts, float crossingPenalty = 25.0f) const;

    // Counts for tests / debugging.
    size_t RoadLaneCount() const;
    size_t ConnectorCount() const;

    Turn ClassifyTurn(Vec2 hin, Vec2 hout) const;
    Vec2 StepHeading(RoadStep s) const { return s.dir == 0 ? m_roads[s.road].dir : -m_roads[s.road].dir; }

private:
    void BuildNodes();
    void BuildRoads();
    void BuildCrossings();
    void BuildConnectors();
    void BuildSignalPhases();
    void BuildPedGraph();
    void BuildParking();
    void BuildSpatial();
    void FinishLane(Lane& l) const;
    LaneId AddLane(Lane&& l);

    CityDesc m_desc, m_original;
    std::vector<Node> m_nodes;
    std::vector<Road> m_roads;
    std::vector<Lane> m_lanes;
    std::vector<Crossing> m_crossings;
    std::vector<ParkingSpot> m_parking;
    std::vector<Poi> m_pois;
    std::vector<Vec2> m_pedVerts;
    std::vector<PedEdge> m_pedEdges;
    std::vector<std::vector<uint32_t>> m_pedAdj;
    // road side vertex tables: [road][end][side] (side 0 = right of a->b)
    std::vector<std::array<std::array<PedVertexId, 2>, 2>> m_sideVertex;
    SpatialGrid m_laneGrid;
    Vec2 m_bmin{0, 0}, m_bmax{0, 0};
    std::string m_buildError;
    float m_maxSpeed = 14.0f;
};

inline constexpr float kCrossingWidth = 3.0f;

} // namespace mage::city
