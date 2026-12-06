// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/PedestrianSim.h"

#include <algorithm>
#include <chrono>

namespace mage::city {

namespace {
constexpr int kLodPeriod[3] = {1, 4, 16};
constexpr float kWalkSpeedCross = 1.4f;
using Clock = std::chrono::steady_clock;
double Us(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); }
double HourOfDay(double abs) { double h = std::fmod(abs, 24.0); return h < 0 ? h + 24.0 : h; }
} // namespace

void PedestrianSim::Init(CityShared& shared, const TrafficSim* traffic, uint64_t seed) {
    m_sh = &shared;
    m_net = shared.net;
    m_traffic = traffic;
    m_rng = Rng(seed ^ 0xABCDEFull);
    m_ped.clear();
    m_tick = 0;
    m_stats = {};
    m_grid.Init(m_net->BoundsMin() - Vec2(80.0f), m_net->BoundsMax() + Vec2(80.0f), 4.0f);
    for (auto& v : m_poisByKind) v.clear();
    m_shelters.clear();
    const auto& pois = m_net->Pois();
    for (PoiId i = 0; i < pois.size(); ++i) {
        m_poisByKind[static_cast<int>(pois[i].kind)].push_back(i);
        if (pois[i].shelter) m_shelters.push_back(i);
    }
}

Pedestrian PedestrianSim::MakePed() {
    Pedestrian p;
    p.id = static_cast<uint32_t>(m_ped.size());
    p.speedPref = m_rng.Range(1.15f, 1.6f);
    p.umbrella = m_rng.Float() < 0.5f;
    p.wake = m_rng.Range(5.5f, 8.0f);
    p.workStart = p.wake + m_rng.Range(1.0f, 2.0f);
    p.workEnd = p.workStart + m_rng.Range(7.0f, 9.0f);
    p.sleep = m_rng.Range(22.0f, 24.0f);
    p.lateral = m_rng.Range(-0.6f, 0.6f);
    const auto& kinds = m_poisByKind;
    auto pick = [&](PoiKind k) -> PoiId {
        const auto& l = kinds[static_cast<int>(k)];
        return l.empty() ? kNone : l[m_rng.Index(static_cast<uint32_t>(l.size()))];
    };
    p.home = pick(PoiKind::Home);
    p.work = pick(PoiKind::Work);
    if (p.home == kNone && !m_net->Pois().empty()) p.home = m_rng.Index(static_cast<uint32_t>(m_net->Pois().size()));
    return p;
}

PoiId PedestrianSim::PickGoal(const Pedestrian& p, double hour) {
    const auto& pois = m_net->Pois();
    if (pois.empty()) return kNone;
    const float h = static_cast<float>(HourOfDay(hour));
    auto leisure = [&]() -> PoiId {
        std::vector<PoiId> pool;
        for (PoiKind k : {PoiKind::Shop, PoiKind::Park, PoiKind::Transit})
            pool.insert(pool.end(), m_poisByKind[static_cast<int>(k)].begin(), m_poisByKind[static_cast<int>(k)].end());
        if (pool.empty()) return m_rng.Index(static_cast<uint32_t>(pois.size()));
        return pool[m_rng.Index(static_cast<uint32_t>(pool.size()))];
    };
    if (h < p.wake || h >= p.sleep || h >= p.sleep - 1.0f) return p.home;
    if (p.work != kNone && h >= p.workStart && h < p.workEnd) {
        if (h >= 12.0f && h < 13.5f) return leisure(); // lunch
        return p.work;
    }
    return leisure();
}

double PedestrianSim::DwellFor(const Pedestrian& p, PoiId poi, double hour) {
    const float h = static_cast<float>(HourOfDay(hour));
    if (poi != kNone && poi == p.home) {
        if (h >= p.sleep - 1.0f) return (24.0 - h) + p.wake; // until the next morning
        if (h < p.wake) return p.wake - h;
        return m_rng.Range(0.3f, 1.2f);
    }
    if (poi != kNone && poi == p.work) {
        const float until = h < 12.0f ? 12.0f : p.workEnd;
        return std::max(0.25f, until - h);
    }
    return m_rng.Range(0.15f, 0.7f);
}

float PedestrianSim::WeatherSpeed(const Pedestrian& p) const {
    const Weather& w = m_sh->weather;
    float f = 1.0f;
    if (w.rain > 0.2f) f *= p.umbrella ? 0.95f : 1.2f;
    if (w.snow > 0.2f) f *= 0.8f;
    return f;
}

int PedestrianSim::Populate(int n) {
    const auto& edges = m_net->PedEdges();
    int created = 0;
    std::vector<uint32_t> walkable;
    for (uint32_t e = 0; e < edges.size(); ++e)
        if (edges[e].crossing == kNone && edges[e].length > 3.0f) walkable.push_back(e);
    for (int i = 0; i < n; ++i) {
        Pedestrian p = MakePed();
        p.lod = 0;
        const bool outside = !walkable.empty() && m_rng.Float() < 0.8f;
        bool placed = false;
        if (outside) {
            const uint32_t e = walkable[m_rng.Index(static_cast<uint32_t>(walkable.size()))];
            const PedEdge& ed = edges[e];
            const PoiId g = PickGoal(p, m_sh->clockHours);
            PedVertexId goalV = g != kNone ? m_net->Pois()[g].vertex : m_rng.Index(static_cast<uint32_t>(m_net->PedVertices().size()));
            std::vector<PedVertexId> rest;
            if (m_net->FindPedPath(ed.b, goalV, rest)) {
                p.path.clear();
                p.path.push_back(ed.a);
                p.path.insert(p.path.end(), rest.begin(), rest.end());
                p.pi = 1;
                p.edge = e;
                p.t = m_rng.Range(0.0f, ed.length);
                p.goalPoi = g;
                p.goalVertex = goalV;
                p.state = Pedestrian::State::Walking;
                p.standVertex = ed.a;
                placed = true;
            }
        }
        if (!placed) {
            p.state = Pedestrian::State::Inside;
            p.atPoi = p.home;
            p.standVertex = p.home != kNone ? m_net->Pois()[p.home].vertex : (m_net->PedVertices().empty() ? kNone : m_rng.Index(static_cast<uint32_t>(m_net->PedVertices().size())));
            p.dwellUntil = m_sh->clockHours + m_rng.Range(0.0f, 0.5f);
            if (p.standVertex != kNone) p.pos = m_net->PedVertices()[p.standVertex];
        } else {
            const PedEdge& ed = edges[p.edge];
            const Vec2 a = m_net->PedVertices()[p.path[0]], b = m_net->PedVertices()[p.path[1]];
            p.heading = SafeNormalize(b - a);
            p.pos = a + p.heading * p.t;
            (void)ed;
        }
        m_ped.push_back(std::move(p));
        ++created;
    }
    return created;
}

uint32_t PedestrianSim::SpawnWalker(PedVertexId from, PedVertexId to) {
    Pedestrian p = MakePed();
    std::vector<PedVertexId> path;
    if (!m_net->FindPedPath(from, to, path) || path.size() < 2) return kNone;
    p.path = path;
    p.pi = 1;
    p.goalVertex = to;
    p.standVertex = from;
    p.state = Pedestrian::State::Walking;
    p.pos = m_net->PedVertices()[from];
    p.dwellUntil = 1e18; // stay put after arriving (tests)
    m_ped.push_back(p);
    Pedestrian& r = m_ped.back();
    EnterEdge(r);
    return r.id;
}

void PedestrianSim::EnterEdge(Pedestrian& p) {
    const PedVertexId u = p.path[p.pi - 1], v = p.path[p.pi];
    p.edge = kNone;
    float best = 1e30f;
    for (uint32_t e : m_net->PedAdjacency()[u]) {
        const PedEdge& ed = m_net->PedEdges()[e];
        if ((ed.a == u && ed.b == v) || (ed.b == u && ed.a == v))
            if (ed.length < best) { best = ed.length; p.edge = e; }
    }
    p.t = 0.0f;
    if (p.edge == kNone) { p.state = Pedestrian::State::Inside; p.dwellUntil = m_sh->clockHours + 0.05; return; } // cannot happen for paths from A*
    const PedEdge& ed = m_net->PedEdges()[p.edge];
    if (ed.crossing != kNone) {
        p.state = Pedestrian::State::WaitCross;
        p.crossing = ed.crossing;
        p.waitTime = 0.0f;
        ++m_sh->crossings[ed.crossing].pedsWaiting;
    } else {
        p.state = Pedestrian::State::Walking;
    }
    p.heading = SafeNormalize(m_net->PedVertices()[v] - m_net->PedVertices()[u]);
}

void PedestrianSim::Arrive(Pedestrian& p) {
    ++m_stats.arrivals;
    p.state = Pedestrian::State::Inside;
    p.standVertex = p.path.back();
    p.pos = m_net->PedVertices()[p.standVertex];
    p.speed = 0.0f;
    p.edge = kNone;
    p.atPoi = p.goalPoi;
    if (p.sheltering) return; // waits for the rain to stop
    p.dwellUntil = m_sh->clockHours + DwellFor(p, p.atPoi, m_sh->clockHours);
}

void PedestrianSim::LeavePoi(Pedestrian& p) {
    p.state = Pedestrian::State::NeedPath;
    p.path.assign(1, p.standVertex);
}

void PedestrianSim::StartShelter(Pedestrian& p) {
    // nearest shelter to the pedestrian, if it is meaningfully closer than the destination
    float best = 90.0f * 90.0f;
    PoiId pick = kNone;
    for (PoiId s : m_shelters) {
        if (s == p.goalPoi) continue;
        const float d = Len2(m_net->Pois()[s].pos - p.pos);
        if (d < best) { best = d; pick = s; }
    }
    if (pick == kNone) return;
    const float toGoal = p.goalVertex != kNone ? Len2(m_net->PedVertices()[p.goalVertex] - p.pos) : 1e30f;
    if (toGoal < best) return;
    std::vector<PedVertexId> rest;
    if (!m_net->FindPedPath(p.path[p.pi], m_net->Pois()[pick].vertex, rest)) return;
    std::vector<PedVertexId> np{p.path[p.pi - 1]};
    np.insert(np.end(), rest.begin(), rest.end());
    p.path = np;
    p.pi = 1;
    p.savedGoal = p.goalPoi;
    p.goalPoi = pick;
    p.goalVertex = m_net->Pois()[pick].vertex;
    p.sheltering = true;
    ++m_stats.shelterTrips;
}

void PedestrianSim::ResumeFromShelter(Pedestrian& p) {
    p.sheltering = false;
    const PoiId resume = p.savedGoal;
    p.savedGoal = kNone;
    if (resume == kNone) return;
    std::vector<PedVertexId> rest;
    if (!m_net->FindPedPath(p.path[p.pi], m_net->Pois()[resume].vertex, rest)) return;
    std::vector<PedVertexId> np{p.path[p.pi - 1]};
    np.insert(np.end(), rest.begin(), rest.end());
    p.path = np;
    p.pi = 1;
    p.goalPoi = resume;
    p.goalVertex = m_net->Pois()[resume].vertex;
}

bool PedestrianSim::CrossingClear(const Pedestrian&, const Crossing& c) const {
    const CrossingRuntime& rt = m_sh->crossings[c.id];
    if (rt.vehClaims > 0) return false;
    const float crossTime = c.span / kWalkSpeedCross;
    if (c.end != 2) {
        if (c.signalPhase >= 0) {
            if (m_sh->signals->State(c.node, c.signalPhase) != SignalState::Red) return false;
            return m_sh->signals->TimeToGreen(c.node, c.signalPhase) >= crossTime + 2.0f;
        }
        return true;
    }
    const auto& lanes = m_net->Lanes();
    for (LaneId lid : c.lanes) {
        const Lane& L = lanes[lid];
        const Lane::Zone* zone = nullptr;
        for (const auto& z : L.zones)
            if (z.crossing == c.id) zone = &z;
        if (!zone) continue;
        for (uint32_t vid : m_traffic->LaneVehicles(lid)) {
            const Vehicle& v = m_traffic->Vehicles()[vid];
            const float front = v.s + v.length * 0.5f, rear = v.s - v.length * 0.5f;
            if (rear < zone->s1 + 1.5f && front > zone->s0 - 0.5f) return false;
            if (front <= zone->s0 - 0.5f) {
                const float d = zone->s0 - front;
                if (v.speed > 0.8f && d < v.speed * 3.0f + 4.0f) return false;
            }
        }
    }
    return true;
}

// Neighbour avoidance: returns the lateral offset to steer towards; may reduce 'speed' (walkers only).
float PedestrianSim::Steer(const Pedestrian& p, float& speed, float limit, bool slow) const {
    float lat = p.lateral;
    if (p.lod < 2) {
        static thread_local std::vector<uint32_t> near;
        near.clear();
        m_grid.QueryRadius(p.pos, 2.5f, near);
        const Vec2 dir = p.heading, perp = RightOf(dir);
        for (uint32_t qid : near) {
            if (qid == p.id) continue;
            const Pedestrian& q = m_ped[qid];
            const Vec2 rel = q.pos - p.pos;
            const float d2 = Len2(rel);
            if (d2 > 2.5f * 2.5f) continue;
            const float ahead = glm::dot(rel, dir), side = glm::dot(rel, perp);
            if (ahead < -0.3f) continue;
            // the pedestrian "behind" yields speed; ties are broken by id so two never both stop
            const bool theyAreAhead = ahead > 0.1f || (ahead > -0.1f && q.id < p.id);
            if (slow && theyAreAhead && std::fabs(side) < 0.7f && d2 < 1.6f * 1.6f) speed = std::min(speed, std::max(0.2f, (std::sqrt(d2) - 0.6f) * 1.5f));
            if (std::fabs(side) < 1.0f && ahead < 2.5f) {
                const bool oncoming = glm::dot(q.heading, dir) < -0.3f;
                const bool right = oncoming ? true : (std::fabs(side) > 0.05f ? side < 0.0f : p.id > q.id); // oncoming: keep right
                lat += right ? 0.45f : -0.45f;
            }
        }
    }
    for (const Vec2& e : m_external) {
        const Vec2 rel = e - p.pos;
        const float d2 = Len2(rel);
        if (d2 > 2.5f * 2.5f) continue;
        const float ahead = glm::dot(rel, p.heading), side = glm::dot(rel, RightOf(p.heading));
        if (ahead < -0.3f) continue;
        if (slow && std::fabs(side) < 0.8f && d2 < 1.8f * 1.8f) speed = std::min(speed, std::max(0.2f, (std::sqrt(d2) - 0.7f) * 1.5f));
        if (std::fabs(side) < 1.2f) lat += side > 0.0f ? -0.5f : 0.5f;
    }
    return std::clamp(lat, -limit, limit);
}

void PedestrianSim::Plan(Pedestrian& p) const {
    switch (p.state) {
    case Pedestrian::State::NeedPath: {
        std::vector<PedVertexId> path;
        if (p.goalVertex != kNone && m_net->FindPedPath(p.path.empty() ? p.standVertex : p.path[0], p.goalVertex, path)) p.path = std::move(path);
        else p.path.clear();
        return;
    }
    case Pedestrian::State::WaitCross:
        p.canCross = CrossingClear(p, m_net->Crossings()[p.crossing]);
        p.wantSpeed = 0.0f;
        return;
    case Pedestrian::State::Crossing: {
        const Crossing& c = m_net->Crossings()[p.crossing];
        bool hurry = false;
        const auto& lanes = m_net->Lanes();
        auto check = [&](LaneId lid) {
            for (uint32_t vid : m_traffic->LaneVehicles(lid)) {
                const Vehicle& v = m_traffic->Vehicles()[vid];
                const Vec2 rel = p.pos - v.pos;
                if (v.speed > 2.0f && Len2(rel) < 20.0f * 20.0f && glm::dot(v.heading, rel) > 0.0f) hurry = true;
            }
        };
        if (c.end == 2) {
            for (LaneId l : c.lanes) check(l);
        } else {
            for (int d = 0; d < 2; ++d)
                for (LaneId l : m_net->Roads()[c.road].lanes[d])
                    if (lanes[l].toNode == c.node) check(l);
        }
        p.hurry = hurry;
        p.wantSpeed = p.speedPref * (hurry ? 1.35f : 1.0f);
        p.wantLat = Steer(p, p.wantSpeed, 1.2f, false);
        return;
    }
    case Pedestrian::State::Walking: {
        float want = p.speedPref * WeatherSpeed(p);
        const PedEdge& ed = m_net->PedEdges()[p.edge];
        const float limit = ed.road != kNone ? std::max(0.0f, m_net->Roads()[ed.road].d.sidewalk * 0.5f - 0.35f) : 0.9f;
        p.wantLat = Steer(p, want, limit, true);
        p.wantSpeed = want;
        return;
    }
    default:
        return;
    }
}

void PedestrianSim::CheckCollisions(const Pedestrian& p) {
    const Crossing& c = m_net->Crossings()[p.crossing];
    const auto& lanes = m_net->Lanes();
    auto test = [&](LaneId lid) {
        for (uint32_t vid : m_traffic->LaneVehicles(lid)) {
            const Vehicle& v = m_traffic->Vehicles()[vid];
            const Vec2 d = p.pos - v.pos;
            if (std::fabs(glm::dot(d, v.heading)) < v.length * 0.5f + 0.3f && std::fabs(glm::dot(d, RightOf(v.heading))) < 1.1f) ++m_stats.vehicleCollisions;
        }
    };
    if (c.end == 2) {
        for (LaneId l : c.lanes) test(l);
    } else {
        for (int d = 0; d < 2; ++d)
            for (LaneId l : m_net->Roads()[c.road].lanes[d])
                if (lanes[l].toNode == c.node) test(l);
        for (LaneId k : m_net->Nodes()[c.node].connectors)
            for (CrossingId cc : lanes[k].crossings)
                if (cc == c.id) test(k);
    }
}

void PedestrianSim::Advance(Pedestrian& p, float dt) {
    const auto& edges = m_net->PedEdges();
    switch (p.state) {
    case Pedestrian::State::NeedPath: {
        if (p.path.size() < 2) {
            if (p.goalVertex != kNone && p.path.empty()) ++m_stats.pathFailures;
            p.path.assign(1, p.standVertex);
            p.goalPoi = p.atPoi;
            p.state = Pedestrian::State::Inside;
            p.dwellUntil = m_sh->clockHours + 0.1;
            return;
        }
        p.pi = 1;
        p.sheltering = p.sheltering && p.goalPoi != kNone;
        EnterEdge(p);
        p.atPoi = kNone;
        break;
    }
    case Pedestrian::State::WaitCross: {
        CrossingRuntime& rt = m_sh->crossings[p.crossing];
        p.waitTime += dt;
        rt.pedPatience = std::max(rt.pedPatience, p.waitTime);
        if (p.canCross && rt.vehClaims == 0) {
            --rt.pedsWaiting;
            ++rt.pedsOn;
            p.state = Pedestrian::State::Crossing;
            p.t = 0.0f;
        }
        break;
    }
    case Pedestrian::State::Walking:
    case Pedestrian::State::Crossing: {
        const PedEdge& ed = edges[p.edge];
        p.speed = p.wantSpeed;
        p.t += p.speed * dt;
        p.lateral += std::clamp(p.wantLat - p.lateral, -0.8f * dt, 0.8f * dt);
        if (p.state == Pedestrian::State::Crossing && p.hurry) ++m_stats.hurried;
        if (p.t >= ed.length) {
            if (p.state == Pedestrian::State::Crossing) {
                --m_sh->crossings[p.crossing].pedsOn;
                ++m_stats.crossingsDone;
                p.crossing = kNone;
            }
            const float over = p.t - ed.length;
            ++p.pi;
            if (p.pi >= p.path.size()) {
                Arrive(p);
                return;
            }
            EnterEdge(p);
            p.t = over;
        }
        break;
    }
    case Pedestrian::State::Inside:
        return;
    }
    // position from the edge
    if (p.state == Pedestrian::State::Walking || p.state == Pedestrian::State::Crossing || p.state == Pedestrian::State::WaitCross) {
        const PedVertexId u = p.path[p.pi - 1], v = p.path[p.pi];
        const Vec2 a = m_net->PedVertices()[u], b = m_net->PedVertices()[v];
        const float len = std::max(edges[p.edge].length, 1e-3f);
        const Vec2 dir = (b - a) / len;
        p.heading = dir;
        const float lat = p.state == Pedestrian::State::WaitCross ? 0.0f : p.lateral;
        p.pos = a + dir * std::min(p.t, len) + RightOf(dir) * lat;
        if (p.state == Pedestrian::State::WaitCross) // spread out the crowd waiting at a kerb
        {
            const float u = std::fmod(static_cast<float>(p.id) * 0.6180339f, 1.0f), w = std::fmod(static_cast<float>(p.id) * 0.7548777f, 1.0f);
            p.pos += RightOf(dir) * ((u * 2.0f - 1.0f) * 1.2f) - dir * (w * 1.2f);
        }
        if (p.state == Pedestrian::State::Crossing) CheckCollisions(p);
    }
}

void PedestrianSim::Update(float dt) {
    ++m_tick;
    const auto t0 = Clock::now();
    const double clock = m_sh->clockHours;
    const Weather& w = m_sh->weather;
    if (m_tick % 15 == 1)
        for (Pedestrian& p : m_ped) p.lod = p.state == Pedestrian::State::Inside ? 0 : static_cast<uint8_t>(m_sh->LodFor(p.pos));

    // routines (serial: they use the RNG and mutate the schedule)
    for (Pedestrian& p : m_ped) {
        if (p.state != Pedestrian::State::Inside) continue;
        if (p.sheltering) {
            if (w.rain >= 0.2f) continue;
            p.sheltering = false;
            const PoiId resume = p.savedGoal;
            p.savedGoal = kNone;
            if (resume != kNone) {
                p.goalPoi = resume;
                p.goalVertex = m_net->Pois()[resume].vertex;
                LeavePoi(p);
                continue;
            }
        } else if (clock < p.dwellUntil) {
            continue;
        }
        if (w.rain > 0.6f && !p.umbrella) { p.dwellUntil = clock + 0.25; continue; } // wait out heavy rain
        const PoiId g = PickGoal(p, clock);
        if (m_net->Pois().empty()) {
            if (m_net->PedVertices().empty()) continue;
            p.goalPoi = kNone;
            p.goalVertex = m_rng.Index(static_cast<uint32_t>(m_net->PedVertices().size()));
        } else if (g == kNone || g == p.atPoi) {
            p.dwellUntil = clock + DwellFor(p, p.atPoi, clock);
            continue;
        } else {
            p.goalPoi = g;
            p.goalVertex = m_net->Pois()[g].vertex;
        }
        LeavePoi(p);
    }
    // rain stopped on the way to a shelter: carry on to the original destination
    if (w.rain < 0.2f) {
        for (Pedestrian& p : m_ped)
            if (p.sheltering && p.state == Pedestrian::State::Walking) ResumeFromShelter(p);
    }
    // rain: walkers without an umbrella look for shelter
    if (w.rain > 0.5f && !m_shelters.empty()) {
        for (Pedestrian& p : m_ped)
            if (p.state == Pedestrian::State::Walking && !p.umbrella && !p.sheltering) StartShelter(p);
    }

    m_grid.Clear();
    m_due.clear();
    PedStats s = m_stats;
    s.inside = s.walking = s.waiting = s.crossing = s.sheltering = 0;
    s.lodCount[0] = s.lodCount[1] = s.lodCount[2] = 0;
    for (Pedestrian& p : m_ped) {
        if (p.state == Pedestrian::State::Inside) { ++s.inside; if (p.sheltering) ++s.sheltering; continue; }
        m_grid.InsertPoint(p.id, p.pos);
        p.accDt += dt;
        const bool full = p.state == Pedestrian::State::WaitCross || p.state == Pedestrian::State::Crossing || p.state == Pedestrian::State::NeedPath;
        if (p.state == Pedestrian::State::Walking) ++s.walking;
        else if (p.state == Pedestrian::State::WaitCross) ++s.waiting;
        else if (p.state == Pedestrian::State::Crossing) ++s.crossing;
        if (p.sheltering) ++s.sheltering;
        ++s.lodCount[std::min<int>(p.lod, 2)];
        if (full || (m_tick + p.id) % kLodPeriod[std::min<int>(p.lod, 2)] == 0) m_due.push_back(p.id);
    }
    const auto t1 = Clock::now();
    // stage 1: read-only decisions (path search, steering, crossing safety)
    m_sh->For(m_due.size(), [&](size_t i) { Plan(m_ped[m_due[i]]); });
    const auto t2 = Clock::now();
    // stage 2: serial integration and transitions
    for (CrossingRuntime& rt : m_sh->crossings) rt.pedPatience = 0.0f;
    m_stats = s;
    for (uint32_t id : m_due) {
        Pedestrian& p = m_ped[id];
        const float pdt = p.accDt;
        p.accDt = 0.0f;
        Advance(p, pdt);
    }
    // patience of peds that were not due this tick keeps counting through waitTime (they are always due)
    m_stats.updated = static_cast<int>(m_due.size());
    m_stats.planUs = Us(t0, t2);
    m_stats.advanceUs = Us(t2, Clock::now());
}

uint64_t PedestrianSim::StateHash() const {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](int64_t x) {
        h ^= static_cast<uint64_t>(x);
        h *= 1099511628211ull;
    };
    for (const Pedestrian& p : m_ped) {
        mix(p.id);
        mix(static_cast<int64_t>(p.state));
        mix(static_cast<int64_t>(std::llround(p.pos.x * 100.0f)));
        mix(static_cast<int64_t>(std::llround(p.pos.y * 100.0f)));
        mix(p.edge);
    }
    return h;
}

float PedestrianSim::MinSeparation() const {
    float best = 1e30f;
    for (size_t i = 0; i < m_ped.size(); ++i) {
        if (m_ped[i].state == Pedestrian::State::Inside) continue;
        for (size_t j = i + 1; j < m_ped.size(); ++j) {
            if (m_ped[j].state == Pedestrian::State::Inside) continue;
            best = std::min(best, glm::distance(m_ped[i].pos, m_ped[j].pos));
        }
    }
    return best;
}

} // namespace mage::city
