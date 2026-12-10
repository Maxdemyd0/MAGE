// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Headless tests for the camera path / showcase system and the city editing model.
#include "CityTestUtil.h"
#include "city/CameraPath.h"
#include "city/CityEditor.h"
#include "city/CityGeometry.h"
#include "city/CitySim.h"

#include <cstdio>
#include <set>

using namespace mage;
using namespace mage::city;
using namespace mage::city::testutil;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_MSG(cond, ...) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s : ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

#ifndef MAGE_CITY_ASSET_DIR
#define MAGE_CITY_ASSET_DIR "assets/city"
#endif

static CameraPath MakePath() {
    CameraPath p;
    for (int i = 0; i < 5; ++i) {
        CameraKey k;
        k.time = i * 2.0f;
        k.position = {i * 10.0f, 5.0f + i, std::sin(i * 0.8f) * 10.0f};
        k.target = {i * 10.0f + 20.0f, 2.0f, 0.0f};
        k.fovDegrees = 50.0f + i * 2.0f;
        p.keys.push_back(k);
    }
    return p;
}

static void TestCameraPath() {
    std::printf("[camera path]\n");
    CameraPath p = MakePath();
    CHECK(p.Valid() && p.Duration() == 8.0f);
    for (const CameraKey& k : p.keys) {
        const CameraPose s = p.Sample(k.time);
        CHECK(glm::distance(s.position, k.position) < 1e-3f && glm::distance(s.target, k.target) < 1e-3f && std::fabs(s.fovDegrees - k.fovDegrees) < 1e-3f);
    }
    // continuity: no jumps, bounded speed
    CameraPose prev = p.Sample(0.0f);
    float worst = 0.0f;
    for (int i = 1; i <= 8000; ++i) {
        const CameraPose s = p.Sample(i * 0.001f);
        worst = std::max(worst, glm::distance(s.position, prev.position));
        prev = s;
    }
    CHECK_MSG(worst < 0.05f, "worst 1 ms step %.4f m", worst);
    CHECK(glm::distance(p.Sample(-5.0f).position, p.keys.front().position) < 1e-4f);  // clamped
    CHECK(glm::distance(p.Sample(50.0f).position, p.keys.back().position) < 1e-4f);
    p.loop = true;
    CHECK(glm::distance(p.Sample(8.0f + 3.0f).position, p.Sample(3.0f).position) < 1e-3f);
    // invalid paths
    CameraPath bad = MakePath();
    bad.keys[2].time = bad.keys[1].time;
    CHECK(!bad.Valid());
    bad = MakePath();
    bad.keys[1].fovDegrees = 400.0f;
    CHECK(!bad.Valid());
    CHECK(!CameraPath().Valid());
    CameraPath orientation = MakePath();
    for (auto& key : orientation.keys) {
        key.useRotation = true;
        key.rotation = glm::angleAxis(0.4f, glm::vec3(0,0,1));
        key.focusDistance = 12.0f;
        key.fStop = 2.8f;
    }
    const auto frame = orientation.Sample(.5f);
    CHECK(frame.up.x < -0.3f && frame.target.z < frame.position.z);
    CHECK(std::abs(frame.focusDistance - 12.0f) < .01f && std::abs(frame.fStop - 2.8f) < .01f);
    orientation.keys.front().rotation = {0,0,0,0};
    CHECK(!orientation.Valid());
}

static void TestShowcase() {
    std::printf("[showcase sequence]\n");
    std::string err;
    ShowcaseSequence seq;
    CHECK(!ShowcaseSequence::Parse("nope", seq, &err));
    ShowcaseSequence authored;
    CHECK(ShowcaseSequence::Parse(R"({"shots":[{"trackPlayer":true,"fade":0,"keys":[{"t":0,"pos":[1,2,3],"rotation":[0,0,0,1],"focus":5,"fStop":1.8}]}]})", authored, &err));
    ShowcaseSequence restored;
    CHECK(ShowcaseSequence::Parse(authored.Serialize(), restored, &err));
    const auto pose = restored.Evaluate(.5f);
    CHECK(pose.trackPlayer && pose.blackAlpha == 0 && pose.pose.focusDistance == 5 && pose.pose.target.z == 2);
    CHECK(!ShowcaseSequence::Parse("{\"shots\":[]}", seq, &err));
    CHECK(!ShowcaseSequence::Parse("{\"shots\":[{\"keys\":[{\"t\":0,\"pos\":[0,1,2]}]}]}", seq, &err));
    CHECK(!ShowcaseSequence::Parse("{\"shots\":[{\"rain\":3,\"keys\":[{\"t\":0,\"pos\":[0,1,2],\"target\":[0,0,5]}]}]}", seq, &err));
    const std::string path = std::string(MAGE_CITY_ASSET_DIR) + "/showcase.json";
    CHECK_MSG(ShowcaseSequence::Load(path, seq, &err), "%s", err.c_str());
    CHECK(seq.shots.size() >= 5 && seq.TotalDuration() > 60.0f);
    ShowcaseSequence rt;
    CHECK(ShowcaseSequence::Parse(seq.Serialize(), rt, &err) && rt.shots.size() == seq.shots.size() && rt.TotalDuration() == seq.TotalDuration());
    // fades: black at both ends of every shot, clear in the middle; no jump in the overlay
    float acc = 0.0f;
    float prevBlack = seq.Evaluate(0.0f).blackAlpha, worstOverlayStep = 0.0f;
    std::set<int> seen;
    bool sawRain = false, sawNight = false, sawSunset = false;
    for (int i = 0; i < static_cast<int>(seq.TotalDuration() * 60.0f); ++i) {
        const ShowcaseState st = seq.Evaluate(i / 60.0f);
        seen.insert(st.shot);
        worstOverlayStep = std::max(worstOverlayStep, std::fabs(st.blackAlpha - prevBlack));
        prevBlack = st.blackAlpha;
        sawRain |= st.rain > 0.5f;
        sawNight |= st.hour > 20.0f;
        sawSunset |= st.hour > 17.5f && st.hour < 19.5f;
    }
    CHECK(seen.size() == seq.shots.size() && sawRain && sawNight && sawSunset);
    CHECK_MSG(worstOverlayStep < 0.06f, "fade overlay step %.3f", worstOverlayStep);
    for (size_t i = 0; i < seq.shots.size(); ++i) {
        const ShowcaseState a = seq.Evaluate(acc + 0.001f), m = seq.Evaluate(acc + seq.shots[i].duration * 0.5f);
        CHECK(a.shot == static_cast<int>(i) && a.blackAlpha > 0.95f);
        CHECK(m.blackAlpha < 0.01f);
        acc += seq.shots[i].duration;
    }
    seq.loop = false;
    CHECK(seq.Evaluate(seq.TotalDuration() + 5.0f).finished && !seq.Evaluate(1.0f).finished);
    seq.loop = true;
    CHECK(seq.Evaluate(seq.TotalDuration() + 1.0f).shot == 0);

    // every camera sample stays above ground and outside every building of the generated Metropolis
    DistrictDesc dd;
    CityDesc desc;
    RoadNetwork net;
    CHECK(LoadCityDescFile(std::string(MAGE_CITY_ASSET_DIR) + "/metropolis.json", desc, &err) && LoadDistrictDescFile(std::string(MAGE_CITY_ASSET_DIR) + "/metropolis.json", dd, &err) && net.Build(desc, &err));
    const CityGeometry geo = BuildCityGeometry(net, dd);
    int inside = 0, underground = 0;
    for (const ShowcaseShot& s : seq.shots)
        for (float t = 0.0f; t <= s.path.Duration(); t += 0.1f) {
            const CameraPose p = s.path.Sample(t);
            if (p.position.y < 1.5f) ++underground;
            for (const CityChunk& c : geo.chunks)
                for (const CityCollider& col : c.colliders) {
                    if (col.kind != CityCollider::Kind::Building && col.kind != CityCollider::Kind::Tree) continue;
                    const float sn = std::sin(col.yaw), cs = std::cos(col.yaw);
                    const glm::vec3 d = p.position - col.center;
                    const float lx = d.x * cs - d.z * sn, lz = d.x * sn + d.z * cs;
                    if (std::fabs(lx) < col.halfExtents.x + 0.5f && std::fabs(lz) < col.halfExtents.z + 0.5f && std::fabs(d.y) < col.halfExtents.y + 0.5f) ++inside;
                }
        }
    CHECK_MSG(inside == 0, "%d camera samples inside buildings/trees", inside);
    CHECK(underground == 0);
}

static CityDesc Seed() {
    GridParams g;
    g.nx = 2;
    g.ny = 2;
    g.spacing = 120.0f;
    return MakeGrid(g);
}

static void TestEditor() {
    std::printf("[city editor]\n");
    CityEditor ed(Seed());
    const size_t roads0 = ed.Desc().roads.size(), nodes0 = ed.Desc().nodes.size();
    CHECK(ed.Validate());
    // road placement snaps to existing nodes and creates new ones
    const RoadId r = ed.PlaceRoad({120.0f, 120.0f}, {260.0f, 120.0f});
    CHECK(r != kNone && ed.Desc().roads.size() == roads0 + 1 && ed.Desc().nodes.size() == nodes0 + 1);
    CHECK(ed.Desc().roads[r].a == 3);   // snapped to the existing corner node
    // invalid edits are rejected and leave the city and history untouched
    const uint64_t rev = ed.Revision();
    CHECK(ed.PlaceRoad({120.0f, 120.0f}, {260.0f, 120.0f}) == kNone && !ed.LastError().empty()); // duplicate
    const RoadId tooShort = ed.PlaceRoad({260.0f, 120.0f}, {268.0f, 120.0f}, 1, 1.0f);
    CHECK(tooShort == kNone);
    CHECK(!ed.SetRoadLanes(0, 9));
    CHECK(ed.Revision() == rev && ed.Desc().roads.size() == roads0 + 1 && ed.Desc().nodes.size() == nodes0 + 1);
    // lanes / speed / one-way
    CHECK(ed.SetRoadLanes(r, 2) && ed.Desc().roads[r].lanesPerDir == 2);
    CHECK(ed.SetRoadSpeed(r, 8.0f) && ed.Desc().roads[r].speedLimit == 8.0f);
    CHECK(ed.AddParking(0, -1, 0.5f) && ed.SetRoadOneWay(0, true));
    for (const ParkingDesc& p : ed.Desc().parking) CHECK(!(p.road == 0 && p.side == -1));
    // curve
    CHECK(ed.SetRoadCurve(r, {{190.0f, 150.0f}}) && !ed.Desc().roads[r].via.empty());
    RoadNetwork net;
    std::string err;
    CHECK(net.Build(ed.Desc(), &err) && net.Desc().nodes.size() > ed.Desc().nodes.size());
    // undo / redo
    const size_t roadsNow = ed.Desc().roads.size();
    CHECK(ed.Undo() && ed.Desc().roads[r].via.empty());
    CHECK(ed.Redo() && !ed.Desc().roads[r].via.empty());
    CHECK(ed.Desc().roads.size() == roadsNow);
    while (ed.CanUndo()) ed.Undo();
    CHECK(ed.Desc().roads.size() == roads0 && ed.Desc().nodes.size() == nodes0);
    while (ed.CanRedo()) ed.Redo();
    CHECK(ed.Desc().roads.size() == roadsNow);

    // split a road: parking / crossings remap onto the halves
    CityEditor e2(Seed());
    const size_t parking0 = e2.Desc().parking.size(), cross0 = e2.Desc().crossings.size();
    const NodeId mid = e2.SplitRoad(0, 0.5f);
    CHECK(mid != kNone && e2.Desc().roads.size() == 5);
    CHECK(e2.Desc().parking.size() == parking0 && e2.Desc().crossings.size() == cross0);
    for (const ParkingDesc& p : e2.Desc().parking) CHECK(p.t >= 0.0f && p.t <= 1.0f && p.road < e2.Desc().roads.size());
    CHECK(e2.SetSignal(mid, SignalMode::On));
    CHECK(net.Build(e2.Desc(), &err));
    CHECK(net.Nodes()[mid].signalized);
    CHECK(e2.SetSignal(mid, SignalMode::Off) && net.Build(e2.Desc(), &err) && !net.Nodes()[mid].signalized);
    CHECK(e2.SetSignalTiming(30.0f, 4.0f, 2.0f) && e2.Desc().timing.green == 30.0f);
    CHECK(!e2.SetSignalTiming(0.5f, 4.0f, 2.0f));
    // delete a node removes its roads and remaps references
    CHECK(e2.DeleteNode(mid));
    for (const ParkingDesc& p : e2.Desc().parking) CHECK(p.road < e2.Desc().roads.size());
    for (const CrossingDesc& c : e2.Desc().crossings) CHECK(c.road < e2.Desc().roads.size());
    CHECK(e2.Validate());

    // destinations
    const size_t pois = e2.Desc().pois.size();
    const PoiId poi = e2.AddPoi({60.0f, 20.0f}, PoiKind::Shop, true);
    CHECK(poi != kNone && e2.Desc().pois.size() == pois + 1);
    CHECK(e2.SetPoiKind(poi, PoiKind::Park, false) && e2.Desc().pois[poi].kind == PoiKind::Park);
    CHECK(e2.MovePoi(poi, {80.0f, 14.0f}) && e2.DeletePoi(poi) && e2.Desc().pois.size() == pois);
    CHECK(e2.AddCrossing(1, 0.4f) && e2.DeleteCrossing(static_cast<uint32_t>(e2.Desc().crossings.size() - 1)));

    // picking
    CityEditor e3(Seed());
    EditorHit h = e3.Pick({1.0f, 1.0f}, 5.0f);
    CHECK(h.kind == EditorHit::Kind::Node && h.index == 0);
    h = e3.Pick({60.0f, 3.0f}, 5.0f);
    CHECK(h.kind == EditorHit::Kind::Road && std::fabs(h.t - 0.5f) < 0.01f);
    CHECK(e3.Pick({300.0f, 300.0f}, 5.0f).kind == EditorHit::Kind::None);
    CHECK(e3.AddPoi({30.0f, 8.0f}, PoiKind::Home) != kNone);
    CHECK(e3.Pick({30.0f, 9.0f}, 3.0f).kind == EditorHit::Kind::Poi);

    // spawn resolution: on a lane vs. off the road
    const CityEditor::SpawnPoint sp = e3.ResolveSpawn({60.0f, 1.7f});
    CHECK(sp.lane != kNone && sp.s > 0.0f);
    CHECK(e3.ResolveSpawn({60.0f, 60.0f}).lane == kNone);

    // persistence
    const std::string file = "city_editor_test_city.json";
    CHECK(e3.Dirty());
    CHECK(e3.Save(file, &err) && !e3.Dirty());
    CityEditor e4;
    CHECK(e4.Load(file, &err) && e4.Desc().roads.size() == e3.Desc().roads.size() && e4.Desc().pois.size() == e3.Desc().pois.size() && !e4.Dirty());
    CHECK(!e4.Load("no_such_city.json", &err));
    std::remove(file.c_str());

    // an edited city actually runs: new road + signal + pois + spawns, no overlaps
    CityEditor e5(Seed());
    CHECK(e5.PlaceRoad({120.0f, 120.0f}, {250.0f, 60.0f}) != kNone);
    CHECK(e5.AddPoi({200.0f, 80.0f}, PoiKind::Shop, true) != kNone);
    CitySim sim;
    CitySimConfig cfg;
    cfg.seed = 3;
    CHECK(sim.Load(e5.Desc(), cfg, &err));
    sim.Populate(10, 20);
    const CityEditor::SpawnPoint s5 = e5.ResolveSpawn({60.0f, 1.7f});
    CHECK(s5.lane != kNone && sim.Traffic().SpawnAt(s5.lane, s5.s, 0) != kNone);
    for (int i = 0; i < 60 * 60; ++i) sim.Update(1.0f / 60.0f);
    CHECK(sim.Traffic().CountOverlaps() == 0 && sim.Peds().Stats().vehicleCollisions == 0);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestCameraPath();
    TestShowcase();
    TestEditor();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
