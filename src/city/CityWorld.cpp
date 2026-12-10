// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CityWorld.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace mage::city {

namespace {
constexpr float kPi = 3.14159265358979f;
float WrapAngle(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}
uint32_t HashId(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return static_cast<uint32_t>(x);
}

// Discrete sim jumps smaller than the teleport distance (a lane change moves the car one lane
// sideways in a single step) are absorbed into a visual offset that decays, so the rendered
// motion stays continuous.
void AbsorbJump(CityInterpComponent& ip, float speed, float dt, float decayRate) {
    ip.offsetPrev = ip.offsetCurr;
    ip.offsetCurr *= std::exp(-decayRate * dt);
    const glm::vec3 delta = ip.currPos - ip.prevPos;
    const float travel = speed * dt;
    const float dist = glm::length(delta);
    if (dist > travel * 1.5f + 0.4f && dist > 1e-4f) {
        const glm::vec3 expected = delta * (travel / dist);
        ip.offsetCurr -= (delta - expected);
    }
}
} // namespace

CityWorld::CityWorld(CitySim& sim, Registry& registry, const CityWorldConfig& cfg) : m_sim(sim), m_reg(registry), m_cfg(cfg) {}

void CityWorld::SetFocus(std::vector<Vec2> points) {
    m_focus = points;
    m_sim.SetFocus(std::move(points));
}

bool CityWorld::InRange(Vec2 p, float radius) const {
    if (m_focus.empty()) return true;
    const float r2 = radius * radius;
    for (const Vec2& f : m_focus)
        if (Len2(p - f) <= r2) return true;
    return false;
}

bool CityWorld::Night() const {
    const double h = std::fmod(m_sim.ClockHours(), 24.0);
    const bool dark = h >= m_cfg.headlightHour0 || h < m_cfg.headlightHour1;
    return dark || m_sim.GetWeather().rain > 0.5f;
}

bool CityWorld::WantVehicle(const Vehicle& v) const {
    if (v.state == Vehicle::State::External) return true;
    const Entity entity = EntityOf(MakePersistentId(AgentKind::Vehicle, v.id));
    if (const auto* vehicle = m_reg.TryGet<VehicleComponent>(entity))
        for (const auto& seat : vehicle->seats)
            if (m_reg.Valid(seat.occupant)) return true;
    return InRange(v.pos, entity != NullEntity ? m_cfg.despawnRadius : m_cfg.spawnRadius);
}

bool CityWorld::WantPed(const Pedestrian& p) const {
    if (p.state == Pedestrian::State::Inside) return false;
    return InRange(p.pos, m_entities.count(MakePersistentId(AgentKind::Pedestrian, p.id)) ? m_cfg.despawnRadius : m_cfg.spawnRadius);
}

Entity CityWorld::SpawnAgent(AgentKind kind, uint32_t simId) {
    const uint64_t pid = MakePersistentId(kind, simId);
    Entity e = m_reg.Create();
    CityAgentComponent& a = m_reg.Add<CityAgentComponent>(e);
    a.kind = kind;
    a.simId = simId;
    a.persistentId = pid;
    a.variant = HashId(pid);
    NameComponent& n = m_reg.Add<NameComponent>(e);
    n.name = (kind == AgentKind::Vehicle ? "CityVehicle_" : "CityPed_") + std::to_string(simId);
    m_reg.Add<TransformComponent>(e);
    CityInterpComponent& ip = m_reg.Add<CityInterpComponent>(e);
    Vec2 pos;
    Vec2 head;
    if (kind == AgentKind::Vehicle) {
        const Vehicle& v = m_sim.Traffic().Vehicles()[simId];
        pos = v.pos;
        head = v.heading;
        CityVehicleVisual& vis = m_reg.Add<CityVehicleVisual>(e);
        vis.speed = v.speed;
        vis.parked = v.state == Vehicle::State::Parked;
        AudioSourceComponent& au = m_reg.Add<AudioSourceComponent>(e);
        au.file = "mage://engine_loop";
        au.volume = 0.0f;
        au.pitch = 0.8f;
        au.minDistance = 4.0f;
        au.maxDistance = 55.0f;
        au.outdoor = true;
        au.playing = false;
    } else {
        const Pedestrian& p = m_sim.Peds().Pedestrians()[simId];
        pos = p.pos;
        head = p.heading;
        CityPedVisual& vis = m_reg.Add<CityPedVisual>(e);
        vis.umbrella = p.umbrella;
        vis.speed = p.speed;
    }
    ip.prevPos = ip.currPos = ToWorld(pos);
    ip.prevYaw = ip.currYaw = YawOf(head);
    TransformComponent& t = m_reg.Get<TransformComponent>(e);
    t.position = ip.currPos;
    t.rotation = glm::angleAxis(ip.currYaw, glm::vec3(0, 1, 0));
    m_entities[pid] = e;
    ++m_stats.spawned;
    if (m_spawn) m_spawn(m_reg, e, a);
    return e;
}

void CityWorld::Despawn(uint64_t pid) {
    auto it = m_entities.find(pid);
    if (it == m_entities.end()) return;
    const Entity e = it->second;
    if (m_reg.Valid(e)) {
        if (m_despawn) {
            if (const CityAgentComponent* a = m_reg.TryGet<CityAgentComponent>(e)) m_despawn(m_reg, e, *a);
        }
        m_reg.Destroy(e);
    }
    m_entities.erase(it);
    ++m_stats.despawned;
}

Entity CityWorld::EntityOf(uint64_t pid) const {
    auto it = m_entities.find(pid);
    return it == m_entities.end() ? NullEntity : it->second;
}

void CityWorld::UnloadEntities() {
    std::vector<uint64_t> ids;
    ids.reserve(m_entities.size());
    for (auto& kv : m_entities) ids.push_back(kv.first);
    for (uint64_t id : ids) Despawn(id);
    // a re-streamed agent starts with fresh visual history
    for (auto& h : m_vh) h.init = false;
    for (auto& h : m_ph) h.init = false;
}

void CityWorld::Stream() {
    const auto& vs = m_sim.Traffic().Vehicles();
    const auto& ps = m_sim.Peds().Pedestrians();
    if (m_vh.size() < vs.size()) m_vh.resize(vs.size());
    if (m_ph.size() < ps.size()) m_ph.resize(ps.size());
    for (const Vehicle& v : vs) {
        const uint64_t pid = MakePersistentId(AgentKind::Vehicle, v.id);
        const bool want = WantVehicle(v), have = m_entities.count(pid) != 0;
        if (want && !have) SpawnAgent(AgentKind::Vehicle, v.id);
        else if (!want && have) Despawn(pid);
    }
    for (const Pedestrian& p : ps) {
        const uint64_t pid = MakePersistentId(AgentKind::Pedestrian, p.id);
        const bool want = WantPed(p), have = m_entities.count(pid) != 0;
        if (want && !have) SpawnAgent(AgentKind::Pedestrian, p.id);
        else if (!want && have) Despawn(pid);
    }
    m_stats.vehicleEntities = 0;
    m_stats.pedEntities = 0;
    for (auto& kv : m_entities) (PersistentKind(kv.first) == AgentKind::Vehicle ? m_stats.vehicleEntities : m_stats.pedEntities)++;
}

void CityWorld::StreamNow() { Stream(); }

void CityWorld::UpdatePlayerBody() {
    TrafficSim& tr = m_sim.Traffic();
    std::vector<Vec2> actors;
    if (m_player.present) actors.push_back(m_player.pos);
    for (const auto& v : tr.Vehicles())
        if (v.state == Vehicle::State::External && (!m_player.vehicleAlreadyInTraffic ||
            glm::distance(v.pos, m_player.pos) > 0.5f)) actors.push_back(v.pos);
    m_sim.Peds().SetExternalActors(actors);
    if (!m_player.present) {
        if (m_playerObstacleActive) {
            tr.RemoveObstacle(m_playerObstacle);
            m_playerObstacleActive = false;
        }
        return;
    }
    float s = 0.0f;
    const RoadNetwork& net = m_sim.Network();
    const LaneId lane = net.NearestLane(m_player.pos, 1.7f + m_player.radius, &s);
    const bool onRoad = !m_player.vehicleAlreadyInTraffic && lane != kNone && !net.Lanes()[lane].connector;
    if (!onRoad) {
        if (m_playerObstacleActive) {
            tr.RemoveObstacle(m_playerObstacle);
            m_playerObstacleActive = false;
        }
        return;
    }
    if (m_playerObstacle == 0xFFFFFFFFu) m_playerObstacle = tr.AddObstacle(lane, s, m_player.length);
    else tr.MoveObstacle(m_playerObstacle, lane, s, m_player.length);
    m_playerObstacleActive = true;
}

void CityWorld::StepOnce() {
    UpdatePlayerBody();
    m_sim.Update(m_cfg.simStep);
    ++m_stats.steps;
    CaptureStep();
}

void CityWorld::CaptureStep() {
    const float dt = m_cfg.simStep;
    const RoadNetwork& net = m_sim.Network();
    const bool night = Night();
    const auto& vs = m_sim.Traffic().Vehicles();
    const auto& ps = m_sim.Peds().Pedestrians();
    if (m_vh.size() < vs.size()) m_vh.resize(vs.size());
    if (m_ph.size() < ps.size()) m_ph.resize(ps.size());

    for (auto& kv : m_entities) {
        const Entity e = kv.second;
        if (!m_reg.Valid(e)) continue;
        CityInterpComponent& ip = m_reg.Get<CityInterpComponent>(e);
        if (PersistentKind(kv.first) == AgentKind::Vehicle) {
            const Vehicle& v = vs[PersistentIndex(kv.first)];
            if (v.state == Vehicle::State::External) continue;
            VehicleHistory& h = m_vh[v.id];
            CityVehicleVisual& vis = m_reg.Get<CityVehicleVisual>(e);
            const glm::vec3 np = ToWorld(v.pos);
            const float ny = YawOf(v.heading);
            ip.prevPos = ip.currPos;
            ip.prevYaw = ip.currYaw;
            ip.currPos = np;
            ip.currYaw = ny;
            if (glm::distance(ip.prevPos, np) > m_cfg.teleportDistance) {
                ip.prevPos = np;
                ip.prevYaw = ny;
                ip.offsetPrev = ip.offsetCurr = glm::vec3(0.0f);
                ++m_stats.snaps;
            } else {
                AbsorbJump(ip, v.speed, dt, 2.5f);
            }
            if (!h.init) {
                h.heading = v.heading;
                h.init = true;
            }
            const float dyaw = WrapAngle(ny - YawOf(h.heading));
            h.heading = v.heading;
            vis.yawRate = dyaw / dt;
            vis.speed = v.speed;
            vis.parked = v.state == Vehicle::State::Parked;
            const float ref = std::max(v.speed, 0.5f);
            const float target = std::clamp(std::atan(vis.wheelBase * vis.yawRate / ref), -0.6f, 0.6f);
            vis.steerAngle += (target - vis.steerAngle) * std::min(1.0f, dt * 10.0f); // steering rack lag
            vis.wheelAngle = std::fmod(vis.wheelAngle + v.speed * dt / vis.wheelRadius, 2.0f * kPi);
            vis.brakeLights = !vis.parked && (v.accel < -0.8f || v.speed < 0.3f);
            vis.headlights = night && !vis.parked;
            vis.indicatorLeft = vis.indicatorRight = false;
            if (!vis.parked && v.nextLane != kNone && v.lane != kNone) {
                const Lane& cur = net.Lanes()[v.lane];
                const Lane& nxt = net.Lanes()[v.nextLane];
                const float remaining = cur.length - v.s;
                if (nxt.connector && remaining < 30.0f) {
                    vis.indicatorLeft = nxt.turn == Turn::Left || nxt.turn == Turn::UTurn;
                    vis.indicatorRight = nxt.turn == Turn::Right;
                }
            }
            // honk when held up by the player
            if (v.blockedByObstacle && v.stoppedTime > m_cfg.hornAfterBlockedSeconds && m_player.present) {
                h.blocked += dt;
                if (!h.hornSent && Len2(v.pos - m_player.pos) < 14.0f * 14.0f) {
                    m_events.push_back({CityAudioEventKind::Horn, kv.first, np});
                    h.hornSent = true;
                    ++m_stats.horns;
                }
            } else {
                h.blocked = 0.0f;
                if (v.speed > 1.0f) h.hornSent = false;
            }
            if (AudioSourceComponent* au = m_reg.TryGet<AudioSourceComponent>(e)) {
                const bool run = !vis.parked;
                au->playing = run;
                au->volume = run ? 0.25f + std::min(v.speed, 14.0f) * 0.03f : 0.0f;
                au->pitch = 0.75f + std::min(v.speed, 20.0f) * 0.045f;
            }
        } else {
            const Pedestrian& p = ps[PersistentIndex(kv.first)];
            PedHistory& h = m_ph[p.id];
            CityPedVisual& vis = m_reg.Get<CityPedVisual>(e);
            const glm::vec3 np = ToWorld(p.pos);
            const float ny = YawOf(p.heading);
            ip.prevPos = ip.currPos;
            ip.prevYaw = ip.currYaw;
            ip.currPos = np;
            ip.currYaw = ny;
            if (glm::distance(ip.prevPos, np) > m_cfg.teleportDistance) {
                ip.prevPos = np;
                ip.prevYaw = ny;
                ip.offsetPrev = ip.offsetCurr = glm::vec3(0.0f);
                ++m_stats.snaps;
            } else {
                AbsorbJump(ip, p.speed, dt, 4.0f);
            }
            vis.speed = p.speed;
            vis.umbrella = p.umbrella;
            if (p.state == Pedestrian::State::WaitCross) vis.anim = PedAnim::WaitCross;
            else if (p.state == Pedestrian::State::Crossing) vis.anim = PedAnim::Cross;
            else if (p.speed < 0.1f) vis.anim = PedAnim::Idle;
            else if (p.speed > 2.2f) vis.anim = PedAnim::Run;
            else vis.anim = p.umbrella ? PedAnim::Umbrella : PedAnim::Walk;
            vis.animSpeed = vis.anim == PedAnim::Idle || vis.anim == PedAnim::WaitCross ? 1.0f : std::clamp(p.speed / 1.4f, 0.3f, 2.5f);
            const float before = vis.stridePhase;
            if (p.speed > 0.1f) vis.stridePhase = std::fmod(vis.stridePhase + p.speed * dt / 1.5f, 1.0f);
            h.pos = p.pos;
            h.init = true;
            const bool step = std::floor(vis.stridePhase * 2.0f) != std::floor(before * 2.0f) || (vis.stridePhase < before);
            if (step && p.speed > 0.1f && (m_focus.empty() || InRange(p.pos, 25.0f))) m_events.push_back({CityAudioEventKind::Footstep, kv.first, np});
        }
    }
}

void CityWorld::ApplyInterpolation(float alpha) {
    m_alpha = alpha;
    m_reg.Each<CityInterpComponent, TransformComponent>([&](Entity entity, CityInterpComponent& ip, TransformComponent& t) {
        const auto* agent = m_reg.TryGet<CityAgentComponent>(entity);
        if (agent && agent->kind == AgentKind::Vehicle &&
            m_sim.Traffic().Vehicles()[agent->simId].state == Vehicle::State::External) return;
        t.position = glm::mix(ip.prevPos, ip.currPos, alpha) + glm::mix(ip.offsetPrev, ip.offsetCurr, alpha);
        const float d = WrapAngle(ip.currYaw - ip.prevYaw);
        t.rotation = glm::angleAxis(ip.prevYaw + d * alpha, glm::vec3(0, 1, 0));
    });
}

void CityWorld::Update(float dt) {
    const auto t0 = std::chrono::steady_clock::now();
    m_acc += dt;
    int steps = 0;
    while (m_acc >= m_cfg.simStep && steps < m_cfg.maxStepsPerSync) {
        Stream(); // entities for agents that come into range exist before they are captured
        StepOnce();
        m_acc -= m_cfg.simStep;
        ++steps;
    }
    if (steps == m_cfg.maxStepsPerSync) m_acc = std::fmod(m_acc, m_cfg.simStep);
    Stream();
    ApplyInterpolation(m_acc / m_cfg.simStep);
    m_stats.syncUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
}

std::vector<CityAudioEvent> CityWorld::TakeAudioEvents() {
    std::vector<CityAudioEvent> out;
    out.swap(m_events);
    return out;
}

CityWorld::SaveData CityWorld::Capture(uint64_t seed, int vehicles, int peds) const {
    SaveData s;
    s.seed = seed;
    s.vehicles = vehicles;
    s.peds = peds;
    s.steps = m_stats.steps;
    s.clockHours = m_sim.ClockHours();
    s.rain = m_sim.GetWeather().rain;
    s.snow = m_sim.GetWeather().snow;
    s.stateHash = m_sim.StateHash();
    for (auto& kv : m_entities) s.loadedIds.push_back(kv.first);
    std::sort(s.loadedIds.begin(), s.loadedIds.end());
    return s;
}

} // namespace mage::city
