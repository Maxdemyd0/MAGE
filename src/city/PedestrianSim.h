// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Pedestrian agents: daily routines between points of interest, sidewalk pathfinding on the road
// network's pedestrian graph, signal/gap aware crossings, neighbour avoidance, weather reactions
// (umbrellas, hurrying, sheltering) and distance based sim LOD.
//
// Update() stages: data-parallel (read only snapshot) pathfinding / steering / crossing decisions,
// then serial integration and state transitions. Identical results for any thread count.

#include "city/CityShared.h"
#include "city/TrafficSim.h"

namespace mage::city {

struct Pedestrian {
    enum class State : uint8_t { Inside, NeedPath, Walking, WaitCross, Crossing };
    uint32_t id = 0;
    State state = State::Inside;
    Vec2 pos{0, 0}, heading{1, 0};
    float speed = 0.0f, speedPref = 1.4f, lateral = 0.0f;
    // route
    std::vector<PedVertexId> path;
    uint32_t pi = 1;                 // path[pi] is the vertex being walked to
    uint32_t edge = kNone;
    float t = 0.0f;                  // distance along the current edge
    PedVertexId goalVertex = kNone, standVertex = kNone;
    PoiId home = kNone, work = kNone, goalPoi = kNone, atPoi = kNone, savedGoal = kNone;
    bool umbrella = false, sheltering = false;
    float wake = 7.0f, workStart = 9.0f, workEnd = 17.0f, sleep = 23.0f;
    double dwellUntil = 0.0;          // absolute simulated hours
    float waitTime = 0.0f;
    CrossingId crossing = kNone;
    uint8_t lod = 0;
    float accDt = 0.0f;
    // plan outputs
    float wantSpeed = 0.0f, wantLat = 0.0f;
    bool canCross = false, hurry = false;
};

struct PedStats {
    int inside = 0, walking = 0, waiting = 0, crossing = 0, sheltering = 0;
    int lodCount[3] = {0, 0, 0};
    int updated = 0;
    uint64_t crossingsDone = 0, arrivals = 0, vehicleCollisions = 0, shelterTrips = 0, hurried = 0, pathFailures = 0;
    double planUs = 0.0, advanceUs = 0.0;
};

class PedestrianSim {
public:
    void Init(CityShared& shared, const TrafficSim* traffic, uint64_t seed);
    int Populate(int n);
    void Update(float dt);

    const std::vector<Pedestrian>& Pedestrians() const { return m_ped; }
    Pedestrian& MutablePedestrian(uint32_t id) { return m_ped[id]; }
    const PedStats& Stats() const { return m_stats; }
    // Bodies the simulation does not own (the player): pedestrians steer around and slow for them.
    void SetExternalActors(std::vector<Vec2> positions) { m_external = std::move(positions); }
    uint64_t StateHash() const;
    // Smallest distance between two outdoor pedestrians (O(n^2); tests only).
    float MinSeparation() const;
    // Manual placement: put a pedestrian on a sidewalk vertex heading for a vertex (tests).
    uint32_t SpawnWalker(PedVertexId from, PedVertexId to);

private:
    void Plan(Pedestrian& p) const;
    float Steer(const Pedestrian& p, float& speed, float limit, bool slow) const;
    void Advance(Pedestrian& p, float dt);
    void EnterEdge(Pedestrian& p);
    void Arrive(Pedestrian& p);
    void LeavePoi(Pedestrian& p);
    PoiId PickGoal(const Pedestrian& p, double hour);
    double DwellFor(const Pedestrian& p, PoiId poi, double hour);
    bool CrossingClear(const Pedestrian& p, const Crossing& c) const;
    void StartShelter(Pedestrian& p);
    void ResumeFromShelter(Pedestrian& p);
    void CheckCollisions(const Pedestrian& p);
    Pedestrian MakePed();
    float WeatherSpeed(const Pedestrian& p) const;

    CityShared* m_sh = nullptr;
    const RoadNetwork* m_net = nullptr;
    const TrafficSim* m_traffic = nullptr;
    Rng m_rng{1};
    std::vector<Pedestrian> m_ped;
    SpatialGrid m_grid;
    std::vector<uint32_t> m_due;
    std::vector<Vec2> m_external;
    std::vector<PoiId> m_poisByKind[5];
    std::vector<PoiId> m_shelters;
    uint64_t m_tick = 0;
    PedStats m_stats;
};

} // namespace mage::city
