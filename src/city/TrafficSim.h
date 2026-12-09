// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Traffic agents: lane following with an IDM car-following model, signal and crossing compliance,
// conflict-aware intersection claims, turning, queueing, static obstacle avoidance (lane change),
// blocked-route recovery (u-turn / reroute / respawn), parking trips and distance based sim LOD.
//
// Update() stages: serial occupancy rebuild + intersection claims, data-parallel planning (read only
// snapshot, each agent writes only itself), serial integration and lane transitions. The result is
// identical for any thread count.

#include "city/CityShared.h"

namespace mage::city {

struct Vehicle {
    enum class State : uint8_t { Driving, Parked, External };
    uint32_t id = 0;
    State state = State::Driving;
    LaneId lane = kNone;
    float s = 0.0f, speed = 0.0f, accel = 0.0f;
    float length = 4.5f;
    float desiredFactor = 1.0f, headway = 1.4f, accMax = 2.0f, decel = 3.0f;
    std::vector<RoadStep> route;
    uint32_t ri = 0;
    LaneId nextLane = kNone;
    LaneId claim = kNone;
    ParkingId destSpot = kNone, atSpot = kNone;
    NodeId destNode = kNone;
    float dwell = 0.0f, stoppedTime = 0.0f, waitTime = 0.0f;
    int recoveries = 0;
    uint8_t lod = 0;
    float accDt = 0.0f;
    Vec2 pos{0, 0}, heading{1, 0};
    // plan outputs (valid for the current step)
    float planAcc = 0.0f, maxAdvance = 0.0f;
    LaneId laneChangeTo = kNone;
    bool blockedByObstacle = false, needReplan = false;
    uint32_t externalObstacle = kNone;
    bool boardingHold = false;
};

struct TrafficStats {
    uint64_t tripsCompleted = 0, laneChanges = 0, uturns = 0, forcedRespawns = 0, reroutes = 0, claimsDenied = 0;
    uint64_t pedYields = 0;
    int driving = 0, parked = 0, stopped = 0;
    int lodCount[3] = {0, 0, 0};
    int updated = 0;               // vehicles stepped this tick (LOD)
    double planUs = 0.0, advanceUs = 0.0, claimUs = 0.0;
};

class TrafficSim {
public:
    void Init(CityShared& shared, uint64_t seed);
    // Creates n vehicles (a mix of parked and already driving). Returns how many were created.
    int Populate(int n);
    void Update(float dt);

    // Manual placement for tests / scripted scenes. Returns vehicle id or kNone.
    uint32_t SpawnAt(LaneId lane, float s, NodeId destNode);
    uint32_t SpawnAtSpot(LaneId lane, float s, ParkingId dest);
    uint32_t SpawnParked(ParkingId spot, float dwell = 10.0f);
    uint32_t AddObstacle(LaneId lane, float s, float length = 4.5f);
    void RemoveObstacle(uint32_t id);
    // Relocates an obstacle (e.g. the player standing on the road) without growing the obstacle list.
    void MoveObstacle(uint32_t id, LaneId lane, float s, float length);

    bool TakeControl(uint32_t id);
    bool PlaceControlled(uint32_t id, Vec2 position, Vec2 heading, float speed);
    bool ReturnControl(uint32_t id);

    const std::vector<Vehicle>& Vehicles() const { return m_veh; }
    Vehicle& MutableVehicle(uint32_t id) { return m_veh[id]; }
    const TrafficStats& Stats() const { return m_stats; }
    double Time() const { return m_time; }
    // Order-sensitive hash of the full vehicle state (determinism checks).
    uint64_t StateHash() const;
    // Number of pairs of vehicles on the same lane whose bodies overlap (should stay 0).
    int CountOverlaps() const;
    // Vehicles currently on lane (front first); valid after Update().
    const std::vector<uint32_t>& LaneVehicles(LaneId l) const { return m_laneVeh[l]; }
    uint32_t SpotOwner(ParkingId p) const { return m_spotOwner[p]; }

private:
    struct Obstacle { uint32_t id; LaneId lane; float s, length; bool active; };

    void RebuildOccupancy();
    void UpdateLod();
    void UpdateParked(float dt);
    void ArbitrateClaims(const std::vector<uint32_t>& due);
    void Plan(Vehicle& v) const;
    void Advance(Vehicle& v);
    void ChooseNext(Vehicle& v);
    bool PlanRoute(Vehicle& v, RoadStep start, bool forceLoop);
    bool PickDestination(Vehicle& v);
    bool Depart(Vehicle& v);
    void Park(Vehicle& v);
    void ReleaseClaim(Vehicle& v);
    void Recover(Vehicle& v, bool obstacle);
    void ForcedRespawn(Vehicle& v);
    bool LaneFree(LaneId lane, float s, float length, uint32_t ignore) const;
    bool PlaceRandomly(Vehicle& v);
    Vehicle MakeVehicle();
    void RefreshPenalty();
    float SpeedScale() const;

    CityShared* m_sh = nullptr;
    const RoadNetwork* m_net = nullptr;
    Rng m_rng{1};
    std::vector<Vehicle> m_veh;
    std::vector<std::vector<uint32_t>> m_laneVeh;
    std::vector<uint32_t> m_touched, m_rank;
    std::vector<int> m_claimCount;
    std::vector<Obstacle> m_obstacles;
    std::vector<std::vector<uint32_t>> m_laneObs;
    std::vector<uint32_t> m_spotOwner;
    std::vector<double> m_roadBlockedUntil;
    std::vector<float> m_penalty;
    std::vector<uint32_t> m_due;
    bool m_anyBlocked = false;
    double m_time = 0.0;
    uint64_t m_tick = 0;
    TrafficStats m_stats;
};

} // namespace mage::city
