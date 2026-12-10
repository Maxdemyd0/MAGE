// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/TrafficSim.h"

#include <algorithm>
#include <chrono>

namespace mage::city {

namespace {
constexpr float kS0 = 2.0f;           // standstill gap
constexpr int kLodPeriod[3] = {1, 4, 16};
using Clock = std::chrono::steady_clock;
double Us(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); }
} // namespace

void TrafficSim::Init(CityShared& shared, uint64_t seed) {
    m_sh = &shared;
    m_net = shared.net;
    m_rng = Rng(seed);
    m_veh.clear();
    m_laneVeh.assign(m_net->Lanes().size(), {});
    m_laneObs.assign(m_net->Lanes().size(), {});
    m_claimCount.assign(m_net->Lanes().size(), 0);
    m_spotOwner.assign(m_net->Parking().size(), kNone);
    m_roadBlockedUntil.assign(m_net->Roads().size(), 0.0);
    m_penalty.assign(m_net->Roads().size(), 0.0f);
    m_touched.clear();
    m_rank.clear();
    m_obstacles.clear();
    m_time = 0.0;
    m_tick = 0;
    m_stats = {};
    m_anyBlocked = false;
}

float TrafficSim::SpeedScale() const {
    const Weather& w = m_sh->weather;
    return std::max(0.4f, 1.0f - 0.18f * w.rain - 0.25f * w.snow);
}

Vehicle TrafficSim::MakeVehicle() {
    Vehicle v;
    v.id = static_cast<uint32_t>(m_veh.size());
    v.length = m_rng.Range(4.0f, 5.2f);
    v.desiredFactor = m_rng.Range(0.85f, 1.08f);
    v.headway = m_rng.Range(1.1f, 1.7f);
    v.accMax = m_rng.Range(1.5f, 2.4f);
    v.decel = m_rng.Range(2.5f, 3.5f);
    return v;
}

void TrafficSim::RefreshPenalty() {
    bool any = false;
    for (size_t i = 0; i < m_penalty.size(); ++i) {
        const bool blocked = m_roadBlockedUntil[i] > m_time;
        m_penalty[i] = blocked ? 600.0f : 0.0f;
        any = any || blocked;
    }
    m_anyBlocked = any;
}

bool TrafficSim::LaneFree(LaneId lane, float s, float length, uint32_t ignore) const {
    for (uint32_t id : m_laneVeh[lane]) {
        if (id == ignore) continue;
        const Vehicle& o = m_veh[id];
        if (std::fabs(o.s - s) < (o.length + length) * 0.5f + 2.5f) return false;
    }
    for (uint32_t oid : m_laneObs[lane]) {
        const Obstacle& o = m_obstacles[oid];
        if (o.active && std::fabs(o.s - s) < (o.length + length) * 0.5f + 2.5f) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
//  Population and trips
// ---------------------------------------------------------------------------------------------
bool TrafficSim::PickDestination(Vehicle& v) {
    if (v.destSpot != kNone && m_spotOwner[v.destSpot] == v.id) m_spotOwner[v.destSpot] = kNone;
    v.destSpot = kNone;
    v.destNode = kNone;
    const uint32_t nSpots = static_cast<uint32_t>(m_net->Parking().size());
    if (nSpots) {
        for (int tries = 0; tries < 24; ++tries) {
            const uint32_t p = m_rng.Index(nSpots);
            if (m_spotOwner[p] == kNone) {
                m_spotOwner[p] = v.id;
                v.destSpot = p;
                return true;
            }
        }
    }
    v.destNode = m_rng.Index(static_cast<uint32_t>(m_net->Nodes().size()));
    return true;
}

bool TrafficSim::PlanRoute(Vehicle& v, RoadStep start, bool forceLoop) {
    RouteQuery q;
    q.start = start;
    q.roadPenalty = &m_penalty;
    if (v.destSpot != kNone) {
        const ParkingSpot& sp = m_net->Parking()[v.destSpot];
        q.goalIsEdge = true;
        q.goalEdge = {sp.road, sp.dir};
        q.forceLoop = forceLoop;
        // already on the spot's road, spot still ahead: no loop needed
        if (start == q.goalEdge && !forceLoop && m_net->Lanes()[v.lane].road == sp.road && v.s > sp.s - 1.0f) q.forceLoop = true;
    } else {
        q.goalIsEdge = false;
        q.goalNode = v.destNode;
    }
    std::vector<RoadStep> steps;
    if (!m_net->FindRoute(q, steps)) return false;
    v.route = std::move(steps);
    v.ri = 0;
    return true;
}

void TrafficSim::ChooseNext(Vehicle& v) {
    const Lane& L = m_net->Lanes()[v.lane];
    v.nextLane = kNone;
    if (L.connector) {
        v.nextLane = L.outLane;
        return;
    }
    // Node destinations never end: the moment we are on the last road, pick the next trip.
    if (v.destSpot == kNone && v.ri + 1 >= v.route.size()) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            NodeId n = m_rng.Index(static_cast<uint32_t>(m_net->Nodes().size()));
            if (n == L.toNode) continue;
            v.destNode = n;
            if (PlanRoute(v, v.route[v.ri], false) && v.route.size() > 1) break;
        }
    }
    if (v.ri + 1 >= v.route.size()) return; // final road of a parking trip
    const RoadStep nxt = v.route[v.ri + 1];
    int wantIdx = -1;
    if (v.ri + 2 < v.route.size()) {
        const Turn t = m_net->ClassifyTurn(m_net->StepHeading(nxt), m_net->StepHeading(v.route[v.ri + 2]));
        const int nOut = m_net->Roads()[v.route[v.ri + 2].road].d.lanesPerDir;
        const int nNext = m_net->Roads()[nxt.road].d.lanesPerDir;
        if (t == Turn::Right) wantIdx = 0;
        else if (t == Turn::Left) wantIdx = nNext - 1;
        (void)nOut;
    } else if (v.destSpot != kNone) {
        wantIdx = 0;
    }
    int best = 1 << 20;
    for (LaneId c : L.next) {
        const Lane& conn = m_net->Lanes()[c];
        const Lane& out = m_net->Lanes()[conn.outLane];
        if (out.road != nxt.road || out.dir != nxt.dir) continue;
        const int score = std::abs(out.index - (wantIdx >= 0 ? wantIdx : L.index));
        if (score < best) { best = score; v.nextLane = c; }
    }
    if (v.nextLane == kNone) v.needReplan = true;
}

int TrafficSim::Populate(int n) {
    const auto& lanes = m_net->Lanes();
    int created = 0;
    for (int i = 0; i < n; ++i) {
        Vehicle v = MakeVehicle();
        m_veh.push_back(v);
        m_rank.push_back(0);
        Vehicle& ref = m_veh.back();
        const bool parkFirst = !m_net->Parking().empty() && m_rng.Float() < 0.3f;
        bool ok = false;
        if (parkFirst) {
            for (int t = 0; t < 30 && !ok; ++t) {
                const ParkingId p = m_rng.Index(static_cast<uint32_t>(m_net->Parking().size()));
                if (m_spotOwner[p] != kNone) continue;
                m_spotOwner[p] = ref.id;
                ref.atSpot = p;
                ref.dwell = m_rng.Range(0.0f, 20.0f);
                Park(ref);
                --m_stats.tripsCompleted; // initial parking is not a completed trip
                ok = true;
            }
        }
        if (!ok) {
            // rebuild occupancy lists so LaneFree sees vehicles placed earlier in this loop
            RebuildOccupancy();
            ok = PlaceRandomly(ref);
        }
        if (!ok) {   // the network is full: a vehicle without a lane must not stay in the simulation
            m_veh.pop_back();
            m_rank.pop_back();
            break;
        }
        ++created;
        (void)lanes;
    }
    RebuildOccupancy();
    return created;
}

bool TrafficSim::PlaceRandomly(Vehicle& v) {
    const auto& lanes = m_net->Lanes();
    const uint32_t nLanes = static_cast<uint32_t>(lanes.size());
    for (int t = 0; t < 80; ++t) {
        const LaneId id = m_rng.Index(nLanes);
        const Lane& L = lanes[id];
        if (L.connector || L.length < v.length + 20.0f) continue;
        const float s = m_rng.Range(v.length + 3.0f, L.length - 14.0f);
        if (!LaneFree(id, s, v.length, v.id)) continue;
        bool inZone = false;
        for (const auto& z : L.zones) inZone = inZone || (s > z.s0 - 6.0f && s < z.s1 + 3.0f);
        if (inZone) continue;
        v.lane = id;
        v.s = s;
        v.speed = 0.0f;
        v.state = Vehicle::State::Driving;
        v.claim = kNone;
        PickDestination(v);
        if (!PlanRoute(v, {L.road, L.dir}, false)) {
            if (v.destSpot != kNone) m_spotOwner[v.destSpot] = kNone;
            v.destSpot = kNone;
            continue;
        }
        ChooseNext(v);
        v.pos = L.PosAt(s);
        v.heading = L.DirAt(s);
        // reflect in the lane list so later placements keep their distance
        if (m_laneVeh[id].empty()) m_touched.push_back(id);
        m_laneVeh[id].push_back(v.id);
        return true;
    }
    return false;
}

uint32_t TrafficSim::SpawnAt(LaneId lane, float s, NodeId destNode) {
    const Lane& L = m_net->Lanes()[lane];
    if (L.connector) return kNone;
    RebuildOccupancy();
    Vehicle v = MakeVehicle();
    if (!LaneFree(lane, s, v.length, kNone)) return kNone;
    m_veh.push_back(v);
    m_rank.push_back(0);
    Vehicle& r = m_veh.back();
    r.lane = lane;
    r.s = s;
    r.destNode = destNode;
    if (!PlanRoute(r, {L.road, L.dir}, false)) { m_veh.pop_back(); m_rank.pop_back(); return kNone; }
    ChooseNext(r);
    r.pos = L.PosAt(s);
    r.heading = L.DirAt(s);
    RebuildOccupancy();
    return r.id;
}

uint32_t TrafficSim::SpawnAtSpot(LaneId lane, float s, ParkingId dest) {
    const Lane& L = m_net->Lanes()[lane];
    if (L.connector || dest >= m_net->Parking().size() || m_spotOwner[dest] != kNone) return kNone;
    RebuildOccupancy();
    Vehicle v = MakeVehicle();
    if (!LaneFree(lane, s, v.length, kNone)) return kNone;
    m_veh.push_back(v);
    m_rank.push_back(0);
    Vehicle& r = m_veh.back();
    r.lane = lane;
    r.s = s;
    r.destSpot = dest;
    m_spotOwner[dest] = r.id;
    if (!PlanRoute(r, {L.road, L.dir}, false)) {
        m_spotOwner[dest] = kNone;
        m_veh.pop_back();
        m_rank.pop_back();
        return kNone;
    }
    ChooseNext(r);
    r.pos = L.PosAt(s);
    r.heading = L.DirAt(s);
    RebuildOccupancy();
    return r.id;
}

uint32_t TrafficSim::SpawnParked(ParkingId spot, float dwell) {
    if (spot >= m_net->Parking().size() || m_spotOwner[spot] != kNone) return kNone;
    Vehicle v = MakeVehicle();
    m_veh.push_back(v);
    m_rank.push_back(0);
    Vehicle& r = m_veh.back();
    m_spotOwner[spot] = r.id;
    r.atSpot = spot;
    r.dwell = dwell;
    Park(r);
    --m_stats.tripsCompleted;
    return r.id;
}

void TrafficSim::Park(Vehicle& v) {
    ReleaseClaim(v);
    const ParkingSpot& sp = m_net->Parking()[v.destSpot != kNone ? v.destSpot : v.atSpot];
    if (v.destSpot != kNone) {
        v.atSpot = v.destSpot;
        v.destSpot = kNone;
    }
    v.state = Vehicle::State::Parked;
    v.lane = kNone;
    v.speed = 0.0f;
    v.accel = 0.0f;
    v.nextLane = kNone;
    v.route.clear();
    v.ri = 0;
    v.pos = sp.pos;
    v.heading = sp.heading;
    v.stoppedTime = 0.0f;
    if (v.dwell <= 0.0f) v.dwell = m_rng.Range(8.0f, 40.0f);
    ++m_stats.tripsCompleted;
}

bool TrafficSim::Depart(Vehicle& v) {
    const ParkingSpot& sp = m_net->Parking()[v.atSpot];
    if (!LaneFree(sp.lane, sp.s, v.length, v.id)) return false;
    // pick a destination first; remember the occupied spot until it worked
    const ParkingId home = v.atSpot;
    v.lane = sp.lane;
    v.s = sp.s;
    v.speed = 0.0f;
    PickDestination(v);
    if (!PlanRoute(v, {sp.road, sp.dir}, false)) {
        if (v.destSpot != kNone) m_spotOwner[v.destSpot] = kNone;
        v.destSpot = kNone;
        v.lane = kNone;
        return false;
    }
    v.state = Vehicle::State::Driving;
    v.atSpot = kNone;
    m_spotOwner[home] = kNone;
    v.stoppedTime = 0.0f;
    v.waitTime = 0.0f;
    ChooseNext(v);
    if (m_laneVeh[sp.lane].empty()) m_touched.push_back(sp.lane);
    m_laneVeh[sp.lane].push_back(v.id); // keeps LaneFree honest for the rest of this tick
    return true;
}

void TrafficSim::UpdateParked(float dt) {
    for (Vehicle& v : m_veh) {
        if (v.state != Vehicle::State::Parked || v.boardingHold) continue;
        v.dwell -= dt;
        if (v.dwell <= 0.0f && !Depart(v)) v.dwell = 1.0f;
    }
}

void TrafficSim::ReleaseClaim(Vehicle& v) {
    if (v.claim == kNone) return;
    --m_claimCount[v.claim];
    for (CrossingId c : m_net->Lanes()[v.claim].crossings) --m_sh->crossings[c].vehClaims;
    v.claim = kNone;
}

// ---------------------------------------------------------------------------------------------
//  Per tick stages
// ---------------------------------------------------------------------------------------------
void TrafficSim::RebuildOccupancy() {
    for (LaneId l : m_touched) m_laneVeh[l].clear();
    m_touched.clear();
    m_rank.resize(m_veh.size(), 0);
    for (const Vehicle& v : m_veh) {
        if (v.state != Vehicle::State::Driving || v.lane == kNone) continue;
        if (m_laneVeh[v.lane].empty()) m_touched.push_back(v.lane);
        m_laneVeh[v.lane].push_back(v.id);
    }
    for (LaneId l : m_touched) {
        auto& list = m_laneVeh[l];
        std::sort(list.begin(), list.end(), [&](uint32_t a, uint32_t b) {
            const Vehicle &x = m_veh[a], &y = m_veh[b];
            return x.s != y.s ? x.s > y.s : a < b;
        });
        for (size_t k = 0; k < list.size(); ++k) m_rank[list[k]] = static_cast<uint32_t>(k);
    }
}

void TrafficSim::UpdateLod() {
    for (Vehicle& v : m_veh) v.lod = static_cast<uint8_t>(m_sh->LodFor(v.pos));
}

void TrafficSim::ArbitrateClaims(const std::vector<uint32_t>& due) {
    const auto& lanes = m_net->Lanes();
    struct Cand { float dist; uint32_t id; };
    static thread_local std::vector<Cand> cands;
    cands.clear();
    for (uint32_t id : due) {
        const Vehicle& v = m_veh[id];
        if (v.lane == kNone || v.claim != kNone || v.nextLane == kNone) continue;
        const Lane& L = lanes[v.lane];
        if (L.connector || !lanes[v.nextLane].connector) continue;
        cands.push_back({L.length - (v.s + v.length * 0.5f), id});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.dist != b.dist ? a.dist < b.dist : a.id < b.id; });
    for (const Cand& c : cands) {
        Vehicle& v = m_veh[c.id];
        const Lane& L = lanes[v.lane];
        const Lane& C = lanes[v.nextLane];
        const float dist = std::max(c.dist, 0.0f);
        const float brake = v.speed * v.speed / (2.0f * 3.0f) + v.speed * v.accDt + 3.0f;
        if (dist > brake + 6.0f) continue;
        bool ok = true;
        const SignalState st = m_sh->signals->State(L.toNode, L.signalPhase);
        if (st == SignalState::Red) ok = false;
        else if (st == SignalState::Yellow) ok = v.speed > 2.0f && dist <= v.speed * v.speed / (2.0f * 3.5f) + 0.5f;
        if (ok) {
            for (CrossingId cid : C.crossings) {
                const CrossingRuntime& rt = m_sh->crossings[cid];
                const bool canStop = dist > v.speed * v.speed / 8.0f + 1.0f;
                if (rt.pedsOn > 0 || (rt.pedPatience > 6.0f && canStop)) {
                    ok = false;
                    ++m_stats.pedYields;
                    break;
                }
            }
        }
        if (ok)
            for (LaneId k : C.conflicts)
                if (m_claimCount[k] > 0) { ok = false; break; }
        if (ok && v.waitTime < 6.0f) {
            for (LaneId k : C.conflicts) {
                const Lane& K = lanes[k];
                if (K.priority <= C.priority) continue;
                const auto& list = m_laneVeh[K.inLane];
                if (list.empty()) continue;
                const Vehicle& f = m_veh[list.front()]; // only the front vehicle of the feeding lane matters
                const float d = lanes[K.inLane].length - (f.s + f.length * 0.5f);
                if (f.speed > 1.0f && d < std::max(8.0f, f.speed * 3.5f)) { ok = false; break; }
            }
        }
        if (ok) {
            const Lane& out = lanes[C.outLane];
            const auto& list = m_laneVeh[out.id];
            const float tailRear = list.empty() ? 1e9f : m_veh[list.back()].s - m_veh[list.back()].length * 0.5f;
            if (tailRear < static_cast<float>(m_claimCount[C.id] + 1) * (v.length + 1.5f)) ok = false;
            for (uint32_t oid : m_laneObs[out.id])
                if (m_obstacles[oid].active && m_obstacles[oid].s < 20.0f) ok = false;
        }
        if (ok) {
            v.claim = C.id;
            v.waitTime = 0.0f;
            ++m_claimCount[C.id];
            for (CrossingId cid : C.crossings) ++m_sh->crossings[cid].vehClaims;
        } else {
            ++m_stats.claimsDenied;
            if (dist < 4.0f && v.speed < 0.5f) v.waitTime += v.accDt;
        }
    }
}

void TrafficSim::Plan(Vehicle& v) const {
    if (v.boardingHold) {
        v.planAcc = -8.0f;
        v.maxAdvance = 0.0f;
        v.laneChangeTo = kNone;
        v.blockedByObstacle = v.needReplan = false;
        return;
    }
    const auto& lanes = m_net->Lanes();
    const Lane& L = lanes[v.lane];
    const float front = v.s + v.length * 0.5f;
    const float distToEnd = std::max(0.0f, L.length - front);
    float gap = 1e9f, vLead = 0.0f;
    bool obst = false;
    auto consider = [&](float g, float vl, bool isObstacle) {
        if (g < gap) {
            gap = g;
            vLead = vl;
            obst = isObstacle;
        }
    };
    // leader on this lane
    const auto& list = m_laneVeh[v.lane];
    const uint32_t rank = m_rank[v.id];
    if (rank > 0 && rank < list.size() && list[rank] == v.id) {
        const Vehicle& l = m_veh[list[rank - 1]];
        consider(l.s - l.length * 0.5f - front, l.speed, false);
    }
    for (uint32_t oid : m_laneObs[v.lane]) {
        const Obstacle& o = m_obstacles[oid];
        if (o.active && o.s > v.s) consider(o.s - o.length * 0.5f - front, 0.0f, true);
    }
    // look ahead through the connector into the next road lane
    {
        float dist = distToEnd;
        LaneId nl = v.nextLane;
        for (int hop = 0; hop < 2 && nl != kNone && dist < 200.0f; ++hop) {
            const auto& nlist = m_laneVeh[nl];
            if (!nlist.empty()) {
                const Vehicle& t = m_veh[nlist.back()];
                consider(dist + t.s - t.length * 0.5f, t.speed, false);
            }
            for (uint32_t oid : m_laneObs[nl]) {
                const Obstacle& o = m_obstacles[oid];
                if (o.active) consider(dist + o.s - o.length * 0.5f, 0.0f, true);
            }
            dist += lanes[nl].length;
            if (lanes[nl].connector) nl = lanes[nl].outLane;
            else break;
        }
    }
    // vehicles that peeled off onto a sibling connector right in front of us
    if (!L.connector) {
        for (LaneId sib : L.next) {
            if (sib == v.nextLane || m_laneVeh[sib].empty()) continue;
            const Vehicle& t = m_veh[m_laneVeh[sib].back()];
            const float g = distToEnd + t.s - t.length * 0.5f;
            if (g < 12.0f) consider(g, t.speed, false);
        }
    }
    // stop line when we do not hold the intersection
    if (!L.connector && (v.nextLane == kNone || v.claim != v.nextLane)) consider(distToEnd, 0.0f, false);
    // mid-block pedestrian crossings
    const float stopDist = v.speed * v.speed / (2.0f * 3.0f);
    for (const Lane::Zone& z : L.zones) {
        if (front >= z.s0) continue;
        const CrossingRuntime& rt = m_sh->crossings[z.crossing];
        const float g = z.s0 - 1.0f - front;
        if (rt.pedsOn > 0 || (rt.pedPatience > 6.0f && g > stopDist + 1.0f)) consider(std::max(g, 0.0f), 0.0f, false);
    }
    // parking target
    v.laneChangeTo = kNone;
    v.needReplan = false;
    const bool lastStep = v.ri + 1 >= v.route.size();
    if (lastStep && v.destSpot != kNone && !L.connector) {
        const ParkingSpot& sp = m_net->Parking()[v.destSpot];
        const bool onRoad = L.road == sp.road && L.dir == sp.dir;
        if (onRoad && L.id == sp.lane) {
            if (v.s < sp.s + 0.3f) consider(sp.s - v.s + kS0, 0.0f, false);
            else if (v.s > sp.s + 1.5f) v.needReplan = true;
        } else if (onRoad) {
            if (v.s > sp.s + 1.5f || distToEnd < 25.0f) v.needReplan = true;
            if (v.s < sp.s - 12.0f && L.index > 0) {
                const LaneId target = m_net->Roads()[L.road].lanes[L.dir][L.index - 1];
                if (LaneFree(target, v.s, v.length + 2.0f, v.id)) v.laneChangeTo = target;
            }
        } else {
            v.needReplan = true;
        }
    }
    // free speed and the IDM acceleration
    const Weather& w = m_sh->weather;
    float v0 = L.speedLimit * v.desiredFactor * SpeedScale();
    if (L.connector) v0 = std::min(v0, L.speedLimit);
    if (!L.connector && v.nextLane != kNone) {
        const float vt = lanes[v.nextLane].speedLimit;
        if (vt < v0) v0 = std::min(v0, std::sqrt(vt * vt + 2.0f * 1.8f * distToEnd));
    }
    v0 = std::max(v0, 0.5f);
    const float T = v.headway * (1.0f + 0.5f * w.rain + 0.8f * w.snow);
    const float x = v.speed / v0;
    float acc = v.accMax * (1.0f - x * x * x * x);
    if (gap < 1e8f) {
        const float dv = v.speed - vLead;
        const float sStar = kS0 + std::max(0.0f, v.speed * T + v.speed * dv / (2.0f * std::sqrt(v.accMax * v.decel)));
        const float r = sStar / std::max(gap, 0.1f);
        acc -= v.accMax * r * r;
    }
    v.planAcc = std::clamp(acc, -9.0f, v.accMax);
    v.maxAdvance = gap < 1e8f ? std::max(0.0f, gap - 0.3f) : 1e9f;
    v.blockedByObstacle = obst && gap < 15.0f && v.speed < 0.5f;
    // obstacle avoidance: change lanes around a static blocker
    if (obst && gap < 18.0f && v.speed < 2.5f && distToEnd > 25.0f && !L.connector && v.laneChangeTo == kNone) {
        const Road& rd = m_net->Roads()[L.road];
        const int n = static_cast<int>(rd.lanes[L.dir].size());
        for (int d : {1, -1}) {
            const int idx = L.index + d;
            if (idx < 0 || idx >= n) continue;
            const LaneId target = rd.lanes[L.dir][idx];
            if (!LaneFree(target, v.s, v.length + 2.0f, v.id)) continue;
            bool clear = true;
            for (uint32_t oid : m_laneObs[target]) {
                const Obstacle& o = m_obstacles[oid];
                if (o.active && o.s > v.s - 6.0f && o.s < v.s + 25.0f) clear = false;
            }
            if (clear) { v.laneChangeTo = target; break; }
        }
    }
}

void TrafficSim::Advance(Vehicle& v) {
    const auto& lanes = m_net->Lanes();
    const float dt = std::max(v.accDt, 1e-4f);
    v.accDt = 0.0f;
    // integrate (ballistic, clamped so cars never run into whatever limited them)
    const float a = v.planAcc;
    float v1 = std::max(0.0f, v.speed + a * dt);
    float ds = (a < 0.0f && v.speed + a * dt < 0.0f) ? v.speed * v.speed / (2.0f * -a) : 0.5f * (v.speed + v1) * dt;
    if (ds > v.maxAdvance) {
        ds = v.maxAdvance;
        v1 = std::min(v1, ds / dt);
    }
    v.accel = a;
    v.s += ds;
    v.speed = v1;
    if (v.speed < 0.2f) v.stoppedTime += dt; else v.stoppedTime = 0.0f;

    if (v.laneChangeTo != kNone && v.laneChangeTo != v.lane && LaneFree(v.laneChangeTo, v.s, v.length + 2.0f, v.id)) {
        v.lane = v.laneChangeTo;
        v.stoppedTime = 0.0f;
        ++m_stats.laneChanges;
        ChooseNext(v);
    }
    v.laneChangeTo = kNone;

    // lane transitions
    for (int guard = 0; guard < 4; ++guard) {
        const Lane& L = lanes[v.lane];
        if (v.s < L.length) break;
        if (L.connector) {
            const float carry = v.s - L.length;
            v.lane = L.outLane;
            v.s = carry;
            ++v.ri;
            ChooseNext(v);
        } else if (v.nextLane != kNone && v.claim == v.nextLane) {
            const float carry = v.s - L.length;
            v.lane = v.nextLane;
            v.s = carry;
            ChooseNext(v);
        } else {
            v.s = std::max(0.0f, L.length - 0.05f);
            v.speed = 0.0f;
            break;
        }
    }
    // release the intersection once the rear has cleared the connector
    if (v.claim != kNone && v.lane == lanes[v.claim].outLane && v.s >= v.length) ReleaseClaim(v);

    // arrival at a parking spot
    if (v.destSpot != kNone && v.lane != kNone) {
        const ParkingSpot& sp = m_net->Parking()[v.destSpot];
        if (v.lane == sp.lane && std::fabs(v.s - sp.s) < 1.0f && v.speed < 0.6f && v.ri + 1 >= v.route.size()) {
            Park(v);
            return;
        }
    }

    if (v.needReplan) {
        v.needReplan = false;
        const Lane& L = lanes[v.lane];
        if (!L.connector) {
            const bool loop = v.destSpot != kNone;
            if (PlanRoute(v, v.route.empty() ? RoadStep{L.road, L.dir} : v.route[std::min<size_t>(v.ri, v.route.size() - 1)], loop)) {
                ++m_stats.reroutes;
                ChooseNext(v);
            } else {
                ForcedRespawn(v);
                return;
            }
        }
    }

    // blocked-route recovery
    if (v.stoppedTime > 12.0f && v.blockedByObstacle) Recover(v, true);
    else if (v.stoppedTime > 90.0f) Recover(v, false);

    const Lane& L = lanes[v.lane];
    v.pos = L.PosAt(v.s);
    v.heading = L.DirAt(v.s);
}

void TrafficSim::Recover(Vehicle& v, bool obstacle) {
    const auto& lanes = m_net->Lanes();
    const Lane& L = lanes[v.lane];
    ++v.recoveries;
    v.stoppedTime = 0.0f;
    if (L.connector) return;
    m_roadBlockedUntil[L.road] = m_time + 90.0;
    RefreshPenalty();
    if (!obstacle && v.recoveries >= 2) { ForcedRespawn(v); return; }
    const Road& rd = m_net->Roads()[L.road];
    const int opp = 1 - L.dir;
    if (rd.Exists(opp)) {
        const int idx = std::min<int>(L.index, static_cast<int>(rd.lanes[opp].size()) - 1);
        const LaneId target = rd.lanes[opp][idx];
        const float s2 = lanes[target].length - v.s;
        if (LaneFree(target, s2, v.length + 2.0f, v.id)) {
            ReleaseClaim(v);
            v.lane = target;
            v.s = s2;
            v.speed = 0.0f;
            if (PlanRoute(v, {L.road, static_cast<uint8_t>(opp)}, false)) {
                ++m_stats.uturns;
                ++m_stats.reroutes;
                ChooseNext(v);
                return;
            }
        }
        return; // opposite lane busy: try again after another stoppedTime period
    }
    if (v.recoveries >= 2) ForcedRespawn(v);
}

void TrafficSim::ForcedRespawn(Vehicle& v) {
    ReleaseClaim(v);
    ++m_stats.forcedRespawns;
    if (v.lane != kNone && m_laneVeh[v.lane].size()) {
        auto& l = m_laneVeh[v.lane];
        l.erase(std::remove(l.begin(), l.end(), v.id), l.end());
    }
    v.lane = kNone;
    v.recoveries = 0;
    v.stoppedTime = 0.0f;
    if (!PlaceRandomly(v)) {
        // nowhere to go right now: park it invisibly at its destination spot or retry later
        v.state = Vehicle::State::Parked;
        v.lane = kNone;
        if (v.atSpot == kNone) {
            for (ParkingId p = 0; p < m_spotOwner.size(); ++p)
                if (m_spotOwner[p] == kNone) { m_spotOwner[p] = v.id; v.atSpot = p; break; }
        }
        if (v.atSpot != kNone) {
            v.pos = m_net->Parking()[v.atSpot].pos;
            v.dwell = 2.0f;
        }
    }
}

void TrafficSim::Update(float dt) {
    m_time += dt;
    ++m_tick;
    if (m_anyBlocked) RefreshPenalty();
    const auto t0 = Clock::now();
    if (m_tick % 15 == 1) UpdateLod();
    UpdateParked(dt);
    RebuildOccupancy();

    m_due.clear();
    int lodCount[3] = {0, 0, 0};
    int driving = 0, parked = 0, stopped = 0;
    for (Vehicle& v : m_veh) {
        if (v.state == Vehicle::State::External) continue;
        if (v.state == Vehicle::State::Parked) { ++parked; continue; }
        ++driving;
        if (v.speed < 0.2f) ++stopped;
        ++lodCount[std::min<int>(v.lod, 2)];
        v.accDt += dt;
        if ((m_tick + v.id) % kLodPeriod[std::min<int>(v.lod, 2)] == 0) m_due.push_back(v.id);
    }
    ArbitrateClaims(m_due);
    const auto t1 = Clock::now();
    m_sh->For(m_due.size(), [&](size_t i) { Plan(m_veh[m_due[i]]); });
    const auto t2 = Clock::now();
    for (uint32_t id : m_due)
        if (m_veh[id].state == Vehicle::State::Driving) Advance(m_veh[id]);
    const auto t3 = Clock::now();

    m_stats.driving = driving;
    m_stats.parked = parked;
    m_stats.stopped = stopped;
    for (int i = 0; i < 3; ++i) m_stats.lodCount[i] = lodCount[i];
    m_stats.updated = static_cast<int>(m_due.size());
    m_stats.claimUs = Us(t0, t1);
    m_stats.planUs = Us(t1, t2);
    m_stats.advanceUs = Us(t2, t3);
}

bool TrafficSim::TakeControl(uint32_t id) {
    if (id >= m_veh.size()) return false;
    Vehicle& v = m_veh[id];
    if (v.state == Vehicle::State::External || v.speed > 0.60f) return false;
    ReleaseClaim(v);
    if (v.atSpot != kNone) m_spotOwner[v.atSpot] = kNone;
    if (v.destSpot != kNone) m_spotOwner[v.destSpot] = kNone;
    v.atSpot = v.destSpot = kNone;
    v.nextLane = v.lane = kNone;
    v.state = Vehicle::State::External;
    v.boardingHold = false;
    v.route.clear();
    v.accDt = 0.0f;
    RebuildOccupancy();
    return PlaceControlled(id, v.pos, v.heading, v.speed);
}

bool TrafficSim::PlaceControlled(uint32_t id, Vec2 position, Vec2 heading, float speed) {
    if (id >= m_veh.size() || m_veh[id].state != Vehicle::State::External) return false;
    Vehicle& v = m_veh[id];
    v.pos = position;
    v.heading = heading;
    v.speed = speed;
    float s = 0.0f;
    const LaneId lane = m_net->NearestLane(position, 2.15f, &s);
    if (lane == kNone) {
        if (v.externalObstacle != kNone) RemoveObstacle(v.externalObstacle);
    } else if (v.externalObstacle == kNone) v.externalObstacle = AddObstacle(lane, s, v.length);
    else MoveObstacle(v.externalObstacle, lane, s, v.length);
    return true;
}

bool TrafficSim::ReturnControl(uint32_t id) {
    if (id >= m_veh.size()) return false;
    Vehicle& vehicle = m_veh[id];
    if (vehicle.state != Vehicle::State::External || vehicle.speed > 0.25f) return false;
    float s = 0.0f;
    const LaneId lane = m_net->NearestLane(vehicle.pos, 0.95f, &s);
    if (lane == kNone) return false;
    const Lane& roadLane = m_net->Lanes()[lane];
    const Vec2 tangent = roadLane.DirAt(s);
    if (roadLane.connector || tangent.x * vehicle.heading.x + tangent.y * vehicle.heading.y < 0.94f ||
        s < vehicle.length || s > roadLane.length - vehicle.length) return false;
    if (vehicle.externalObstacle != kNone) RemoveObstacle(vehicle.externalObstacle);
    if (!LaneFree(lane, s, vehicle.length, id)) {
        PlaceControlled(id, vehicle.pos, vehicle.heading, vehicle.speed);
        return false;
    }
    Vehicle next = vehicle;
    next.state = Vehicle::State::Driving;
    next.lane = lane;
    next.s = s;
    next.speed = next.accel = next.stoppedTime = next.waitTime = 0.0f;
    next.pos = roadLane.PosAt(s);
    next.heading = roadLane.DirAt(s);
    PickDestination(next);
    if (!PlanRoute(next, {roadLane.road, roadLane.dir}, false)) {
        if (next.destSpot != kNone) m_spotOwner[next.destSpot] = kNone;
        PlaceControlled(id, vehicle.pos, vehicle.heading, vehicle.speed);
        return false;
    }
    vehicle = std::move(next);
    ChooseNext(vehicle);
    RebuildOccupancy();
    return true;
}

uint32_t TrafficSim::AddObstacle(LaneId lane, float s, float length) {
    Obstacle o{static_cast<uint32_t>(m_obstacles.size()), lane, s, length, true};
    m_obstacles.push_back(o);
    m_laneObs[lane].push_back(o.id);
    return o.id;
}

void TrafficSim::RemoveObstacle(uint32_t id) {
    if (id >= m_obstacles.size()) return;
    if (!m_obstacles[id].active) return;
    m_obstacles[id].active = false;
    if (m_obstacles[id].lane == kNone) return;
    auto& l = m_laneObs[m_obstacles[id].lane];
    l.erase(std::remove(l.begin(), l.end(), id), l.end());
    m_obstacles[id].lane = kNone;
}

void TrafficSim::MoveObstacle(uint32_t id, LaneId lane, float s, float length) {
    if (id >= m_obstacles.size()) return;
    Obstacle& o = m_obstacles[id];
    if (!o.active) {
        o.active = true;
        o.lane = kNone;
    }
    if (o.lane != lane) {
        if (o.lane != kNone) {
            auto& l = m_laneObs[o.lane];
            l.erase(std::remove(l.begin(), l.end(), id), l.end());
        }
        m_laneObs[lane].push_back(id);
        o.lane = lane;
    }
    o.s = s;
    o.length = length;
}

uint64_t TrafficSim::StateHash() const {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](int64_t x) {
        h ^= static_cast<uint64_t>(x);
        h *= 1099511628211ull;
    };
    for (const Vehicle& v : m_veh) {
        mix(v.id);
        mix(static_cast<int64_t>(v.state));
        mix(v.lane);
        mix(static_cast<int64_t>(std::llround(v.s * 100.0f)));
        mix(static_cast<int64_t>(std::llround(v.speed * 100.0f)));
        mix(v.claim);
    }
    return h;
}

int TrafficSim::CountOverlaps() const {
    int n = 0;
    for (size_t i = 0; i < m_veh.size(); ++i) {
        if (m_veh[i].state != Vehicle::State::Driving) continue;
        for (size_t j = i + 1; j < m_veh.size(); ++j) {
            if (m_veh[j].state != Vehicle::State::Driving) continue;
            if (Len2(m_veh[i].pos - m_veh[j].pos) < 2.0f * 2.0f) ++n;
        }
    }
    return n;
}

} // namespace mage::city
