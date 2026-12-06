// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CityEditor.h"

#include <algorithm>
#include <cmath>

namespace mage::city {

namespace {
float SegDistT(Vec2 p, Vec2 a, Vec2 b, float* t) {
    const Vec2 ab = b - a;
    const float l2 = Len2(ab);
    const float u = l2 > 1e-9f ? std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    if (t) *t = u;
    return std::sqrt(Len2(p - (a + ab * u)));
}
} // namespace

CityEditor::CityEditor(CityDesc desc) : m_desc(std::move(desc)) {}

bool CityEditor::Validate(std::string* error) const {
    RoadNetwork net;
    std::string e;
    if (!net.Build(m_desc, &e)) {
        if (error) *error = e;
        return false;
    }
    return true;
}

bool CityEditor::Commit(CityDesc next) {
    RoadNetwork net;
    std::string e;
    if (!net.Build(next, &e)) {
        m_error = e;
        return false;
    }
    m_undo.push_back(std::move(m_desc));
    if (m_undo.size() > 64) m_undo.erase(m_undo.begin());
    m_redo.clear();
    m_desc = std::move(next);
    m_error.clear();
    ++m_revision;
    return true;
}

template <typename Fn>
bool CityEditor::Apply(Fn&& edit) {
    CityDesc next = m_desc;
    if (!edit(next)) {
        if (m_error.empty()) m_error = "edit not applicable";
        return false;
    }
    return Commit(std::move(next));
}

bool CityEditor::Undo() {
    if (m_undo.empty()) return false;
    m_redo.push_back(std::move(m_desc));
    m_desc = std::move(m_undo.back());
    m_undo.pop_back();
    ++m_revision;
    return true;
}
bool CityEditor::Redo() {
    if (m_redo.empty()) return false;
    m_undo.push_back(std::move(m_desc));
    m_desc = std::move(m_redo.back());
    m_redo.pop_back();
    ++m_revision;
    return true;
}

bool CityEditor::Save(const std::string& path, std::string* error) {
    if (!Validate(error)) return false;
    if (!SaveCityDescFile(path, m_desc, error)) return false;
    m_savedRevision = m_revision;
    return true;
}
bool CityEditor::Load(const std::string& path, std::string* error) {
    CityDesc d;
    if (!LoadCityDescFile(path, d, error)) return false;
    m_desc = std::move(d);
    m_undo.clear();
    m_redo.clear();
    ++m_revision;
    m_savedRevision = m_revision;
    return true;
}

EditorHit CityEditor::Pick(Vec2 p, float radius) const {
    EditorHit best;
    best.distance = radius;
    for (uint32_t i = 0; i < m_desc.nodes.size(); ++i) {
        const float d = std::sqrt(Len2(m_desc.nodes[i].pos - p));
        if (d <= best.distance) best = {EditorHit::Kind::Node, i, 0.0f, m_desc.nodes[i].pos, d};
    }
    if (best.kind == EditorHit::Kind::Node) return best; // nodes win ties against the roads that end in them
    for (uint32_t i = 0; i < m_desc.pois.size(); ++i) {
        const float d = std::sqrt(Len2(m_desc.pois[i].pos - p));
        if (d <= best.distance) best = {EditorHit::Kind::Poi, i, 0.0f, m_desc.pois[i].pos, d};
    }
    if (best.kind == EditorHit::Kind::Poi) return best;
    for (uint32_t i = 0; i < m_desc.roads.size(); ++i) {
        const RoadDesc& r = m_desc.roads[i];
        // polyline through the waypoints
        std::vector<Vec2> pts{m_desc.nodes[r.a].pos};
        for (const Vec2& v : r.via) pts.push_back(v);
        pts.push_back(m_desc.nodes[r.b].pos);
        float total = 0.0f, acc = 0.0f;
        for (size_t k = 0; k + 1 < pts.size(); ++k) total += std::sqrt(Len2(pts[k + 1] - pts[k]));
        for (size_t k = 0; k + 1 < pts.size(); ++k) {
            float u = 0.0f;
            const float d = SegDistT(p, pts[k], pts[k + 1], &u);
            const float len = std::sqrt(Len2(pts[k + 1] - pts[k]));
            if (d <= best.distance) best = {EditorHit::Kind::Road, i, total > 0.0f ? (acc + u * len) / total : 0.0f, pts[k] + (pts[k + 1] - pts[k]) * u, d};
            acc += len;
        }
    }
    return best;
}

NodeId CityEditor::AddNode(Vec2 p, float snap) {
    for (NodeId i = 0; i < m_desc.nodes.size(); ++i)
        if (Len2(m_desc.nodes[i].pos - p) <= snap * snap) return i;
    CityDesc next = m_desc;
    NodeDesc n;
    n.pos = p;
    next.nodes.push_back(n);
    // an isolated node cannot be validated alone (needs a road); commit directly
    m_undo.push_back(std::move(m_desc));
    m_redo.clear();
    m_desc = std::move(next);
    ++m_revision;
    return static_cast<NodeId>(m_desc.nodes.size() - 1);
}

bool CityEditor::MoveNode(NodeId n, Vec2 p) {
    return Apply([&](CityDesc& d) { if (n >= d.nodes.size()) return false; d.nodes[n].pos = p; return true; });
}

bool CityEditor::DeleteNode(NodeId n) {
    return Apply([&](CityDesc& d) {
        if (n >= d.nodes.size()) return false;
        std::vector<RoadId> remap(d.roads.size(), kNone);
        std::vector<RoadDesc> roads;
        for (size_t i = 0; i < d.roads.size(); ++i) {
            if (d.roads[i].a == n || d.roads[i].b == n) continue;
            remap[i] = static_cast<RoadId>(roads.size());
            RoadDesc r = d.roads[i];
            if (r.a > n) --r.a;
            if (r.b > n) --r.b;
            roads.push_back(r);
        }
        d.roads = roads;
        d.nodes.erase(d.nodes.begin() + n);
        std::vector<ParkingDesc> pk;
        for (ParkingDesc p : d.parking)
            if (remap[p.road] != kNone) { p.road = remap[p.road]; pk.push_back(p); }
        d.parking = pk;
        std::vector<CrossingDesc> cr;
        for (CrossingDesc c : d.crossings)
            if (remap[c.road] != kNone) { c.road = remap[c.road]; cr.push_back(c); }
        d.crossings = cr;
        return true;
    });
}

RoadId CityEditor::AddRoad(NodeId a, NodeId b, int lanes, bool oneWay, std::vector<Vec2> via) {
    RoadId id = kNone;
    const bool ok = Apply([&](CityDesc& d) {
        if (a >= d.nodes.size() || b >= d.nodes.size() || a == b) { m_error = "road needs two distinct existing nodes"; return false; }
        for (const RoadDesc& r : d.roads)
            if ((r.a == a && r.b == b) || (r.a == b && r.b == a)) { m_error = "a road between these nodes already exists"; return false; }
        RoadDesc r;
        r.a = a;
        r.b = b;
        r.lanesPerDir = lanes;
        r.oneWay = oneWay;
        r.via = std::move(via);
        d.roads.push_back(r);
        id = static_cast<RoadId>(d.roads.size() - 1);
        return true;
    });
    return ok ? id : kNone;
}

RoadId CityEditor::PlaceRoad(Vec2 from, Vec2 to, int lanes, float snap) {
    // snapshot so a rejected road leaves desc, history and revision exactly as they were
    const CityDesc descBefore = m_desc;
    const std::vector<CityDesc> undoBefore = m_undo, redoBefore = m_redo;
    const uint64_t revBefore = m_revision;
    const NodeId a = AddNode(from, snap), b = AddNode(to, snap);
    const RoadId r = AddRoad(a, b, lanes);
    if (r == kNone) {
        const std::string err = m_error;
        m_desc = descBefore;
        m_undo = undoBefore;
        m_redo = redoBefore;
        m_revision = revBefore;
        m_error = err;
    }
    return r;
}

bool CityEditor::DeleteRoad(RoadId r) {
    return Apply([&](CityDesc& d) {
        if (r >= d.roads.size()) return false;
        d.roads.erase(d.roads.begin() + r);
        std::vector<ParkingDesc> pk;
        for (ParkingDesc p : d.parking) {
            if (p.road == r) continue;
            if (p.road > r) --p.road;
            pk.push_back(p);
        }
        d.parking = pk;
        std::vector<CrossingDesc> cr;
        for (CrossingDesc c : d.crossings) {
            if (c.road == r) continue;
            if (c.road > r) --c.road;
            cr.push_back(c);
        }
        d.crossings = cr;
        return !d.roads.empty() || (m_error = "a city needs at least one road", false);
    });
}

bool CityEditor::SetRoadLanes(RoadId r, int lanes) { return Apply([&](CityDesc& d) { if (r >= d.roads.size()) return false; d.roads[r].lanesPerDir = lanes; return true; }); }
bool CityEditor::SetRoadSpeed(RoadId r, float v) { return Apply([&](CityDesc& d) { if (r >= d.roads.size()) return false; d.roads[r].speedLimit = v; return true; }); }
bool CityEditor::SetRoadOneWay(RoadId r, bool ow) {
    return Apply([&](CityDesc& d) {
        if (r >= d.roads.size()) return false;
        d.roads[r].oneWay = ow;
        if (ow) {
            std::vector<ParkingDesc> pk;
            for (ParkingDesc p : d.parking)
                if (!(p.road == r && p.side == -1)) pk.push_back(p);
            d.parking = pk;
        }
        return true;
    });
}
bool CityEditor::SetRoadCurve(RoadId r, std::vector<Vec2> via) { return Apply([&](CityDesc& d) { if (r >= d.roads.size()) return false; d.roads[r].via = std::move(via); return true; }); }

NodeId CityEditor::SplitRoad(RoadId r, float t) {
    NodeId created = kNone;
    const bool ok = Apply([&](CityDesc& d) {
        if (r >= d.roads.size() || !d.roads[r].via.empty()) { m_error = "only straight roads can be split"; return false; }
        const RoadDesc old = d.roads[r];
        NodeDesc n;
        n.pos = d.nodes[old.a].pos + (d.nodes[old.b].pos - d.nodes[old.a].pos) * std::clamp(t, 0.1f, 0.9f);
        d.nodes.push_back(n);
        created = static_cast<NodeId>(d.nodes.size() - 1);
        d.roads[r].b = created;
        RoadDesc second = old;
        second.a = created;
        d.roads.push_back(second);
        const RoadId r2 = static_cast<RoadId>(d.roads.size() - 1);
        const float tt = std::clamp(t, 0.1f, 0.9f);
        for (ParkingDesc& p : d.parking) {
            if (p.road != r) continue;
            if (p.t > tt) { p.road = r2; p.t = (p.t - tt) / (1.0f - tt); }
            else p.t = p.t / tt;
        }
        for (CrossingDesc& c : d.crossings) {
            if (c.road != r) continue;
            if (c.t > tt) { c.road = r2; c.t = (c.t - tt) / (1.0f - tt); }
            else c.t = c.t / tt;
        }
        return true;
    });
    return ok ? created : kNone;
}

bool CityEditor::SetSignal(NodeId n, SignalMode m) { return Apply([&](CityDesc& d) { if (n >= d.nodes.size()) return false; d.nodes[n].signal = m; return true; }); }
bool CityEditor::SetSignalOffset(NodeId n, float s) { return Apply([&](CityDesc& d) { if (n >= d.nodes.size()) return false; d.nodes[n].signalOffset = s; return true; }); }
bool CityEditor::SetSignalTiming(float g, float y, float a) { return Apply([&](CityDesc& d) { d.timing.green = g; d.timing.yellow = y; d.timing.allRed = a; return true; }); }

PoiId CityEditor::AddPoi(Vec2 p, PoiKind kind, bool shelter) {
    PoiId id = kNone;
    const bool ok = Apply([&](CityDesc& d) {
        PoiDesc pd;
        pd.pos = p;
        pd.kind = kind;
        pd.shelter = shelter;
        d.pois.push_back(pd);
        id = static_cast<PoiId>(d.pois.size() - 1);
        return true;
    });
    return ok ? id : kNone;
}
bool CityEditor::MovePoi(PoiId p, Vec2 pos) { return Apply([&](CityDesc& d) { if (p >= d.pois.size()) return false; d.pois[p].pos = pos; return true; }); }
bool CityEditor::SetPoiKind(PoiId p, PoiKind k, bool s) { return Apply([&](CityDesc& d) { if (p >= d.pois.size()) return false; d.pois[p].kind = k; d.pois[p].shelter = s; return true; }); }
bool CityEditor::DeletePoi(PoiId p) { return Apply([&](CityDesc& d) { if (p >= d.pois.size()) return false; d.pois.erase(d.pois.begin() + p); return true; }); }
bool CityEditor::AddParking(RoadId r, int side, float t, float length) {
    return Apply([&](CityDesc& d) {
        if (r >= d.roads.size() || (side != 1 && side != -1)) return false;
        d.parking.push_back({r, side, t, length});
        return true;
    });
}
bool CityEditor::AddCrossing(RoadId r, float t) { return Apply([&](CityDesc& d) { if (r >= d.roads.size()) return false; d.crossings.push_back({r, t}); return true; }); }
bool CityEditor::DeleteCrossing(uint32_t i) { return Apply([&](CityDesc& d) { if (i >= d.crossings.size()) return false; d.crossings.erase(d.crossings.begin() + i); return true; }); }
bool CityEditor::DeleteParking(uint32_t i) { return Apply([&](CityDesc& d) { if (i >= d.parking.size()) return false; d.parking.erase(d.parking.begin() + i); return true; }); }

CityEditor::SpawnPoint CityEditor::ResolveSpawn(Vec2 p, float maxDistance) const {
    SpawnPoint sp;
    RoadNetwork net;
    if (!net.Build(m_desc, nullptr)) return sp;
    float s = 0.0f;
    const LaneId lane = net.NearestLane(p, maxDistance, &s);
    if (lane == kNone || net.Lanes()[lane].connector) return sp;
    sp.lane = lane;
    sp.s = s;
    sp.pos = net.Lanes()[lane].PosAt(s);
    return sp;
}

} // namespace mage::city
