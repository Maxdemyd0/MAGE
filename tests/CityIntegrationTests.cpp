// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Integration tests: city simulation <-> ECS world (sync, streaming, lifecycle, interpolation,
// visual state, player interaction, determinism, save/load). Headless, no renderer.
#include "CityTestUtil.h"
#include "city/CityDebugView.h"
#include "city/CityGeometry.h"
#include "city/CityWorld.h"

#include <cstdio>
#include <memory>
#include <set>

using namespace mage;
using namespace mage::city;
using namespace mage::city::testutil;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_MSG(cond, ...) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s : ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {
struct Rig {
    CitySim sim;
    Registry reg;
    std::unique_ptr<CityWorld> world;
    Rig(const GridParams& g, const char* name, uint64_t seed, int veh, int peds, double hour = 12.0, float timeScale = 60.0f, CityWorldConfig wc = {}) {
        const std::string path = WriteGridFile(g, name);
        CitySimConfig cfg;
        cfg.seed = seed;
        cfg.startHour = hour;
        cfg.timeScale = timeScale;
        std::string err;
        if (!sim.LoadFile(path, cfg, &err)) {
            std::printf("load failed: %s\n", err.c_str());
            std::exit(2);
        }
        sim.Populate(veh, peds);
        world = std::make_unique<CityWorld>(sim, reg, wc);
    }
    void Run(float seconds, float frame = 1.0f / 60.0f) {
        const int n = static_cast<int>(seconds / frame);
        for (int i = 0; i < n; ++i) world->Update(frame);
    }
};

glm::vec3 Pos(Registry& r, Entity e) { return r.Get<TransformComponent>(e).position; }
} // namespace

static void TestSyncAndLifecycle() {
    std::printf("[sync + lifecycle]\n");
    Rig r({4, 4}, "ci_sync", 5, 40, 80);
    int spawnHooks = 0, despawnHooks = 0;
    r.world->SetSpawnHook([&](Registry& reg, Entity e, const CityAgentComponent& a) {
        ++spawnHooks;
        reg.Add<MeshComponent>(e).albedo = a.kind == AgentKind::Vehicle ? glm::vec3(0.8f, 0.1f, 0.1f) : glm::vec3(0.2f);
    });
    r.world->SetDespawnHook([&](Registry&, Entity, const CityAgentComponent&) { ++despawnHooks; });
    r.Run(20.0f);

    // without a focus everything is in range: every driving/parked vehicle has an entity
    const auto& vs = r.sim.Traffic().Vehicles();
    int veh = 0;
    for (const Vehicle& v : vs) {
        const uint64_t pid = MakePersistentId(AgentKind::Vehicle, v.id);
        const Entity e = r.world->EntityOf(pid);
        CHECK(e != NullEntity);
        if (e == NullEntity) continue;
        ++veh;
        CHECK(r.reg.Has<MeshComponent>(e) && r.reg.Has<CityAgentComponent>(e) && r.reg.Has<AudioSourceComponent>(e));
        CHECK(r.reg.Get<CityAgentComponent>(e).persistentId == pid);
        // rendered transform lies between the previous and current sim state
        const CityInterpComponent& ip = r.reg.Get<CityInterpComponent>(e);
        const glm::vec3 p = Pos(r.reg, e);
        const float lo = std::min(ip.prevPos.x, ip.currPos.x) - 1e-3f, hi = std::max(ip.prevPos.x, ip.currPos.x) + 1e-3f;
        CHECK(p.x >= lo && p.x <= hi);
    }
    CHECK(veh == static_cast<int>(vs.size()));
    // pedestrians: entity iff outdoors
    int outdoors = 0, withEntity = 0;
    for (const Pedestrian& p : r.sim.Peds().Pedestrians()) {
        const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Pedestrian, p.id));
        if (p.state != Pedestrian::State::Inside) {
            ++outdoors;
            CHECK(e != NullEntity);
        } else {
            CHECK(e == NullEntity);
        }
        if (e != NullEntity) ++withEntity;
    }
    CHECK(withEntity == outdoors);
    CHECK_MSG(outdoors > 5, "outdoors=%d", outdoors);
    // no leaks: every live entity is an agent entity
    CHECK(r.reg.AliveCount() == static_cast<size_t>(r.world->Stats().vehicleEntities + r.world->Stats().pedEntities));
    CHECK(spawnHooks - despawnHooks == static_cast<int>(r.reg.AliveCount()));

    // streaming with hysteresis: a far-away focus unloads everything, returning streams back in
    const uint64_t pid = MakePersistentId(AgentKind::Vehicle, 3);
    CHECK(r.world->IsLoaded(pid));
    r.world->SetFocus({Vec2{5000.0f, 5000.0f}});
    r.world->Update(1.0f / 60.0f);
    CHECK(r.reg.AliveCount() == 0);
    CHECK(!r.world->IsLoaded(pid));
    r.world->SetFocus({r.sim.Traffic().Vehicles()[3].pos});
    r.world->Update(1.0f / 60.0f);
    const Entity back = r.world->EntityOf(pid);
    CHECK(back != NullEntity);
    CHECK(back != NullEntity && r.reg.Get<CityAgentComponent>(back).persistentId == pid && r.reg.Get<CityAgentComponent>(back).simId == 3);
    // identical look after respawn (variant is derived from the persistent id)
    const uint32_t variant = r.reg.Get<CityAgentComponent>(back).variant;
    r.world->UnloadEntities();
    CHECK(r.reg.AliveCount() == 0);
    r.world->StreamNow();
    const Entity again = r.world->EntityOf(pid);
    CHECK(again != NullEntity && r.reg.Get<CityAgentComponent>(again).variant == variant);
    CHECK(spawnHooks - despawnHooks == static_cast<int>(r.reg.AliveCount()));
    // the simulation never stopped while entities were gone
    CHECK(r.world->Stats().steps > 0);
}

static void TestInterpolation() {
    std::printf("[interpolation]\n");
    // render at 144 Hz, sim at 60 Hz: motion must be smooth (no pops, no stalls between sim steps)
    Rig r({3, 3}, "ci_interp", 9, 30, 0);
    r.Run(15.0f);
    std::vector<std::pair<Entity, glm::vec3>> last;
    for (const Vehicle& v : r.sim.Traffic().Vehicles()) {
        const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, v.id));
        if (e != NullEntity) last.push_back({e, Pos(r.reg, e)});
    }
    const float frame = 1.0f / 144.0f;
    float worstJump = 0.0f, worstExcessOverSpeed = 0.0f;
    int movingSamples = 0, distinctSamples = 0;
    for (int i = 0; i < 144 * 20; ++i) {
        r.world->Update(frame);
        for (auto& [e, p0] : last) {
            if (!r.reg.Valid(e)) continue;
            const glm::vec3 p = Pos(r.reg, e);
            const float d = glm::distance(p, p0);
            const float spd = r.reg.Get<CityVehicleVisual>(e).speed;
            worstJump = std::max(worstJump, d);
            worstExcessOverSpeed = std::max(worstExcessOverSpeed, d - (spd + 3.0f) * frame * 1.5f);
            if (spd > 3.0f) {
                ++movingSamples;
                if (d > 1e-4f) ++distinctSamples;
            }
        }
        for (auto& pr : last)
            if (r.reg.Valid(pr.first)) pr.second = Pos(r.reg, pr.first);
    }
    CHECK_MSG(worstJump < 2.0f, "worst per-frame jump %.3f m", worstJump);
    CHECK_MSG(worstExcessOverSpeed < 0.12f, "excess over speed bound %.3f", worstExcessOverSpeed);
    // at 144 Hz render / 60 Hz sim, a moving car's rendered position changes in (almost) every frame
    CHECK_MSG(movingSamples > 100 && distinctSamples * 100 > movingSamples * 97, "moving=%d changed=%d", movingSamples, distinctSamples);
    // exact blend: alpha 0 -> previous step, alpha 1 -> current step
    for (auto& [e, _] : last) {
        if (!r.reg.Valid(e)) continue;
        const CityInterpComponent& ip = r.reg.Get<CityInterpComponent>(e);
        r.world->ApplyInterpolation(0.0f);
        CHECK(glm::distance(Pos(r.reg, e), ip.prevPos + ip.offsetPrev) < 1e-4f);
        r.world->ApplyInterpolation(1.0f);
        CHECK(glm::distance(Pos(r.reg, e), ip.currPos + ip.offsetCurr) < 1e-4f);
        break;
    }
    // large frame hitches are bounded by maxStepsPerSync (no spiral of death) and do not crash
    const uint64_t steps0 = r.world->Stats().steps;
    r.world->Update(5.0f);
    CHECK(r.world->Stats().steps - steps0 <= static_cast<uint64_t>(r.world->Config().maxStepsPerSync));
}

static void TestVisualState() {
    std::printf("[visual state]\n");
    Rig r({3, 3}, "ci_visual", 12, 60, 120, 22.0, 60.0f); // 22:00: headlights on
    r.Run(10.0f);
    bool sawBrakeStopped = false, sawMovingNoBrake = false, sawSteer = false, sawIndicator = false, wheelsAdvanced = false;
    std::set<PedAnim> anims;
    float wheel0 = -1.0f;
    Entity tracked = NullEntity;
    bool nightLights = true;
    for (int i = 0; i < 60 * 150; ++i) {
        r.world->Update(1.0f / 60.0f);
        if (i % 6) continue;
        for (const Vehicle& v : r.sim.Traffic().Vehicles()) {
            const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, v.id));
            if (e == NullEntity) continue;
            const CityVehicleVisual& vis = *r.world->VehicleVisual(e);
            if (v.state == Vehicle::State::Driving) {
                if (v.speed < 0.1f && vis.brakeLights) sawBrakeStopped = true;
                if (v.speed > 8.0f && v.accel > -0.1f && !vis.brakeLights) sawMovingNoBrake = true;
                if (std::fabs(vis.steerAngle) > 0.05f) sawSteer = true;
                if (vis.indicatorLeft || vis.indicatorRight) sawIndicator = true;
                if (!vis.headlights) nightLights = false;
                if (tracked == NullEntity && v.speed > 5.0f) {
                    tracked = e;
                    wheel0 = vis.wheelAngle;
                } else if (e == tracked && std::fabs(vis.wheelAngle - wheel0) > 0.5f) wheelsAdvanced = true;
            } else {
                CHECK(!vis.headlights && !vis.brakeLights); // parked cars are dark
            }
        }
        for (const Pedestrian& p : r.sim.Peds().Pedestrians()) {
            const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Pedestrian, p.id));
            if (e == NullEntity) continue;
            const CityPedVisual& vis = r.reg.Get<CityPedVisual>(e);
            anims.insert(vis.anim);
            if (vis.anim == PedAnim::Walk) CHECK_MSG(vis.speed > 0.1f && vis.animSpeed > 0.2999f, "speed %.4f anim %.4f simspeed %.4f", vis.speed, vis.animSpeed, p.speed);
            if (vis.anim == PedAnim::Idle) CHECK(vis.speed <= 0.1f);
            if (p.state == Pedestrian::State::WaitCross) CHECK(vis.anim == PedAnim::WaitCross);
        }
    }
    CHECK(sawBrakeStopped);
    CHECK(sawMovingNoBrake);
    CHECK(sawSteer);
    CHECK(sawIndicator);
    CHECK(wheelsAdvanced);
    CHECK(nightLights);
    CHECK(anims.count(PedAnim::Walk) == 1);
    CHECK_MSG(anims.size() >= 3, "distinct ped animation states seen: %zu", anims.size());
    // footstep events are produced for walking pedestrians near the focus and drained once
    const auto ev = r.world->TakeAudioEvents();
    CHECK(!ev.empty());
    CHECK(r.world->TakeAudioEvents().empty());
    // engine audio follows speed
    for (const Vehicle& v : r.sim.Traffic().Vehicles()) {
        if (v.state != Vehicle::State::Driving || v.speed < 8.0f) continue;
        const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, v.id));
        const AudioSourceComponent& au = r.reg.Get<AudioSourceComponent>(e);
        CHECK(au.playing && au.pitch > 0.9f && au.volume > 0.3f && au.file == "mage://engine_loop");
        break;
    }
}

static void TestPlayerInteraction() {
    std::printf("[player interaction]\n");
    GridParams g;
    g.nx = 3;
    g.ny = 2;
    g.parking = false;
    Rig r(g, "ci_player", 21, 0, 0);
    const RoadNetwork& net = r.sim.Network();
    // a car on the first road driving toward a player standing in its lane
    const LaneId lane = net.Roads()[0].lanes[0][0];
    const Lane& L = net.Lanes()[lane];
    const uint32_t vid = r.sim.Traffic().SpawnAt(lane, 5.0f, net.Roads()[0].d.b == kNone ? 0 : net.Roads()[0].d.b);
    CHECK(vid != kNone);
    PlayerBody pb;
    pb.present = true;
    pb.pos = L.pts.front() + SafeNormalize(L.pts.back() - L.pts.front()) * (L.length * 0.5f);
    pb.radius = 0.35f;
    pb.length = 0.8f;
    r.world->SetPlayer(pb);
    r.Run(25.0f);
    const Vehicle& v = r.sim.Traffic().Vehicles()[vid];
    float gap = 1e9f;
    if (v.lane == lane) gap = (L.length * 0.5f - 0.4f) - v.s;
    // the car either stopped behind the player or changed lane / recovered, but never ran through
    CHECK_MSG(v.lane != lane || (gap > -0.1f), "vehicle passed through the player (lane %u s %.2f)", v.lane, v.s);
    CHECK(Len2(v.pos - pb.pos) > 0.5f * 0.5f);
    // a blocked driver honks
    r.Run(5.0f);
    int horns = 0;
    for (const auto& e : r.world->TakeAudioEvents())
        if (e.kind == CityAudioEventKind::Horn) ++horns;
    CHECK_MSG(v.lane != lane || horns >= 1, "car held up by the player never honked (horns=%d)", horns);
    std::printf("  car stopped behind player: %s, horns %d\n", v.lane == lane ? "yes" : "changed lane", horns);
    // moving the player out of the road releases the traffic
    pb.pos = L.pts.front() + RightOf(SafeNormalize(L.pts.back() - L.pts.front())) * 6.0f + SafeNormalize(L.pts.back() - L.pts.front()) * (L.length * 0.5f);
    r.world->SetPlayer(pb);
    r.Run(30.0f);
    const Vehicle& v2 = r.sim.Traffic().Vehicles()[vid];
    const bool progressed = v2.lane != lane || v2.s > L.length * 0.5f + 1.0f || v2.state == Vehicle::State::Parked || v2.speed > 1.0f;
    CHECK_MSG(progressed, "vehicle did not resume after the player left the road (lane %u s %.1f speed %.2f)", v2.lane, v2.s, v2.speed);

    // pedestrians steer around the player and never walk through the player's body
    Rig w(GridParams{3, 3}, "ci_player_peds", 22, 0, 60);
    PlayerBody b2;
    b2.present = true;
    b2.radius = 0.35f;
    float minDist = 1e9f;
    int closeSamples = 0;
    for (int i = 0; i < 60 * 120; ++i) {
        // the player walks along the first road's sidewalk
        const Road& rd = w.sim.Network().Roads()[0];
        const Vec2 a = w.sim.Network().Nodes()[rd.d.a].d.pos, bb = w.sim.Network().Nodes()[rd.d.b].d.pos;
        const float t = std::fmod(i / 60.0f * 1.4f / std::sqrt(Len2(bb - a)), 1.0f);
        b2.pos = a + (bb - a) * t + RightOf(SafeNormalize(bb - a)) * 5.5f;
        w.world->SetPlayer(b2);
        w.world->Update(1.0f / 60.0f);
        for (const Pedestrian& p : w.sim.Peds().Pedestrians()) {
            if (p.state == Pedestrian::State::Inside) continue;
            const float d = std::sqrt(Len2(p.pos - b2.pos));
            minDist = std::min(minDist, d);
            if (d < 2.0f) ++closeSamples;
        }
    }
    std::printf("  player/pedestrian min distance %.2f m (%d close samples)\n", minDist, closeSamples);
    CHECK(minDist > 0.2f);
}

static void TestDeterminismAndSave() {
    std::printf("[determinism + save/load]\n");
    // the integration layer must not perturb the simulation: world-driven == plain sim stepping
    Rig a({3, 3}, "ci_det_a", 31, 30, 60);
    a.Run(30.0f, 1.0f / 60.0f);
    CitySim plain;
    {
        CitySimConfig cfg;
        cfg.seed = 31;
        cfg.startHour = 12.0;
        std::string err;
        CHECK(plain.LoadFile("ci_det_a.json", cfg, &err));
        plain.Populate(30, 60);
        for (uint64_t i = 0; i < a.world->Stats().steps; ++i) plain.Update(a.world->Config().simStep);
    }
    CHECK(plain.StateHash() == a.sim.StateHash());

    // different render frame pacing, same number of sim steps -> identical simulation
    Rig b({3, 3}, "ci_det_b", 31, 30, 60);
    float acc = 0.0f;
    uint64_t guard = 0;
    while (b.world->Stats().steps < a.world->Stats().steps && guard++ < 100000) {
        acc = 1.0f / 144.0f + (guard % 3) * 0.004f; // irregular frame times
        b.world->Update(acc);
    }
    CHECK(b.world->Stats().steps == a.world->Stats().steps);
    CHECK_MSG(b.sim.StateHash() == a.sim.StateHash(), "frame pacing changed the simulation");

    // save / load: the capture identifies the exact world; a replay reaches the same state
    const CityWorld::SaveData save = a.world->Capture(31, 30, 60);
    Rig c({3, 3}, "ci_det_c", save.seed, save.vehicles, save.peds);
    while (c.world->Stats().steps < save.steps) c.world->Update(1.0f / 60.0f);
    CHECK(c.sim.StateHash() == save.stateHash);
    CHECK(c.world->Capture(31, 30, 60).loadedIds == save.loadedIds); // same persistent ids are streamed in
    CHECK(std::fabs(c.sim.ClockHours() - save.clockHours) < 1e-9);
}

static void TestUnloadLoad() {
    std::printf("[city load/unload]\n");
    Rig r({3, 3}, "ci_unload", 41, 20, 40);
    r.Run(10.0f);
    const size_t before = r.reg.AliveCount();
    CHECK(before > 0);
    r.world->UnloadEntities();
    CHECK(r.reg.AliveCount() == 0);
    // simulation keeps running with no entities
    const uint64_t h0 = r.sim.StateHash();
    r.Run(2.0f);
    CHECK(r.sim.StateHash() != h0);
    CHECK(r.reg.AliveCount() > 0); // streamed straight back in
    // generation counters make stale handles invalid after despawn
    const Entity e = r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, 0));
    r.world->UnloadEntities();
    CHECK(!r.reg.Valid(e));
}

#ifndef MAGE_CITY_ASSET_DIR
#define MAGE_CITY_ASSET_DIR "assets/city"
#endif

static uint64_t HashGeometry(const CityGeometry& g) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (const CityChunk& c : g.chunks) {
        mix(static_cast<uint64_t>(c.cx * 7919 + c.cz));
        for (const CityMeshData& m : c.meshes) {
            mix(static_cast<uint64_t>(m.material));
            mix(m.vertices.size());
            for (const CityVertex& v : m.vertices) mix(static_cast<uint64_t>(std::llround(v.pos.x * 1000.0) * 31 + std::llround(v.pos.y * 1000.0) * 17 + std::llround(v.pos.z * 1000.0)));
            for (uint32_t i : m.indices) mix(i);
        }
    }
    return h;
}

static void TestDistrictAndGeometry() {
    std::printf("[district geometry (Project Metropolis)]\n");
    const std::string path = std::string(MAGE_CITY_ASSET_DIR) + "/metropolis.json";
    std::string err;
    CityDesc desc;
    CHECK_MSG(LoadCityDescFile(path, desc, &err), "%s", err.c_str());
    DistrictDesc dd;
    CHECK_MSG(LoadDistrictDescFile(path, dd, &err), "%s", err.c_str());
    CHECK(!dd.water.empty() && !dd.sand.empty() && !dd.parks.empty());
    // malformed district sections are rejected with messages
    DistrictDesc bad;
    CHECK(!ParseDistrictDesc("{\"district\":{\"water\":[[1,2,3]]}}", bad, &err));
    CHECK(!ParseDistrictDesc("{\"district\":{\"lampSpacing\":1}}", bad, &err));
    CHECK(!ParseDistrictDesc("[]", bad, &err));
    CHECK(ParseDistrictDesc("{\"version\":1}", bad, &err)); // section is optional

    RoadNetwork net;
    CHECK(net.Build(desc, &err));
    const CityGeometry g = BuildCityGeometry(net, dd);
    const CityGeometry g2 = BuildCityGeometry(net, dd);
    CHECK(HashGeometry(g) == HashGeometry(g2)); // deterministic generation
    std::printf("  %zu triangles, %zu buildings, %zu trees, %zu lamps, %zu colliders\n", g.stats.triangles, g.stats.buildings, g.stats.trees, g.stats.lamps, g.stats.colliders);

    // mesh data sanity: finite, in range, unit normals, valid indices
    bool finite = true, indicesOk = true, normalsOk = true;
    size_t tris = 0;
    int materialsSeen[static_cast<int>(MaterialClass::Count)] = {};
    for (const CityChunk& c : g.chunks)
        for (const CityMeshData& m : c.meshes) {
            ++materialsSeen[static_cast<int>(m.material)];
            tris += m.TriangleCount();
            if (m.indices.size() % 3) indicesOk = false;
            for (uint32_t i : m.indices)
                if (i >= m.vertices.size()) indicesOk = false;
            for (const CityVertex& v : m.vertices) {
                if (!std::isfinite(v.pos.x + v.pos.y + v.pos.z + v.normal.x + v.normal.y + v.normal.z)) finite = false;
                if (std::fabs(glm::length(v.normal) - 1.0f) > 0.01f) normalsOk = false;
            }
        }
    CHECK(finite && indicesOk && normalsOk);
    CHECK(tris == g.stats.triangles);
    for (MaterialClass mc : {MaterialClass::Asphalt, MaterialClass::Concrete, MaterialClass::Marking, MaterialClass::Paint, MaterialClass::Glass, MaterialClass::Emissive,
                              MaterialClass::Foliage, MaterialClass::Wood, MaterialClass::Water, MaterialClass::Sand, MaterialClass::Metal})
        CHECK_MSG(materialsSeen[static_cast<int>(mc)] > 0, "material class %d produced no geometry", static_cast<int>(mc));

    // content: modular buildings with real facades (no placeholder cubes), storefronts, props, palms
    CHECK(g.stats.buildings >= 150);
    std::set<int> styles;
    size_t storefronts = 0, tall = 0;
    for (const CityBuildingInfo& b : g.buildings) {
        styles.insert(b.style);
        storefronts += b.storefront;
        tall += b.floors >= 8;
        CHECK(b.height > 3.0f && b.size.x >= 7.0f && b.size.y >= 8.0f);
    }
    CHECK_MSG(styles.size() >= 4, "building styles: %zu", styles.size());
    CHECK(storefronts >= 25 && tall >= 5);
    CHECK_MSG(g.stats.triangles / std::max<size_t>(1, g.stats.buildings) > 150, "avg triangles per building too low for non-cube buildings");
    CHECK(g.stats.trees >= 200 && g.stats.lamps >= 100 && g.stats.props >= 40);
    CHECK(g.stats.crosswalks == net.Crossings().size());
    size_t signalArms = 0;
    for (const Node& n : net.Nodes())
        if (n.signalized)
            for (int ph : n.roadPhase) signalArms += ph >= 0;
    CHECK(g.signalHeads.size() == signalArms && signalArms > 0);

    // collision geometry: buildings never overlap each other, props, or any carriageway / sidewalk
    std::vector<const CityCollider*> bld;
    for (const CityChunk& c : g.chunks)
        for (const CityCollider& col : c.colliders)
            if (col.kind == CityCollider::Kind::Building) bld.push_back(&col);
    CHECK(bld.size() == g.stats.buildings);
    int overlaps = 0, onRoad = 0;
    auto corners = [](const CityCollider& c) {
        const float s = std::sin(c.yaw), co = std::cos(c.yaw);
        const Vec2 fz(s, co), fx(co, -s), ctr(c.center.x, c.center.z);
        std::vector<Vec2> pts;
        for (float sx : {-1.0f, 0.0f, 1.0f})
            for (float sz : {-1.0f, 0.0f, 1.0f}) pts.push_back(ctr + fx * (c.halfExtents.x * sx) + fz * (c.halfExtents.z * sz));
        return pts;
    };
    for (size_t i = 0; i < bld.size(); ++i) {
        const auto pts = corners(*bld[i]);
        for (const Vec2& p : pts)
            for (const Road& r : net.Roads()) {
                const Vec2 ab = r.b - r.a;
                const float t = std::clamp(glm::dot(p - r.a, ab) / Len2(ab), 0.0f, 1.0f);
                if (glm::distance(p, r.a + ab * t) < r.halfWidth + 0.5f) ++onRoad;
            }
        for (size_t j = i + 1; j < bld.size(); ++j) {
            // separating-axis test on the footprints
            const CityCollider &A = *bld[i], &B = *bld[j];
            const Vec2 ax[4] = {{std::cos(A.yaw), -std::sin(A.yaw)}, {std::sin(A.yaw), std::cos(A.yaw)}, {std::cos(B.yaw), -std::sin(B.yaw)}, {std::sin(B.yaw), std::cos(B.yaw)}};
            bool separated = false;
            for (const Vec2& n : ax) {
                float ra = 0, rb = 0;
                ra = A.halfExtents.x * std::fabs(glm::dot(ax[0], n)) + A.halfExtents.z * std::fabs(glm::dot(ax[1], n));
                rb = B.halfExtents.x * std::fabs(glm::dot(ax[2], n)) + B.halfExtents.z * std::fabs(glm::dot(ax[3], n));
                if (std::fabs(glm::dot(Vec2(B.center.x - A.center.x, B.center.z - A.center.z), n)) > ra + rb) { separated = true; break; }
            }
            if (!separated) ++overlaps;
        }
    }
    CHECK_MSG(overlaps == 0, "%d overlapping building colliders", overlaps);
    CHECK_MSG(onRoad == 0, "%d building collider points on a carriageway", onRoad);
    // no building stands in the water
    for (const CityCollider* c : bld)
        for (const auto& w : dd.water) CHECK(!(c->center.x > w.min.x && c->center.x < w.max.x && c->center.z > w.min.y && c->center.z < w.max.y));

    // chunk streaming: every chunk is within the configured size, lookups work
    for (const CityChunk& c : g.chunks) CHECK(g.FindChunk(c.cx, c.cz) == &c);
    CHECK(g.FindChunk(9999, 9999) == nullptr);

    // vehicle + pedestrian prototypes are real multi-part models
    for (uint32_t v = 0; v < 5; ++v) {
        const CityModel m = BuildVehicleModel(v);
        size_t wheels = 0;
        for (const CityModelPart& p : m.parts) {
            if (p.name.rfind("wheel_", 0) == 0) ++wheels;
            CHECK(p.mesh.TriangleCount() > 0);
        }
        CHECK(wheels == 4 && m.parts.size() >= 8);
    }
    const CityModel ped = BuildPedestrianModel(7);
    CHECK(ped.parts.size() >= 7);
    const PedPose walk = ComputePedPose(0.25f, 1.4f), still = ComputePedPose(0.25f, 0.0f);
    CHECK(std::fabs(walk.legL) > 0.3f && std::fabs(still.legL) < 1e-4f && walk.legL == -walk.legR);

    // the integrated, loaded district runs: sim + entities + collisions stay consistent
    CitySim sim;
    CitySimConfig cfg;
    cfg.seed = 77;
    CHECK(sim.Load(desc, cfg, &err));
    sim.Populate(100, 200);
    Registry reg;
    CityWorld world(sim, reg);
    world.SetFocus({Vec2{200, 190}});
    for (int i = 0; i < 60 * 60; ++i) world.Update(1.0f / 60.0f);
    CHECK(sim.Traffic().CountOverlaps() == 0);
    CHECK(sim.Peds().Stats().vehicleCollisions == 0);
    CHECK(world.Stats().vehicleEntities > 20 && world.Stats().pedEntities > 20);
    // the software preview renders the district into a non-trivial image
    CitySceneSettings st;
    st.width = 320;
    st.height = 180;
    st.supersample = 1;
    const CityImage img = RenderScene(g, &world, CityCamera{{40, 6.5f, 196}, {260, 3.0f, 190}, 62}, st);
    CHECK(img.width == 320 && img.height == 180);
    std::set<uint32_t> colours;
    for (size_t i = 0; i < img.rgb.size(); i += 3) colours.insert((img.rgb[i] >> 3) << 10 | (img.rgb[i + 1] >> 3) << 5 | (img.rgb[i + 2] >> 3));
    CHECK_MSG(colours.size() > 120, "rendered image has only %zu distinct colours", colours.size());
    CHECK(WritePng("city_geometry_test.png", img));
    const CityImage td = RenderTopDown(world, &g, {-60, -60}, {620, 480}, 400);
    CHECK(td.width == 400 && td.height > 100);
}

static void TestTrafficOwnership() {
    Rig r({4,4}, "ci_gameplay_ownership", 92, 0, 0);
    auto& network = r.sim.Network();
    auto& traffic = r.sim.Traffic();
    const Lane& lane = network.Lanes().front();
    const float at = lane.length * .35f;
    const auto id = traffic.SpawnAt(lane.id, at, lane.toNode);
    CHECK(id != kNone);
    if (id == kNone) return;
    r.world->StreamNow();
    const Entity entity = r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, id));
    CHECK(entity != NullEntity);
    CHECK(traffic.TakeControl(id) && !traffic.TakeControl(id));
    const glm::vec3 held(920,0,920);
    r.reg.Get<TransformComponent>(entity).position = held;
    CHECK(traffic.PlaceControlled(id, {held.x,held.z}, {1,0}, 2.0f));
    r.world->SetFocus({{-1000,-1000}});
    r.Run(.5f);
    CHECK(r.reg.Valid(entity) && Pos(r.reg,entity) == held && !traffic.ReturnControl(id));
    CHECK(r.world->Stats().steps > 0 && traffic.Stats().updated == 0);
    CHECK(traffic.PlaceControlled(id, lane.PosAt(at+5), lane.DirAt(at+5), .0f));
    CHECK(traffic.ReturnControl(id));
    CHECK(traffic.Vehicles()[id].state == Vehicle::State::Driving);
    r.world->SetFocus({});
    r.Run(.5f);
    CHECK(r.world->EntityOf(MakePersistentId(AgentKind::Vehicle, id)) == entity);
    CHECK(Pos(r.reg,entity) != held);
}

int main() {
    TestTrafficOwnership();
    TestSyncAndLifecycle();
    TestInterpolation();
    TestVisualState();
    TestPlayerInteraction();
    TestDeterminismAndSave();
    TestUnloadLoad();
    TestDistrictAndGeometry();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
