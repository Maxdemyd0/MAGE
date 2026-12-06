// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// City editing model (renderer / UI independent): road placement, intersection and signal editing,
// pedestrian destinations, parking and crossings, traffic spawn resolution, undo/redo and
// serialization. Every mutating operation is validated by building the road network; an edit that
// would produce an invalid city is rejected and the city is left unchanged (error text available).
// The in-app panel (CityDemo) and automated tests drive this same class.

#include "city/CityDesc.h"
#include "city/RoadNetwork.h"

#include <string>
#include <vector>

namespace mage::city {

struct EditorHit {
    enum class Kind { None, Node, Road, Poi } kind = Kind::None;
    uint32_t index = kNone;
    float t = 0.0f;            // roads: position along the road (0..1, original road)
    Vec2 point{0, 0};
    float distance = 0.0f;
};

class CityEditor {
public:
    explicit CityEditor(CityDesc desc = {});

    const CityDesc& Desc() const { return m_desc; }
    const std::string& LastError() const { return m_error; }
    uint64_t Revision() const { return m_revision; }   // increments on every successful edit / undo / redo
    bool Dirty() const { return m_revision != m_savedRevision; }

    // --- picking -------------------------------------------------------------------------------------------
    EditorHit Pick(Vec2 p, float radius) const;

    // --- road placement --------------------------------------------------------------------------------------
    // Adds a node (or returns the existing one within snap distance).
    NodeId AddNode(Vec2 p, float snap = 3.0f);
    bool MoveNode(NodeId n, Vec2 p);
    bool DeleteNode(NodeId n);                  // also deletes the roads that use it
    // Adds a road between existing nodes. Returns kNone (see LastError) when the city would become invalid.
    RoadId AddRoad(NodeId a, NodeId b, int lanesPerDir = 1, bool oneWay = false, std::vector<Vec2> via = {});
    // Convenience: places nodes at the two points (snapping) and a road between them.
    RoadId PlaceRoad(Vec2 from, Vec2 to, int lanesPerDir = 1, float snap = 3.0f);
    bool DeleteRoad(RoadId r);
    bool SetRoadLanes(RoadId r, int lanesPerDir);
    bool SetRoadSpeed(RoadId r, float metersPerSecond);
    bool SetRoadOneWay(RoadId r, bool oneWay);
    bool SetRoadCurve(RoadId r, std::vector<Vec2> via);
    // Splits a straight road at t, creating an intersection node. Returns the new node.
    NodeId SplitRoad(RoadId r, float t);

    // --- intersections and signals --------------------------------------------------------------------------------
    bool SetSignal(NodeId n, SignalMode mode);
    bool SetSignalOffset(NodeId n, float seconds);
    bool SetSignalTiming(float green, float yellow, float allRed);

    // --- destinations, parking, crossings ---------------------------------------------------------------------------
    PoiId AddPoi(Vec2 p, PoiKind kind, bool shelter = false);
    bool MovePoi(PoiId p, Vec2 pos);
    bool SetPoiKind(PoiId p, PoiKind kind, bool shelter);
    bool DeletePoi(PoiId p);
    bool AddParking(RoadId r, int side, float t, float length = 6.0f);
    bool AddCrossing(RoadId r, float t);
    bool DeleteCrossing(uint32_t index);
    bool DeleteParking(uint32_t index);

    // --- traffic spawning -----------------------------------------------------------------------------------------
    struct SpawnPoint { LaneId lane = kNone; float s = 0.0f; Vec2 pos{0, 0}; };
    // Resolves a world point to the nearest driving lane (builds the network); lane == kNone when off-road.
    SpawnPoint ResolveSpawn(Vec2 p, float maxDistance = 6.0f) const;

    // --- history / persistence ----------------------------------------------------------------------------------------
    bool Undo();
    bool Redo();
    bool CanUndo() const { return !m_undo.empty(); }
    bool CanRedo() const { return !m_redo.empty(); }
    bool Save(const std::string& path, std::string* error = nullptr);
    bool Load(const std::string& path, std::string* error = nullptr);
    // Full validation (builds the network).
    bool Validate(std::string* error = nullptr) const;

private:
    // Applies 'edit' to a copy; commits (with undo snapshot) only if the result validates.
    template <typename Fn>
    bool Apply(Fn&& edit);
    bool Commit(CityDesc next);
    CityDesc m_desc;
    std::vector<CityDesc> m_undo, m_redo;
    std::string m_error;
    uint64_t m_revision = 0, m_savedRevision = 0;
};

} // namespace mage::city
