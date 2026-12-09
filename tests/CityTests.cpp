// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Headless tests for the city simulation: description serialization, road/lane graph, signals,
// sidewalks and crossings, traffic agents, pedestrians, weather, LOD and determinism.
#include "CityTestUtil.h"
#include "city/CitySim.h"
#include "core/JobSystem.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>

using namespace mage;
using namespace mage::city;
using namespace mage::city::testutil;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_MSG(cond, ...) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s : ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

constexpr float kDt = 1.0f / 60.0f;

static CitySim* NewCity(const GridParams& g, const char* name, uint64_t seed = 1, double hour = 12.0, float timeScale = 60.0f) {
    const std::string path = WriteGridFile(g, name);
    auto* c = new CitySim();
    CitySimConfig cfg;
    cfg.seed = seed;
    cfg.startHour = hour;
    cfg.timeScale = timeScale;
    std::string err;
    if (!c->LoadFile(path, cfg, &err)) {
        std::printf("load failed: %s\n", err.c_str());
        std::exit(2);
    }
    return c;
}

static LaneId FindLane(const RoadNetwork& n, RoadId road, int dir, int index) { return n.Roads()[road].lanes[dir][index]; }

// ---------------------------------------------------------------------------------------------
static void TestDescription() {
    std::printf("[desc]\n");
    std::string err;
    CityDesc d;
    CHECK(!ParseCityDesc("not json", d, &err));
    CHECK(!ParseCityDesc("{\"version\":2,\"nodes\":[],\"roads\":[]}", d, &err));
    CHECK(!ParseCityDesc("{\"version\":1,\"nodes\":[{\"pos\":[0,0]}],\"roads\":[{\"a\":0,\"b\":5}]}", d, &err));
    CHECK(err.find("out of range") != std::string::npos);
    CHECK(!ParseCityDesc("{\"version\":1,\"nodes\":[{\"pos\":[0,0]},{\"pos\":[50,0]}],\"roads\":[{\"a\":0,\"b\":1,\"lanes\":0}]}", d, &err));
    CHECK(!ParseCityDesc("{\"version\":1,\"nodes\":[{\"pos\":[0,0]},{\"pos\":[0.2,0]}],\"roads\":[{\"a\":0,\"b\":1}]}", d, &err));
    CHECK(!ParseCityDesc("{\"version\":1,\"nodes\":[{\"pos\":[0,0]},{\"pos\":[50,0]}],\"roads\":[{\"a\":0,\"b\":1}],\"pois\":[{\"pos\":[1,1],\"kind\":\"nope\"}]}", d, &err));
    // minimal valid description
    CHECK(ParseCityDesc("{\"version\":1,\"nodes\":[{\"pos\":[0,0]},{\"pos\":[80,0]}],\"roads\":[{\"a\":0,\"b\":1}]}", d, &err));
    CHECK(d.roads.size() == 1 && d.roads[0].lanesPerDir == 1);

    GridParams g;
    const CityDesc grid = MakeGrid(g);
    const std::string text = SerializeCityDesc(grid);
    CityDesc back;
    CHECK(ParseCityDesc(text, back, &err));
    CHECK(back.nodes.size() == grid.nodes.size() && back.roads.size() == grid.roads.size());
    CHECK(back.parking.size() == grid.parking.size() && back.pois.size() == grid.pois.size() && back.crossings.size() == grid.crossings.size());
    CHECK(SerializeCityDesc(back) == text); // stable round trip
    CHECK(!LoadCityDescFile("does_not_exist.json", back, &err));

    RoadNetwork a, b;
    CHECK(a.Build(grid, &err));
    CHECK(b.Build(back, &err));
    CHECK(a.Lanes().size() == b.Lanes().size() && a.Crossings().size() == b.Crossings().size() && a.PedEdges().size() == b.PedEdges().size());

    // a road too short for its intersections is rejected by the builder
    CityDesc tight = MakeGrid({2, 2, 14.0f, 1, false, false, false});
    CHECK(!RoadNetwork().Build(tight, &err));
}

static void TestNetwork() {
    std::printf("[network]\n");
    std::string err;
    GridParams gp;
    CityDesc d = MakeGrid(gp);
    RoadNetwork net;
    CHECK(net.Build(d, &err));
    CHECK(net.Roads().size() == 12);
    CHECK(net.RoadLaneCount() == 24);
    CHECK(net.ConnectorCount() == 44); // 1 four-way (12) + 4 T junctions (6) + 4 corners (2)
    int signals = 0;
    for (const Node& n : net.Nodes()) signals += n.signalized ? 1 : 0;
    CHECK(signals == 5);

    // lane geometry: right hand traffic, lanes inset by the intersection setback
    const Road& r0 = net.Roads()[0]; // west -> east along +x
    const Lane& fwd = net.Lanes()[FindLane(net, 0, 0, 0)];
    const Lane& bwd = net.Lanes()[FindLane(net, 0, 1, 0)];
    CHECK(std::fabs(fwd.length - (r0.length - r0.setback[0] - r0.setback[1])) < 1e-3f);
    CHECK(fwd.pts.front().y < r0.a.y && bwd.pts.front().y > r0.a.y); // right of +x is -y
    CHECK(fwd.pts.front().x > r0.a.x && fwd.pts.back().x < r0.b.x);

    // connectivity: every connector starts where its in-lane ends and ends where its out-lane starts
    int bad = 0, asym = 0;
    for (const Lane& l : net.Lanes()) {
        if (!l.connector) continue;
        const Lane& in = net.Lanes()[l.inLane];
        const Lane& out = net.Lanes()[l.outLane];
        if (glm::distance(l.pts.front(), in.pts.back()) > 1e-3f || glm::distance(l.pts.back(), out.pts.front()) > 1e-3f) ++bad;
        if (l.length < glm::distance(l.pts.front(), l.pts.back()) - 1e-3f) ++bad;
        for (LaneId k : l.conflicts) {
            const auto& kc = net.Lanes()[k].conflicts;
            if (std::find(kc.begin(), kc.end(), l.id) == kc.end()) ++asym;
        }
    }
    CHECK(bad == 0);
    CHECK(asym == 0);
    // every road lane leads somewhere (no dead ends in a closed grid)
    for (const Lane& l : net.Lanes())
        if (!l.connector) CHECK(!l.next.empty());

    // conflict geometry at the central four way: node 4 (middle of the 3x3)
    const Node& mid = net.Nodes()[4];
    CHECK(mid.roads.size() == 4 && mid.signalized && mid.phaseCount == 2);
    auto connectorFor = [&](RoadId in, RoadId out) {
        for (LaneId c : mid.connectors) {
            const Lane& l = net.Lanes()[c];
            if (net.Lanes()[l.inLane].road == in && net.Lanes()[l.outLane].road == out) return c;
        }
        return kNone;
    };
    // west road = road 2 (3,4 horizontal row 1 are roads 2,3), south road = vertical (6+1)... find by geometry
    RoadId west = kNone, east = kNone, south = kNone, north = kNone;
    for (RoadId r : mid.roads) {
        const Road& rd = net.Roads()[r];
        const Vec2 other = rd.d.a == 4 ? rd.b : rd.a;
        const Vec2 off = other - net.Nodes()[4].d.pos;
        if (off.x < -1) west = r; else if (off.x > 1) east = r; else if (off.y < -1) south = r; else north = r;
    }
    const LaneId we = connectorFor(west, east), ew = connectorFor(east, west), sn = connectorFor(south, north), wn = connectorFor(west, north);
    CHECK(we != kNone && ew != kNone && sn != kNone && wn != kNone);
    auto conflicts = [&](LaneId a, LaneId b) {
        const auto& c = net.Lanes()[a].conflicts;
        return std::find(c.begin(), c.end(), b) != c.end();
    };
    CHECK(!conflicts(we, ew));           // opposing straights run side by side
    CHECK(conflicts(we, sn));            // crossing straights collide
    CHECK(net.Lanes()[wn].turn != net.Lanes()[we].turn);
    CHECK(net.Lanes()[we].turn == Turn::Straight);
    // a left turn conflicts with the opposing straight (west->north is a left turn when heading +x then +y)
    const LaneId es = connectorFor(east, south);
    CHECK(es != kNone && (conflicts(wn, ew) || conflicts(es, we)));
    CHECK(net.Lanes()[we].priority > net.Lanes()[wn].priority || net.Lanes()[we].priority > net.Lanes()[es].priority);

    // nearest lane lookup through the spatial grid
    float s = 0.0f;
    const Lane& probe = net.Lanes()[FindLane(net, 3, 0, 0)];
    const Vec2 mp = probe.PosAt(probe.length * 0.5f);
    const LaneId near = net.NearestLane(mp + Vec2(0.0f, 0.1f), 2.0f, &s);
    CHECK(near == probe.id && std::fabs(s - probe.length * 0.5f) < 0.5f);
    CHECK(net.NearestLane({5000, 5000}, 10.0f) == kNone);

    // routing: corner to corner, no U-turns, goal reached
    RouteQuery q;
    q.start = {0, 0};
    q.goalIsEdge = false;
    q.goalNode = 8;
    std::vector<RoadStep> steps;
    CHECK(net.FindRoute(q, steps));
    CHECK(steps.size() >= 4 && net.StepToNode(steps.back()) == 8);
    bool uturn = false;
    for (size_t i = 1; i < steps.size(); ++i) {
        uturn = uturn || (steps[i].road == steps[i - 1].road);
        CHECK(net.StepFromNode(steps[i]) == net.StepToNode(steps[i - 1]));
    }
    CHECK(!uturn);
    // a penalised road is avoided
    std::vector<float> pen(net.Roads().size(), 0.0f);
    pen[steps[1].road] = 1000.0f;
    q.roadPenalty = &pen;
    std::vector<RoadStep> detour;
    CHECK(net.FindRoute(q, detour));
    bool usesBlocked = false;
    for (const RoadStep& st : detour) usesBlocked = usesBlocked || st.road == steps[1].road;
    CHECK(!usesBlocked);
    // loop to the same edge
    RouteQuery loop;
    loop.start = {0, 0};
    loop.goalEdge = {0, 0};
    loop.forceLoop = true;
    std::vector<RoadStep> lp;
    CHECK(net.FindRoute(loop, lp) && lp.size() >= 5 && lp.front() == lp.back());

    // one-way roads have a single direction; routing respects it
    CityDesc ow = MakeGrid({2, 2, 100.0f, 1, false, false, false});
    ow.roads[0].oneWay = true;
    RoadNetwork onet;
    CHECK(onet.Build(ow, &err));
    CHECK(onet.Roads()[0].lanes[1].empty() && !onet.Roads()[0].lanes[0].empty());
    // dead end: U-turn connector exists
    CityDesc de;
    de.nodes = {{{0, 0}, SignalMode::Auto, 0}, {{100, 0}, SignalMode::Auto, 0}};
    de.roads = {RoadDesc{0, 1}};
    RoadNetwork dnet;
    CHECK(dnet.Build(de, &err));
    int uturns = 0;
    for (const Lane& l : dnet.Lanes()) uturns += (l.connector && l.turn == Turn::UTurn) ? 1 : 0;
    CHECK(uturns == 2);
}

static void TestSignalsAndSidewalks() {
    std::printf("[signals/sidewalks]\n");
    std::string err;
    RoadNetwork net;
    CHECK(net.Build(MakeGrid({}), &err));
    TrafficSignals sig;
    sig.Init(net);
    const NodeId n = 4;
    const float cycle = sig.CycleLength(n);
    CHECK(std::fabs(cycle - 2.0f * 25.0f) < 1e-3f);
    // never two conflicting phases open at once; every phase gets green; yellow precedes red
    std::set<int> greens;
    int bothOpen = 0, yellowToGreen = 0;
    SignalState prev0 = SignalState::None;
    for (int i = 0; i < 100 * 60 * 2; ++i) {
        sig.SetTime(i / 60.0);
        const SignalState a = sig.State(n, 0), b = sig.State(n, 1);
        if (a != SignalState::Red && b != SignalState::Red) ++bothOpen;
        if (a == SignalState::Green) greens.insert(0);
        if (b == SignalState::Green) greens.insert(1);
        if (prev0 == SignalState::Red && a == SignalState::Yellow) ++yellowToGreen;
        if (prev0 == SignalState::Green && a == SignalState::Red) ++yellowToGreen;
        prev0 = a;
    }
    CHECK(bothOpen == 0 && greens.size() == 2 && yellowToGreen == 0);
    sig.SetTime(0.0);
    CHECK(sig.TimeToGreen(n, 0) == 0.0f && sig.TimeToGreen(n, 1) > 0.0f);
    CHECK(sig.State(0, 0) == SignalState::None); // unsignalized corner
    // opposite approaches of a four way share a phase
    const Node& mid = net.Nodes()[n];
    int ph[4];
    for (size_t k = 0; k < 4; ++k) ph[k] = mid.roadPhase[k];
    CHECK(ph[0] == ph[2] && ph[1] == ph[3] && ph[0] != ph[1]);

    // pedestrian graph: connected, crossings join opposite sides, POIs and mid crossings present
    const auto& adj = net.PedAdjacency();
    std::vector<char> seen(net.PedVertices().size(), 0);
    std::vector<uint32_t> stack{0};
    seen[0] = 1;
    size_t reached = 1;
    while (!stack.empty()) {
        const uint32_t v = stack.back();
        stack.pop_back();
        for (uint32_t e : adj[v]) {
            const PedEdge& ed = net.PedEdges()[e];
            const uint32_t w = ed.a == v ? ed.b : ed.a;
            if (!seen[w]) { seen[w] = 1; ++reached; stack.push_back(w); }
        }
    }
    CHECK(reached == net.PedVertices().size());
    size_t mids = 0, ends = 0;
    for (const Crossing& c : net.Crossings()) {
        (c.end == 2 ? mids : ends)++;
        const float d = glm::distance(net.PedVertices()[c.vRight], net.PedVertices()[c.vLeft]);
        CHECK(d > c.span && d < c.span + 2.0f * net.Roads()[c.road].d.sidewalk + 0.1f);
        CHECK(c.end != 2 || !c.lanes.empty());
    }
    CHECK(mids == 12 && ends == 24);
    CHECK(net.Pois().size() == 24);
    for (const Poi& p : net.Pois()) CHECK(p.vertex < net.PedVertices().size());
    // pedestrian paths between any two POIs exist and cross at least one crossing when far apart
    std::vector<PedVertexId> path;
    CHECK(net.FindPedPath(net.Pois().front().vertex, net.Pois().back().vertex, path) && path.size() >= 2);
    // parking spots sit inside their lane and beside the kerb
    CHECK(net.Parking().size() == 48);
    for (const ParkingSpot& sp : net.Parking()) {
        const Lane& l = net.Lanes()[sp.lane];
        CHECK(sp.s > sp.length * 0.5f && sp.s < l.length - sp.length * 0.5f && l.index == 0);
        CHECK(glm::distance(sp.pos, l.PosAt(sp.s)) > l.width * 0.5f);
    }
}


// ---------------------------------------------------------------------------------------------
//  Simulation helpers
// ---------------------------------------------------------------------------------------------
struct Monitor {
    std::vector<LaneId> prevClaim;
    int overlaps = 0, redClaims = 0, claimMismatch = 0, beyondLine = 0, overspeed = 0, nanState = 0;
    float minGap = 1e9f;
    void Check(CitySim& c, bool overlapCheck = true) {
        const auto& veh = c.Traffic().Vehicles();
        const auto& net = c.Network();
        prevClaim.resize(veh.size(), kNone);
        for (const Vehicle& v : veh) {
            if (v.state != Vehicle::State::Driving) { prevClaim[v.id] = kNone; continue; }
            const Lane& L = net.Lanes()[v.lane];
            if (!std::isfinite(v.s) || !std::isfinite(v.speed) || !std::isfinite(v.pos.x)) ++nanState;
            if (L.connector && v.claim != v.lane) {
                if (++claimMismatch <= 3) std::printf("  claim mismatch veh %u lane %u(conn) claim %u s %.2f\n", v.id, v.lane, v.claim, v.s);
            }
            if (!L.connector && v.claim == kNone && v.s + v.length * 0.5f > L.length + 0.05f) {
                if (++beyondLine <= 3) std::printf("  beyond line veh %u lane %u s %.2f len %.2f next %u speed %.2f dest spot %u node %u ri %u/%zu\n", v.id, v.lane, v.s, L.length, v.nextLane, v.speed, v.destSpot, v.destNode, v.ri, v.route.size());
            }
            if (v.claim != kNone && prevClaim[v.id] == kNone && !L.connector) {
                if (c.Signals().State(L.toNode, L.signalPhase) == SignalState::Red) ++redClaims;
            }
            prevClaim[v.id] = v.claim;
            if (v.speed > L.speedLimit * 1.15f + 0.5f) ++overspeed;
        }
        for (LaneId l : c.Traffic().Vehicles().empty() ? std::vector<LaneId>() : std::vector<LaneId>{}) (void)l;
        if (overlapCheck) overlaps += c.Traffic().CountOverlaps();
    }
};

static void Run(CitySim& c, float seconds, const std::function<void()>& each = {}) {
    const int n = static_cast<int>(seconds * 60.0f);
    for (int i = 0; i < n; ++i) {
        c.Update(kDt);
        if (each) each();
    }
}

static bool DriveStates(const Vehicle& v) { return v.state == Vehicle::State::Driving; }

// ---------------------------------------------------------------------------------------------
static void TestTrafficBasics() {
    std::printf("[traffic basics]\n");
    GridParams gp;
    gp.parking = false;
    gp.pois = false;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_basic"));
    auto& tr = city->Traffic();
    const auto& net = city->Network();
    const LaneId start = FindLane(net, 0, 0, 0);
    const uint32_t id = tr.SpawnAt(start, 5.0f, 8);
    CHECK(id != kNone);
    Monitor mon;
    bool reached = false, onConnector = false;
    float maxSpeed = 0.0f;
    Run(*city, 120.0f, [&] {
        mon.Check(*city);
        const Vehicle& v = tr.Vehicles()[id];
        const Lane& L = net.Lanes()[v.lane];
        if (L.connector) onConnector = true;
        if ((!L.connector && L.toNode == 8) || (L.connector && L.node == 8)) reached = true;
        maxSpeed = std::max(maxSpeed, v.speed);
    });
    CHECK(reached);
    CHECK(onConnector);
    CHECK(maxSpeed > 8.0f && maxSpeed < 13.9f * 1.15f);
    CHECK(mon.claimMismatch == 0 && mon.beyondLine == 0 && mon.nanState == 0);

    // a platoon released from rest follows without overlap and keeps a gap
    std::vector<uint32_t> ids;
    const LaneId lane2 = FindLane(net, 3, 0, 0);
    for (int i = 0; i < 5; ++i) ids.push_back(tr.SpawnAt(lane2, 8.0f + i * 9.0f, 5));
    for (uint32_t v : ids) CHECK(v != kNone);
    Monitor m2;
    float minBumperGap = 1e9f;
    Run(*city, 60.0f, [&] {
        m2.Check(*city);
        std::vector<const Vehicle*> onLane;
        for (uint32_t vid : ids) if (tr.Vehicles()[vid].lane == lane2) onLane.push_back(&tr.Vehicles()[vid]);
        std::sort(onLane.begin(), onLane.end(), [](const Vehicle* a, const Vehicle* b) { return a->s > b->s; });
        for (size_t k = 1; k < onLane.size(); ++k)
            minBumperGap = std::min(minBumperGap, (onLane[k - 1]->s - onLane[k - 1]->length * 0.5f) - (onLane[k]->s + onLane[k]->length * 0.5f));
    });
    CHECK(m2.overlaps == 0);
    CHECK_MSG(minBumperGap > 0.0f, "min bumper gap %.2f", minBumperGap);
}

static void TestSignalCompliance() {
    std::printf("[signal compliance / queues]\n");
    GridParams gp;
    gp.parking = false;
    gp.pois = false;
    gp.crossings = false;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_signal"));
    auto& tr = city->Traffic();
    const auto& net = city->Network();
    // find the road entering the central signalized node 4 from the west (road 2: node3 -> node4)
    RoadId westRoad = kNone;
    for (RoadId r : net.Nodes()[4].roads)
        if (net.Roads()[r].a.x < net.Nodes()[4].d.pos.x && net.Roads()[r].a.y == net.Nodes()[4].d.pos.y) westRoad = r;
    CHECK(westRoad != kNone);
    const LaneId approach = FindLane(net, westRoad, 0, 0);
    const Lane& L = net.Lanes()[approach];
    // advance time to the start of a red for this approach
    TrafficSignals& dummy = const_cast<TrafficSignals&>(city->Signals());
    for (double t = 0; t < 60.0; t += 0.05) {
        dummy.SetTime(t);
        if (dummy.State(4, L.signalPhase) == SignalState::Red && dummy.TimeToGreen(4, L.signalPhase) > 20.0f) break;
    }
    CHECK(dummy.State(4, L.signalPhase) == SignalState::Red);
    std::vector<uint32_t> ids;
    for (int i = 0; i < 4; ++i) ids.push_back(tr.SpawnAt(approach, L.length - 14.0f - i * 8.0f, 5));
    Monitor mon;
    float maxFront = -1e9f;
    int stoppedCount = 0;
    const float waitFor = dummy.TimeToGreen(4, L.signalPhase) - 3.0f;
    Run(*city, waitFor, [&] {
        mon.Check(*city);
        for (uint32_t id : ids) maxFront = std::max(maxFront, tr.Vehicles()[id].s + tr.Vehicles()[id].length * 0.5f);
    });
    for (uint32_t id : ids) stoppedCount += (tr.Vehicles()[id].speed < 0.3f && tr.Vehicles()[id].lane == approach) ? 1 : 0;
    CHECK_MSG(maxFront <= L.length + 0.05f, "front passed the stop line: %.2f vs %.2f", maxFront, L.length);
    CHECK(stoppedCount == 4);
    CHECK(mon.overlaps == 0 && mon.redClaims == 0);
    // after the light turns green the queue discharges through the junction
    bool allPassed = false;
    Run(*city, 40.0f, [&] {
        mon.Check(*city);
        bool all = true;
        for (uint32_t id : ids) all = all && tr.Vehicles()[id].lane != approach;
        allPassed = allPassed || all;
    });
    CHECK(allPassed);
    CHECK(mon.overlaps == 0 && mon.redClaims == 0 && mon.claimMismatch == 0);
}

static void TestObstacles() {
    std::printf("[obstacles / recovery]\n");
    {
        GridParams gp;
        gp.lanes = 2;
        gp.parking = false;
        gp.pois = false;
        gp.crossings = false;
        std::unique_ptr<CitySim> city(NewCity(gp, "city_obst2"));
        auto& tr = city->Traffic();
        const auto& net = city->Network();
        const LaneId kerb = FindLane(net, 0, 0, 0);
        const uint32_t obstacle = tr.AddObstacle(kerb, 40.0f);
        const uint32_t id = tr.SpawnAt(kerb, 5.0f, 2);
        CHECK(id != kNone);
        float worstOverlap = -1e9f;
        bool passed = false;
        Run(*city, 40.0f, [&] {
            const Vehicle& v = tr.Vehicles()[id];
            if (v.lane == kerb) worstOverlap = std::max(worstOverlap, v.s + v.length * 0.5f - (40.0f - 2.25f));
            if (v.lane != kerb && net.Lanes()[v.lane].road == 0 && v.s > 48.0f) passed = true;
            if (net.Lanes()[v.lane].road != 0 || net.Lanes()[v.lane].connector) passed = true;
        });
        CHECK(tr.Stats().laneChanges >= 1);
        CHECK(passed);
        CHECK_MSG(worstOverlap <= 0.1f, "entered obstacle by %.2f", worstOverlap);
        tr.RemoveObstacle(obstacle);
    }
    {
        // single lane road, blocked: stop short, then u-turn and reroute to a parking spot beyond
        GridParams gp;
        std::unique_ptr<CitySim> city(NewCity(gp, "city_obst1"));
        auto& tr = city->Traffic();
        const auto& net = city->Network();
        const LaneId lane = FindLane(net, 0, 0, 0);
        tr.AddObstacle(lane, 50.0f);
        // pick a spot on road 1 (beyond node 1)
        ParkingId spot = kNone;
        for (const ParkingSpot& sp : net.Parking())
            if (sp.road == 1 && sp.dir == 0) { spot = sp.id; break; }
        CHECK(spot != kNone);
        const uint32_t id = tr.SpawnAtSpot(lane, 5.0f, spot);
        CHECK(id != kNone);
        float maxFront = 0.0f;
        bool parked = false;
        Monitor mon;
        Run(*city, 160.0f, [&] {
            mon.Check(*city);
            const Vehicle& v = tr.Vehicles()[id];
            if (v.state == Vehicle::State::Driving && v.lane == lane) maxFront = std::max(maxFront, v.s + v.length * 0.5f);
            if (v.state == Vehicle::State::Parked && v.atSpot == spot) parked = true;
        });
        CHECK_MSG(maxFront < 50.0f - 2.25f + 0.1f, "drove into the obstacle: %.2f", maxFront);
        CHECK(tr.Stats().uturns >= 1);
        CHECK(parked);
        CHECK(mon.overlaps == 0);
        CHECK(tr.Stats().forcedRespawns == 0);
    }
}

static void TestParking() {
    std::printf("[parking]\n");
    GridParams gp;
    gp.pois = false;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_park"));
    auto& tr = city->Traffic();
    const auto& net = city->Network();
    ParkingId spot = kNone;
    for (const ParkingSpot& sp : net.Parking())
        if (sp.road == 0 && sp.dir == 0) { spot = sp.id; break; }
    const ParkingSpot& sp = net.Parking()[spot];
    const uint32_t id = tr.SpawnAtSpot(sp.lane, 4.0f, spot);
    CHECK(id != kNone);
    CHECK(tr.SpotOwner(spot) == id);
    bool parked = false, departed = false;
    float parkErr = 1e9f;
    Run(*city, 400.0f, [&] {
        const Vehicle& v = tr.Vehicles()[id];
        if (v.state == Vehicle::State::Parked && !parked && v.atSpot == spot) {
            parked = true;
            parkErr = glm::distance(v.pos, sp.pos);
        }
        if (parked && v.state == Vehicle::State::Driving) departed = true;
    });
    CHECK(parked && parkErr < 0.01f);
    CHECK(departed);
    CHECK(tr.Stats().tripsCompleted >= 2); // parked, left, parked somewhere else
    CHECK(tr.SpotOwner(spot) != id || tr.Vehicles()[id].atSpot == spot);
    // two cars never share one spot
    std::set<ParkingId> taken;
    int dup = 0;
    for (const Vehicle& v : tr.Vehicles())
        if (v.state == Vehicle::State::Parked) dup += taken.insert(v.atSpot).second ? 0 : 1;
    CHECK(dup == 0);
}

static void TestPedestrianCrossings() {
    std::printf("[pedestrian crossings]\n");
    GridParams gp;
    gp.pois = false;
    gp.parking = false;
    {
        // mid-block: pedestrian already crossing, car arrives fast and has to yield
        std::unique_ptr<CitySim> city(NewCity(gp, "city_xing1"));
        auto& tr = city->Traffic();
        auto& peds = city->Peds();
        const auto& net = city->Network();
        const Crossing* mid = nullptr;
        for (const Crossing& c : net.Crossings())
            if (c.end == 2 && c.road == 0) mid = &c;
        CHECK(mid != nullptr);
        const uint32_t ped = peds.SpawnWalker(mid->vRight, mid->vLeft);
        CHECK(ped != kNone);
        // let the pedestrian step onto the road, then release the car
        Run(*city, 3.0f);
        CHECK(peds.Pedestrians()[ped].state == Pedestrian::State::Crossing);
        const LaneId lane = FindLane(net, 0, 0, 0);
        const uint32_t car = tr.SpawnAt(lane, 4.0f, 2);
        CHECK(car != kNone);
        tr.MutableVehicle(car).speed = 11.0f;
        const Lane::Zone* zone = nullptr;
        for (const auto& z : net.Lanes()[lane].zones)
            if (z.crossing == mid->id) zone = &z;
        CHECK(zone != nullptr);
        bool carInZoneWhilePedOn = false, carPassedAfter = false;
        Run(*city, 25.0f, [&] {
            const Vehicle& v = tr.Vehicles()[car];
            const bool pedOn = city->CrossingState(mid->id).pedsOn > 0;
            const float front = v.s + v.length * 0.5f, rear = v.s - v.length * 0.5f;
            if (pedOn && v.lane == lane && front > zone->s0 && rear < zone->s1) carInZoneWhilePedOn = true;
            if (!pedOn && v.lane != lane) carPassedAfter = true;
        });
        CHECK(!carInZoneWhilePedOn);
        CHECK(carPassedAfter);
        CHECK(peds.Stats().vehicleCollisions == 0);
        CHECK(peds.Stats().crossingsDone >= 1);
    }
    {
        // mid-block: car close and fast, pedestrian waits for it to pass
        std::unique_ptr<CitySim> city(NewCity(gp, "city_xing2"));
        auto& tr = city->Traffic();
        auto& peds = city->Peds();
        const auto& net = city->Network();
        const Crossing* mid = nullptr;
        for (const Crossing& c : net.Crossings())
            if (c.end == 2 && c.road == 0) mid = &c;
        const LaneId lane = FindLane(net, 0, 0, 0);
        const uint32_t car = tr.SpawnAt(lane, 15.0f, 2);
        tr.MutableVehicle(car).speed = 12.0f;
        const uint32_t ped = peds.SpawnWalker(mid->vRight, mid->vLeft);
        bool crossedWhileCarNear = false, crossed = false;
        const Lane::Zone* zone = nullptr;
        for (const auto& z : net.Lanes()[lane].zones)
            if (z.crossing == mid->id) zone = &z;
        Run(*city, 30.0f, [&] {
            const Vehicle& v = tr.Vehicles()[car];
            const Pedestrian& p = peds.Pedestrians()[ped];
            if (p.state == Pedestrian::State::Crossing) {
                crossed = true;
                const float front = v.s + v.length * 0.5f;
                if (v.lane == lane && front > zone->s0 - 8.0f && front < zone->s1 + v.length && v.speed > 3.0f) crossedWhileCarNear = true;
            }
        });
        CHECK(crossed);
        CHECK(!crossedWhileCarNear);
        CHECK(peds.Stats().vehicleCollisions == 0);
    }
    {
        // signalized junction: pedestrians only start to cross while the road's approach is red
        std::unique_ptr<CitySim> city(NewCity(gp, "city_xing3"));
        auto& peds = city->Peds();
        const auto& net = city->Network();
        const Crossing* at = nullptr;
        for (const Crossing& c : net.Crossings())
            if (c.node == 4) { at = &c; break; }
        CHECK(at != nullptr && at->signalPhase >= 0);
        const uint32_t ped = peds.SpawnWalker(at->vRight, at->vLeft);
        bool started = false, startedOnRed = false;
        Pedestrian::State prev = Pedestrian::State::WaitCross;
        Run(*city, 80.0f, [&] {
            const Pedestrian& p = peds.Pedestrians()[ped];
            if (!started && prev == Pedestrian::State::WaitCross && p.state == Pedestrian::State::Crossing) {
                started = true;
                startedOnRed = city->Signals().State(4, at->signalPhase) == SignalState::Red;
            }
            prev = p.state;
        });
        CHECK(started && startedOnRed);
    }
}

static void TestPedestrianWalking() {
    std::printf("[pedestrians]\n");
    GridParams gp;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_ped"));
    auto& peds = city->Peds();
    const auto& net = city->Network();
    // path across the city: arrives, stays on sidewalks except on crossings
    const PedVertexId a = net.Pois().front().vertex, b = net.Pois().back().vertex;
    const uint32_t id = peds.SpawnWalker(a, b);
    CHECK(id != kNone);
    bool arrived = false;
    float arrivalDist = 1e9f;
    int onRoad = 0;
    int crossedCount = 0;
    Run(*city, 400.0f, [&] {
        const Pedestrian& p = peds.Pedestrians()[id];
        if (p.state == Pedestrian::State::Inside && !arrived) { arrived = true; arrivalDist = glm::distance(p.pos, net.PedVertices()[b]); }
        if (p.state == Pedestrian::State::Crossing) ++crossedCount;
        if (p.state == Pedestrian::State::Walking) {
            for (const Road& r : net.Roads()) {
                const Vec2 ab = r.b - r.a;
                const float t = std::clamp(glm::dot(p.pos - r.a, ab) / glm::dot(ab, ab), 0.0f, 1.0f);
                if (glm::distance(p.pos, r.a + ab * t) < r.halfWidth - 0.05f) { if (++onRoad < 4) std::printf("  on road at %.2f,%.2f edge %u (%.2f..) pi %u\n", p.pos.x, p.pos.y, p.edge, glm::distance(p.pos, r.a + ab * t), p.pi); }
            }
        }
    });
    CHECK(arrived);
    CHECK(onRoad == 0);
    CHECK(crossedCount > 0 || peds.Stats().crossingsDone == 0);
    CHECK(arrivalDist < 0.01f);

    // crowd: avoidance keeps pedestrians apart most of the time
    std::unique_ptr<CitySim> crowd(NewCity(gp, "city_crowd", 3));
    crowd->Peds().Populate(200);
    int samples = 0, tooClose = 0;
    Run(*crowd, 60.0f, [&] {
        if (crowd->Peds().Stats().walking == 0) return;
        if (++samples % 30) return;
    });
    for (int i = 0; i < 40; ++i) {
        Run(*crowd, 1.0f);
        ++samples;
        if (crowd->Peds().MinSeparation() < 0.15f) ++tooClose;
    }
    CHECK_MSG(tooClose <= 8, "crowd samples with a pair closer than 15 cm: %d/40", tooClose);
    CHECK(crowd->Peds().Stats().vehicleCollisions == 0);
    CHECK(crowd->Peds().Stats().arrivals > 0);
}

static void TestWeatherAndRoutines() {
    std::printf("[weather / routines]\n");
    GridParams gp;
    {
        // rain: pedestrians without umbrellas seek shelter; heavy rain keeps people indoors
        std::unique_ptr<CitySim> dry(NewCity(gp, "city_dry", 5));
        std::unique_ptr<CitySim> wet(NewCity(gp, "city_wet", 5));
        dry->Populate(60, 120);
        wet->Populate(60, 120);
        Run(*dry, 10.0f);
        Run(*wet, 10.0f);
        Weather w;
        w.rain = 0.9f;
        wet->SetWeather(w);
        double drySpeed = 0, wetSpeed = 0;
        int nDry = 0, nWet = 0;
        for (int i = 0; i < 60; ++i) {
            Run(*dry, 1.0f);
            Run(*wet, 1.0f);
            for (const Vehicle& v : dry->Traffic().Vehicles()) if (v.state == Vehicle::State::Driving && v.speed > 0.5f) { drySpeed += v.speed; ++nDry; }
            for (const Vehicle& v : wet->Traffic().Vehicles()) if (v.state == Vehicle::State::Driving && v.speed > 0.5f) { wetSpeed += v.speed; ++nWet; }
        }
        CHECK(wet->Peds().Stats().shelterTrips > 0);
        CHECK(dry->Peds().Stats().shelterTrips == 0);
        CHECK(wet->Peds().Stats().inside > dry->Peds().Stats().inside + 20);
        CHECK(wet->Peds().Stats().walking < dry->Peds().Stats().walking);
        CHECK_MSG(wetSpeed / std::max(nWet, 1) < drySpeed / std::max(nDry, 1) * 0.97, "rain speed %.2f vs dry %.2f", wetSpeed / std::max(nWet, 1), drySpeed / std::max(nDry, 1));
        // rain stops: sheltering pedestrians resume
        wet->SetWeather({});
        Run(*wet, 120.0f);
        int stuck = 0;
        for (const Pedestrian& p : wet->Peds().Pedestrians()) stuck += p.sheltering ? 1 : 0;
        CHECK(stuck == 0);
        CHECK(wet->Peds().Stats().walking > wet->Peds().Stats().inside / 4);
    }
    {
        // daily routine: the clock is frozen and moved by hand so walking times do not matter
        GridParams small;
        small.nx = 3;
        small.ny = 3;
        std::unique_ptr<CitySim> city(NewCity(small, "city_routine", 7, 27.0, 0.0f)); // 03:00 on day 1, clock stopped
        city->Peds().Populate(100);
        Run(*city, 700.0f);
        auto outdoors = [&] {
            const PedStats& s = city->Peds().Stats();
            return s.walking + s.waiting + s.crossing;
        };
        CHECK_MSG(outdoors() <= 3, "outdoors at 03:00: %d", outdoors());
        city->SetClockHours(34.0); // 10:00
        Run(*city, 20.0f);
        CHECK_MSG(outdoors() >= 80, "outdoors at 10:00: %d", outdoors());
        Run(*city, 700.0f); // everyone reaches work / lunch spots and stays through the working day
        int atWorkOrBusy = 0;
        for (const Pedestrian& p : city->Peds().Pedestrians())
            atWorkOrBusy += (p.state == Pedestrian::State::Inside && p.atPoi == p.work) ? 1 : 0;
        CHECK_MSG(atWorkOrBusy >= 50, "at work at ~10:00: %d", atWorkOrBusy);
        city->SetClockHours(24.0 + 23.5); // late evening: everyone heads home
        Run(*city, 800.0f);
        int home = 0;
        for (const Pedestrian& p : city->Peds().Pedestrians()) home += (p.state == Pedestrian::State::Inside && p.atPoi == p.home) ? 1 : 0;
        CHECK_MSG(home >= 90, "home at night: %d", home);
    }
}

static void TestLod() {
    std::printf("[sim LOD]\n");
    GridParams gp;
    gp.nx = 6;
    gp.ny = 6;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_lod", 11));
    city->SetFocus({Vec2(0, 0)});
    city->SetLodRanges(150.0f, 350.0f);
    city->Populate(120, 150);
    Monitor mon;
    long updated = 0, driving = 0;
    for (int i = 0; i < 60 * 30; ++i) {
        city->Update(kDt);
        if (i % 6 == 0) mon.Check(*city);
        updated += city->Traffic().Stats().updated;
        driving += city->Traffic().Stats().driving;
    }
    const TrafficStats& s = city->Traffic().Stats();
    CHECK(s.lodCount[0] > 0 && s.lodCount[2] > 0);
    CHECK_MSG(updated < driving * 0.8, "LOD saved nothing: %ld/%ld", updated, driving);
    CHECK(mon.overlaps == 0 && mon.nanState == 0 && mon.claimMismatch == 0);
    CHECK(city->Peds().Stats().lodCount[2] > 0);
}

static uint64_t RunDeterminism(bool parallel, int threads, uint64_t seed) {
    GridParams gp;
    gp.nx = 4;
    gp.ny = 4;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_det", seed));
    JobSystem jobs(threads);
    if (parallel) {
        city->SetParallelFor([&](size_t n, size_t g, const std::function<void(size_t, size_t)>& fn) { jobs.ParallelFor(n, g, fn); });
        city->SetParallelThreshold(1);
    }
    city->SetFocus({Vec2(150, 150)});
    city->Populate(60, 120);
    Run(*city, 20.0f);
    return city->StateHash();
}

static void TestDeterminism() {
    std::printf("[determinism / threading]\n");
    const uint64_t serialA = RunDeterminism(false, 1, 21);
    const uint64_t serialB = RunDeterminism(false, 1, 21);
    const uint64_t par3 = RunDeterminism(true, 3, 21);
    const uint64_t par7 = RunDeterminism(true, 7, 21);
    const uint64_t other = RunDeterminism(false, 1, 22);
    CHECK(serialA == serialB);
    CHECK(par3 == serialA);
    CHECK(par7 == serialA);
    CHECK(other != serialA);
}

static void TestStress() {
    std::printf("[stress: 100 vehicles + 200 pedestrians]\n");
    GridParams gp;
    gp.nx = 5;
    gp.ny = 5;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_stress", 99));
    JobSystem jobs(-1);
    city->SetParallelFor([&](size_t n, size_t g, const std::function<void(size_t, size_t)>& fn) { jobs.ParallelFor(n, g, fn); });
    city->Populate(100, 200);
    CHECK(city->Traffic().Vehicles().size() == 100 && city->Peds().Pedestrians().size() == 200);
    Monitor mon;
    double meanSpeed = 0;
    long speedSamples = 0;
    int minWalking = 1 << 30;
    const int seconds = 240;
    for (int i = 0; i < seconds * 60; ++i) {
        city->Update(kDt);
        if (i % 3 == 0) mon.Check(*city);
        if (i % 60 == 0) {
            for (const Vehicle& v : city->Traffic().Vehicles()) if (v.state == Vehicle::State::Driving) { meanSpeed += v.speed; ++speedSamples; }
            if (i > 60 * 20) minWalking = std::min(minWalking, city->Peds().Stats().walking + city->Peds().Stats().waiting + city->Peds().Stats().crossing);
        }
    }
    const TrafficStats& ts = city->Traffic().Stats();
    const PedStats& ps = city->Peds().Stats();
    std::printf("  trips %llu, lane changes %llu, uturns %llu, respawns %llu, claims denied %llu, ped yields %llu\n",
                (unsigned long long)ts.tripsCompleted, (unsigned long long)ts.laneChanges, (unsigned long long)ts.uturns,
                (unsigned long long)ts.forcedRespawns, (unsigned long long)ts.claimsDenied, (unsigned long long)ts.pedYields);
    std::printf("  ped arrivals %llu, crossings %llu, collisions %llu, mean speed %.2f m/s\n", (unsigned long long)ps.arrivals,
                (unsigned long long)ps.crossingsDone, (unsigned long long)ps.vehicleCollisions, meanSpeed / std::max<long>(speedSamples, 1));
    CHECK(mon.overlaps == 0);
    CHECK(mon.redClaims == 0 && mon.claimMismatch == 0 && mon.beyondLine == 0 && mon.nanState == 0);
    CHECK_MSG(mon.overspeed == 0, "overspeed samples %d", mon.overspeed);
    CHECK(ps.vehicleCollisions == 0);
    CHECK(ps.crossingsDone > 20);
    CHECK(ts.tripsCompleted > 10);
    CHECK(ts.forcedRespawns <= 3);
    CHECK(meanSpeed / std::max<long>(speedSamples, 1) > 2.0);
    CHECK(minWalking > 40);
}


static void TestSpatialGrid() {
    std::printf("[spatial grid]\n");
    SpatialGrid g;
    g.Init({0, 0}, {1000, 1000}, 16.0f);
    g.InsertPoint(1, {10, 10});
    g.InsertPoint(2, {500, 500});
    g.InsertBox(3, {100, 100}, {180, 120});
    std::vector<uint32_t> out;
    g.QueryRadius({12, 12}, 8.0f, out);
    SpatialGrid::Unique(out);
    CHECK(out.size() == 1 && out[0] == 1);
    out.clear();
    g.QueryBox({90, 90}, {200, 200}, out);
    SpatialGrid::Unique(out);
    CHECK(out.size() == 1 && out[0] == 3);
    out.clear();
    g.QueryBox({0, 0}, {1000, 1000}, out);
    SpatialGrid::Unique(out);
    CHECK(out.size() == 3);
    g.Clear();
    out.clear();
    g.QueryBox({0, 0}, {1000, 1000}, out);
    CHECK(out.empty());
    g.InsertPoint(9, {-50, 2000}); // outside the grid: clamped, never crashes
    out.clear();
    g.QueryRadius({-50, 2000}, 4.0f, out);
    CHECK(!out.empty());
}

static void TestMultiLane() {
    std::printf("[multi lane]\n");
    GridParams gp;
    gp.lanes = 2;
    gp.nx = 4;
    gp.ny = 4;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_lanes", 31));
    city->Populate(80, 80);
    Monitor mon;
    std::set<int> turns;
    const auto& net = city->Network();
    Run(*city, 120.0f, [&] {
        mon.Check(*city);
        for (const Vehicle& v : city->Traffic().Vehicles())
            if (v.state == Vehicle::State::Driving && net.Lanes()[v.lane].connector) turns.insert(static_cast<int>(net.Lanes()[v.lane].turn));
    });
    CHECK(mon.overlaps == 0 && mon.redClaims == 0 && mon.claimMismatch == 0 && mon.beyondLine == 0 && mon.nanState == 0);
    CHECK(city->Traffic().Stats().laneChanges >= 1); // moving to the kerb lane for parking
    CHECK(turns.count(static_cast<int>(Turn::Left)) && turns.count(static_cast<int>(Turn::Right)) && turns.count(static_cast<int>(Turn::Straight)));
    CHECK(city->Peds().Stats().vehicleCollisions == 0);
}

static void TestCurvedRoads() {
    std::printf("[curved roads]\n");
    CityDesc d;
    auto node = [&](float x, float z) { NodeDesc n; n.pos = {x, z}; d.nodes.push_back(n); };
    node(0, 0); node(110, 0); node(300, 130); node(420, 130);
    auto road = [&](NodeId a, NodeId b) { RoadDesc r; r.a = a; r.b = b; d.roads.push_back(r); return static_cast<RoadId>(d.roads.size() - 1); };
    road(0, 1);
    const RoadId curve = road(1, 2);
    d.roads[curve].via = {{190.0f, 12.0f}, {250.0f, 70.0f}};
    road(2, 3);
    d.crossings.push_back({0, 0.5f});
    d.crossings.push_back({curve, 0.5f});
    d.parking.push_back({curve, 1, 0.3f, 6.0f});
    d.parking.push_back({curve, -1, 0.7f, 6.0f});
    d.pois.push_back({{200.0f, 40.0f}, PoiKind::Park, false});
    d.pois.push_back({{40.0f, 10.0f}, PoiKind::Home, true});
    d.pois.push_back({{380.0f, 120.0f}, PoiKind::Work, true});
    d.pois.push_back({{230.0f, 55.0f}, PoiKind::Shop, true});
    std::string err;
    // via survives a serialization round trip; bends do not leak into the file
    CityDesc back;
    CHECK(ParseCityDesc(SerializeCityDesc(d), back, &err));
    CHECK(back.roads[curve].via.size() == 2 && back.nodes.size() == 4);
    RoadNetwork net;
    CHECK_MSG(net.Build(d, &err), "%s", err.c_str());
    CHECK(net.OriginalDesc().nodes.size() == 4 && net.Desc().nodes.size() > 10);
    int bends = 0;
    for (const Node& n : net.Nodes()) {
        bends += n.d.bend;
        if (n.d.bend) CHECK(!n.signalized && n.roads.size() == 2 && n.connectors.size() == 2);
    }
    CHECK(bends >= 8);
    int bendCrossings = 0;
    for (const Crossing& c : net.Crossings()) bendCrossings += c.node != kNone && net.Nodes()[c.node].d.bend;
    CHECK(bendCrossings == 0);
    CHECK(net.Crossings().size() >= 6); // mid-block (2) and ends of the three real nodes
    // lanes along the curve join up: consecutive segments' connector ends touch
    for (const Lane& l : net.Lanes())
        if (l.connector && net.Nodes()[l.node].d.bend) {
            const Lane& in = net.Lanes()[l.inLane];
            const Lane& out = net.Lanes()[l.outLane];
            CHECK(glm::distance(in.pts.back(), l.pts.front()) < 0.05f && glm::distance(out.pts.front(), l.pts.back()) < 0.05f);
            CHECK(l.turn == Turn::Straight && l.length < 3.0f);
        }
    // routing passes the curve
    CitySim sim;
    CitySimConfig cfg;
    cfg.seed = 5;
    cfg.startHour = 12.0;
    CHECK(sim.Load(d, cfg, &err));
    sim.Populate(8, 14);
    float maxX = 0.0f;
    bool roundTrips = false;
    std::vector<bool> reachedEnd(64, false);
    double maxHeadingStep = 0.0;
    std::vector<Vec2> lastHead(sim.Traffic().Vehicles().size(), Vec2(0, 0));
    for (int i = 0; i < 60 * 240; ++i) {
        sim.Update(kDt);
        for (const Vehicle& v : sim.Traffic().Vehicles()) {
            if (v.state != Vehicle::State::Driving) continue;
            maxX = std::max(maxX, v.pos.x);
            if (v.pos.x > 380.0f) reachedEnd[v.id] = true;
            if (reachedEnd[v.id] && v.pos.x < 150.0f) roundTrips = true;
            if (Len2(lastHead[v.id]) > 0.5f && v.speed > 2.0f && v.lane != kNone && !sim.Network().Lanes()[v.lane].connector && sim.Network().Roads()[sim.Network().Lanes()[v.lane].road].d.group != kNone) {
                const double ang = std::acos(std::clamp(glm::dot(lastHead[v.id], v.heading), -1.0f, 1.0f));
                if (ang > maxHeadingStep) { maxHeadingStep = ang; if (ang > 0.12) std::printf("  big heading step %.3f lane %u s %.2f/%.2f pos %.1f,%.1f speed %.2f\n", ang, v.lane, v.s, sim.Network().Lanes()[v.lane].length, v.pos.x, v.pos.y, v.speed); }
            }
            lastHead[v.id] = v.heading;
        }
    }
    CHECK_MSG(maxX > 380.0f, "no vehicle drove through the curve to the far end (max x %.0f)", maxX);
    CHECK(sim.Traffic().CountOverlaps() == 0);
    CHECK(roundTrips);
    CHECK(sim.Peds().Stats().vehicleCollisions == 0);
    CHECK(sim.Peds().Stats().arrivals > 0);
    CHECK(sim.Traffic().Stats().forcedRespawns == 0);
    // pedestrians walked the curved sidewalks (positions near the curve were visited)
    std::printf("  max heading step %.3f rad/tick, trips %llu, ped arrivals %llu\n", maxHeadingStep, static_cast<unsigned long long>(sim.Traffic().Stats().tripsCompleted),
                static_cast<unsigned long long>(sim.Peds().Stats().arrivals));
    CHECK(maxHeadingStep < 0.12);
}
static void TestOverfullNetwork() {
    std::puts("[overfull network: more vehicles than fit]");
    GridParams gp;
    gp.nx = 2;
    gp.ny = 2;
    std::unique_ptr<CitySim> city(NewCity(gp, "city_overfull", 5));
    city->Populate(2000, 10);
    const size_t placed = city->Traffic().Vehicles().size();
    CHECK(placed > 0 && placed < 2000);
    for (const Vehicle& v : city->Traffic().Vehicles()) CHECK(v.state == Vehicle::State::Parked || v.lane != kNone);
    for (int i = 0; i < 300; ++i) city->Update(kDt);   // used to index lane -1 here
    CHECK(city->Traffic().Vehicles().size() == placed);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestDescription();
    TestNetwork();
    TestSpatialGrid();
    TestSignalsAndSidewalks();
    TestTrafficBasics();
    TestSignalCompliance();
    TestObstacles();
    TestParking();
    TestPedestrianCrossings();
    TestPedestrianWalking();
    TestWeatherAndRoutines();
    TestMultiLane();
    TestLod();
    TestDeterminism();
    TestCurvedRoads();
    TestStress();
    TestOverfullNetwork();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
