// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/RoadNetwork.h"

#include <algorithm>
#include <queue>

namespace mage::city {

// ---------------------------------------------------------------------------------------------
//  Lane geometry
// ---------------------------------------------------------------------------------------------
Vec2 Lane::PosAt(float s) const {
    if (pts.empty()) return {0, 0};
    s = std::clamp(s, 0.0f, length);
    size_t i = 1;
    while (i + 1 < pts.size() && cum[i] < s) ++i;
    if (pts.size() == 1) return pts[0];
    const float seg = cum[i] - cum[i - 1];
    const float t = seg > 1e-6f ? (s - cum[i - 1]) / seg : 0.0f;
    return pts[i - 1] + (pts[i] - pts[i - 1]) * t;
}

Vec2 Lane::DirAt(float s) const {
    if (pts.size() < 2) return {1, 0};
    s = std::clamp(s, 0.0f, length);
    size_t i = 1;
    while (i + 1 < pts.size() && cum[i] < s) ++i;
    return SafeNormalize(pts[i] - pts[i - 1]);
}

void RoadNetwork::FinishLane(Lane& l) const {
    l.cum.assign(l.pts.size(), 0.0f);
    for (size_t i = 1; i < l.pts.size(); ++i) l.cum[i] = l.cum[i - 1] + glm::distance(l.pts[i - 1], l.pts[i]);
    l.length = l.cum.empty() ? 0.0f : l.cum.back();
}

LaneId RoadNetwork::AddLane(Lane&& l) {
    l.id = static_cast<LaneId>(m_lanes.size());
    FinishLane(l);
    m_lanes.push_back(std::move(l));
    return m_lanes.back().id;
}

static float SegDist(Vec2 p, Vec2 a, Vec2 b, float* tOut = nullptr) {
    const Vec2 ab = b - a;
    const float l2 = Len2(ab);
    const float t = l2 > 1e-9f ? std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    if (tOut) *tOut = t;
    return glm::distance(p, a + ab * t);
}

static bool SegIntersect(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    const float d1 = Cross2(b - a, c - a), d2 = Cross2(b - a, d - a);
    const float d3 = Cross2(d - c, a - c), d4 = Cross2(d - c, b - c);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

static float SegSegDist(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    if (SegIntersect(a, b, c, d)) return 0.0f;
    return std::min({SegDist(a, c, d), SegDist(b, c, d), SegDist(c, a, b), SegDist(d, a, b)});
}

Turn RoadNetwork::ClassifyTurn(Vec2 hin, Vec2 hout) const {
    const float ang = std::atan2(Cross2(hin, hout), glm::dot(hin, hout));
    constexpr float kStraight = 0.61f; // ~35 degrees
    if (std::fabs(ang) < kStraight) return Turn::Straight;
    return ang > 0.0f ? Turn::Left : Turn::Right;
}

// ---------------------------------------------------------------------------------------------
//  Build
// ---------------------------------------------------------------------------------------------
bool RoadNetwork::Build(const CityDesc& desc, std::string* error) {
    *this = RoadNetwork();
    std::string err;
    if (!ValidateCityDesc(desc, &err)) {
        if (error) *error = err;
        return false;
    }
    m_original = desc;
    m_desc = ExpandCurves(desc);
    BuildNodes();
    BuildRoads();
    if (m_buildError.empty()) {
        BuildCrossings();
        BuildConnectors();
        BuildSignalPhases();
        BuildPedGraph();
        BuildParking();
        BuildSpatial();
    }
    if (!m_buildError.empty()) {
        if (error) *error = m_buildError;
        return false;
    }
    return true;
}

void RoadNetwork::BuildNodes() {
    m_nodes.resize(m_desc.nodes.size());
    m_roads.resize(m_desc.roads.size());
    Vec2 lo(1e30f), hi(-1e30f);
    for (size_t i = 0; i < m_nodes.size(); ++i) {
        m_nodes[i].d = m_desc.nodes[i];
        lo = glm::min(lo, m_desc.nodes[i].pos);
        hi = glm::max(hi, m_desc.nodes[i].pos);
    }
    m_bmin = lo;
    m_bmax = hi;
    for (size_t i = 0; i < m_roads.size(); ++i) {
        Road& r = m_roads[i];
        r.d = m_desc.roads[i];
        r.a = m_nodes[r.d.a].d.pos;
        r.b = m_nodes[r.d.b].d.pos;
        r.length = glm::distance(r.a, r.b);
        r.dir = SafeNormalize(r.b - r.a);
        r.halfWidth = r.d.lanesPerDir * r.d.laneWidth;
        m_maxSpeed = std::max(m_maxSpeed, r.d.speedLimit);
        m_nodes[r.d.a].roads.push_back(static_cast<RoadId>(i));
        m_nodes[r.d.a].roadEnd.push_back(0);
        m_nodes[r.d.b].roads.push_back(static_cast<RoadId>(i));
        m_nodes[r.d.b].roadEnd.push_back(1);
    }
    for (size_t ni = 0; ni < m_nodes.size(); ++ni) {
        Node& n = m_nodes[ni];
        // sort incident roads ccw by outward heading
        std::vector<size_t> idx(n.roads.size());
        for (size_t k = 0; k < idx.size(); ++k) idx[k] = k;
        auto outDir = [&](size_t k) { return n.roadEnd[k] == 0 ? m_roads[n.roads[k]].dir : -m_roads[n.roads[k]].dir; };
        std::sort(idx.begin(), idx.end(), [&](size_t x, size_t y) {
            const Vec2 a = outDir(x), b = outDir(y);
            return std::atan2(a.y, a.x) < std::atan2(b.y, b.x);
        });
        std::vector<RoadId> roads;
        std::vector<uint8_t> ends;
        for (size_t k : idx) {
            roads.push_back(n.roads[k]);
            ends.push_back(n.roadEnd[k]);
        }
        n.roads = roads;
        n.roadEnd = ends;
        n.roadPhase.assign(n.roads.size(), -1);
        const size_t deg = n.roads.size();
        float maxHalf = 0.0f;
        for (RoadId r : n.roads) maxHalf = std::max(maxHalf, m_roads[r].halfWidth);
        n.setback = n.d.bend && deg == 2 ? 0.8f : (deg >= 2 ? maxHalf * 1.3f + 2.0f + kCrossingWidth + 1.0f : 6.0f);
        n.signalized = n.d.bend ? false : n.d.signal == SignalMode::On ? deg >= 2 : (n.d.signal == SignalMode::Auto ? deg >= 3 : false);
    }
}

void RoadNetwork::BuildRoads() {
    for (size_t i = 0; i < m_roads.size(); ++i) {
        Road& r = m_roads[i];
        r.setback[0] = m_nodes[r.d.a].setback;
        r.setback[1] = m_nodes[r.d.b].setback;
        if (r.length < r.setback[0] + r.setback[1] + 6.0f) {
            m_buildError = "road " + std::to_string(i) + " is too short for the intersections at its ends";
            return;
        }
        const Vec2 right = RightOf(r.dir);
        const int n = r.d.lanesPerDir;
        for (int dir = 0; dir < 2; ++dir) {
            if (!r.Exists(dir)) continue;
            for (int li = 0; li < n; ++li) {
                const float off = (static_cast<float>(n - li) - 0.5f) * r.d.laneWidth;
                Lane l;
                l.road = static_cast<RoadId>(i);
                l.dir = static_cast<uint8_t>(dir);
                l.index = li;
                l.width = r.d.laneWidth;
                l.speedLimit = r.d.speedLimit;
                if (dir == 0) {
                    l.fromNode = r.d.a;
                    l.toNode = r.d.b;
                    l.pts = {r.a + r.dir * r.setback[0] + right * off, r.b - r.dir * r.setback[1] + right * off};
                } else {
                    l.fromNode = r.d.b;
                    l.toNode = r.d.a;
                    l.pts = {r.b - r.dir * r.setback[1] - right * off, r.a + r.dir * r.setback[0] - right * off};
                }
                r.lanes[dir].push_back(AddLane(std::move(l)));
            }
        }
    }
}

void RoadNetwork::BuildCrossings() {
    // node-end crossings (only where roads meet)
    for (size_t ni = 0; ni < m_nodes.size(); ++ni) {
        const Node& n = m_nodes[ni];
        if (n.roads.size() < 2 || n.d.bend) continue; // bends are smooth joins: no crossing
        for (size_t k = 0; k < n.roads.size(); ++k) {
            Road& r = m_roads[n.roads[k]];
            const int end = n.roadEnd[k];
            Crossing c;
            c.id = static_cast<CrossingId>(m_crossings.size());
            c.road = n.roads[k];
            c.node = static_cast<NodeId>(ni);
            c.end = end;
            c.width = kCrossingWidth;
            const float dc = n.setback - 0.5f - kCrossingWidth * 0.5f;
            c.roadDist = end == 0 ? dc : r.length - dc;
            c.center = r.a + r.dir * c.roadDist;
            c.span = 2.0f * r.halfWidth;
            r.endCrossing[end] = c.id;
            m_crossings.push_back(c);
        }
    }
    // mid-block crossings
    for (const CrossingDesc& cd : m_desc.crossings) {
        Road& r = m_roads[cd.road];
        const float lo = r.setback[0] + kCrossingWidth * 0.5f + 1.5f;
        const float hi = r.length - r.setback[1] - kCrossingWidth * 0.5f - 1.5f;
        if (hi <= lo) continue;
        Crossing c;
        c.id = static_cast<CrossingId>(m_crossings.size());
        c.road = cd.road;
        c.end = 2;
        c.width = kCrossingWidth;
        c.roadDist = std::clamp(cd.t * r.length, lo, hi);
        c.center = r.a + r.dir * c.roadDist;
        c.span = 2.0f * r.halfWidth;
        for (int dir = 0; dir < 2; ++dir) {
            if (!r.Exists(dir)) continue;
            for (LaneId lid : r.lanes[dir]) {
                const float s = dir == 0 ? c.roadDist - r.setback[0] : (r.length - c.roadDist) - r.setback[1];
                m_lanes[lid].zones.push_back({c.id, s - kCrossingWidth * 0.5f, s + kCrossingWidth * 0.5f});
                c.lanes.push_back(lid);
            }
        }
        m_crossings.push_back(c);
    }
}

void RoadNetwork::BuildConnectors() {
    for (size_t ni = 0; ni < m_nodes.size(); ++ni) {
        Node& n = m_nodes[ni];
        std::vector<LaneId> ins, outs;
        for (const Lane& l : m_lanes) {
            if (l.connector) continue;
            if (l.toNode == ni) ins.push_back(l.id);
            if (l.fromNode == ni) outs.push_back(l.id);
        }
        for (LaneId li : ins) {
            for (LaneId lo : outs) {
                const Lane in = m_lanes[li];
                const Lane out = m_lanes[lo];
                const bool sameRoad = in.road == out.road;
                if (sameRoad && n.roads.size() != 1) continue;
                const Vec2 hin = in.DirAt(in.length), hout = out.DirAt(0.0f);
                const int nOut = m_roads[out.road].d.lanesPerDir;
                Turn turn = sameRoad ? Turn::UTurn : ClassifyTurn(hin, hout);
                if (turn == Turn::Right && out.index != 0) continue;
                if (turn == Turn::Left && out.index != nOut - 1) continue;
                if (turn == Turn::UTurn && out.index != in.index) continue;
                Lane c;
                c.connector = true;
                c.node = static_cast<NodeId>(ni);
                c.fromNode = c.toNode = static_cast<NodeId>(ni);
                c.inLane = li;
                c.outLane = lo;
                c.turn = turn;
                c.width = std::min(in.width, out.width);
                const Vec2 p0 = in.pts.back(), p2 = out.pts.front();
                Vec2 p1 = (p0 + p2) * 0.5f;
                const float denom = Cross2(hin, hout);
                if (std::fabs(denom) > 0.05f) {
                    const float t = Cross2(p2 - p0, hout) / denom; // p0 + hin*t on the out tangent line
                    const float dist = glm::distance(p0, p2);
                    if (t > 0.0f && t < dist * 2.5f) p1 = p0 + hin * t;
                } else if (turn == Turn::UTurn) {
                    p1 = (p0 + p2) * 0.5f + hin * 6.0f;
                }
                if (turn == Turn::UTurn) p1 = (p0 + p2) * 0.5f + hin * 6.0f;
                constexpr int kSamples = 10;
                for (int k = 0; k <= kSamples; ++k) {
                    const float t = static_cast<float>(k) / kSamples, u = 1.0f - t;
                    c.pts.push_back(p0 * (u * u) + p1 * (2.0f * u * t) + p2 * (t * t));
                }
                switch (turn) {
                case Turn::Straight: c.priority = 2; c.speedLimit = std::min(in.speedLimit, out.speedLimit); break;
                case Turn::Right: c.priority = 1; c.speedLimit = 5.0f; break;
                case Turn::Left: c.priority = 0; c.speedLimit = 5.5f; break;
                case Turn::UTurn: c.priority = 0; c.speedLimit = 3.5f; break;
                }
                const Road& ri = m_roads[in.road];
                const Road& ro = m_roads[out.road];
                const int endIn = ri.d.a == ni ? 0 : 1, endOut = ro.d.a == ni ? 0 : 1;
                if (ri.endCrossing[endIn] != kNone) c.crossings.push_back(ri.endCrossing[endIn]);
                if (ro.endCrossing[endOut] != kNone && ro.endCrossing[endOut] != ri.endCrossing[endIn]) c.crossings.push_back(ro.endCrossing[endOut]);
                const LaneId cid = AddLane(std::move(c));
                m_lanes[li].next.push_back(cid);
                m_lanes[cid].next.push_back(lo);
                n.connectors.push_back(cid);
            }
        }
        // conflicts
        for (size_t x = 0; x < n.connectors.size(); ++x) {
            for (size_t y = x + 1; y < n.connectors.size(); ++y) {
                Lane& a = m_lanes[n.connectors[x]];
                Lane& b = m_lanes[n.connectors[y]];
                if (a.inLane == b.inLane) continue;
                bool conflict = a.outLane == b.outLane;
                for (size_t i = 1; i < a.pts.size() && !conflict; ++i)
                    for (size_t j = 1; j < b.pts.size() && !conflict; ++j)
                        if (SegSegDist(a.pts[i - 1], a.pts[i], b.pts[j - 1], b.pts[j]) < 1.9f) conflict = true;
                if (conflict) {
                    a.conflicts.push_back(b.id);
                    b.conflicts.push_back(a.id);
                }
            }
        }
    }
}

void RoadNetwork::BuildSignalPhases() {
    for (size_t ni = 0; ni < m_nodes.size(); ++ni) {
        Node& n = m_nodes[ni];
        if (!n.signalized) continue;
        std::vector<Vec2> axes;
        for (size_t k = 0; k < n.roads.size(); ++k) {
            const Vec2 out = n.roadEnd[k] == 0 ? m_roads[n.roads[k]].dir : -m_roads[n.roads[k]].dir;
            int phase = -1;
            for (size_t p = 0; p < axes.size(); ++p)
                if (std::fabs(Cross2(out, axes[p])) < 0.5f) { phase = static_cast<int>(p); break; }
            if (phase < 0) {
                if (axes.size() < 4) { axes.push_back(out); phase = static_cast<int>(axes.size()) - 1; }
                else {
                    float best = 2.0f;
                    for (size_t p = 0; p < axes.size(); ++p) {
                        const float c = std::fabs(Cross2(out, axes[p]));
                        if (c < best) { best = c; phase = static_cast<int>(p); }
                    }
                }
            }
            n.roadPhase[k] = phase;
        }
        n.phaseCount = static_cast<int>(axes.size());
        for (Lane& l : m_lanes) {
            if (l.connector || l.toNode != ni) continue;
            for (size_t k = 0; k < n.roads.size(); ++k)
                if (n.roads[k] == l.road) l.signalPhase = n.roadPhase[k];
        }
        for (Crossing& c : m_crossings)
            if (c.node == ni)
                for (size_t k = 0; k < n.roads.size(); ++k)
                    if (n.roads[k] == c.road) c.signalPhase = n.roadPhase[k];
    }
    for (Lane& l : m_lanes)
        if (l.connector) l.signalPhase = m_lanes[l.inLane].signalPhase;
}

void RoadNetwork::BuildPedGraph() {
    m_sideVertex.assign(m_roads.size(), {});
    auto addVertex = [&](Vec2 p) {
        m_pedVerts.push_back(p);
        return static_cast<PedVertexId>(m_pedVerts.size() - 1);
    };
    auto addEdge = [&](PedVertexId a, PedVertexId b, CrossingId c, RoadId r) {
        PedEdge e;
        e.a = a;
        e.b = b;
        e.length = glm::distance(m_pedVerts[a], m_pedVerts[b]);
        e.crossing = c;
        e.road = r;
        m_pedEdges.push_back(e);
        return static_cast<uint32_t>(m_pedEdges.size() - 1);
    };
    // node-end side vertices
    for (size_t i = 0; i < m_roads.size(); ++i) {
        const Road& r = m_roads[i];
        const Vec2 right = RightOf(r.dir);
        const float lat = r.halfWidth + r.d.sidewalk * 0.5f;
        for (int end = 0; end < 2; ++end) {
            const Node& n = m_nodes[end == 0 ? r.d.a : r.d.b];
            const float dc = n.d.bend ? 0.0f : n.setback - 0.5f - kCrossingWidth * 0.5f;
            const Vec2 c = end == 0 ? r.a + r.dir * dc : r.b - r.dir * dc;
            m_sideVertex[i][end][0] = addVertex(c + right * lat);
            m_sideVertex[i][end][1] = addVertex(c - right * lat);
        }
    }
    // crossing edges
    for (Crossing& c : m_crossings) {
        const Road& r = m_roads[c.road];
        const Vec2 right = RightOf(r.dir);
        const float lat = r.halfWidth + r.d.sidewalk * 0.5f;
        if (c.end == 2) {
            c.vRight = addVertex(c.center + right * lat);
            c.vLeft = addVertex(c.center - right * lat);
        } else {
            c.vRight = m_sideVertex[c.road][c.end][0];
            c.vLeft = m_sideVertex[c.road][c.end][1];
        }
        c.edge = addEdge(c.vRight, c.vLeft, c.id, c.road);
    }
    // POIs: snap to the nearest road side
    struct Split { float d; PedVertexId v; };
    std::vector<std::array<std::vector<Split>, 2>> splits(m_roads.size());
    for (const Crossing& c : m_crossings)
        if (c.end == 2) {
            splits[c.road][0].push_back({c.roadDist, c.vRight});
            splits[c.road][1].push_back({c.roadDist, c.vLeft});
        }
    m_pois.clear();
    for (const PoiDesc& pd : m_desc.pois) {
        Poi poi;
        poi.pos = pd.pos;
        poi.kind = pd.kind;
        poi.shelter = pd.shelter;
        float best = 1e30f;
        size_t bestRoad = 0;
        float bestT = 0.0f;
        for (size_t i = 0; i < m_roads.size(); ++i) {
            float t = 0.0f;
            const float d = SegDist(pd.pos, m_roads[i].a, m_roads[i].b, &t);
            if (d < best) { best = d; bestRoad = i; bestT = t; }
        }
        const Road& r = m_roads[bestRoad];
        const float d0 = m_nodes[r.d.a].d.bend ? 0.0f : r.setback[0] - 0.5f - kCrossingWidth * 0.5f;
        const float d1 = r.length - (m_nodes[r.d.b].d.bend ? 0.0f : r.setback[1] - 0.5f - kCrossingWidth * 0.5f);
        const Vec2 right = RightOf(r.dir);
        const int side = glm::dot(pd.pos - r.a, right) >= 0.0f ? 0 : 1;
        const float d = std::clamp(bestT * r.length, d0 + 1.0f, d1 - 1.0f);
        const float lat = r.halfWidth + r.d.sidewalk * 0.5f;
        poi.vertex = addVertex(r.a + r.dir * d + right * (side == 0 ? lat : -lat));
        splits[bestRoad][side].push_back({d, poi.vertex});
        m_pois.push_back(poi);
    }
    // sidewalk chains
    for (size_t i = 0; i < m_roads.size(); ++i) {
        const Road& r = m_roads[i];
        const float d0 = m_nodes[r.d.a].d.bend ? 0.0f : r.setback[0] - 0.5f - kCrossingWidth * 0.5f;
        const float d1 = r.length - (m_nodes[r.d.b].d.bend ? 0.0f : r.setback[1] - 0.5f - kCrossingWidth * 0.5f);
        for (int side = 0; side < 2; ++side) {
            std::vector<Split> chain;
            chain.push_back({d0, m_sideVertex[i][0][side]});
            std::vector<Split>& mid = splits[i][side];
            std::sort(mid.begin(), mid.end(), [](const Split& x, const Split& y) { return x.d < y.d; });
            chain.insert(chain.end(), mid.begin(), mid.end());
            chain.push_back({d1, m_sideVertex[i][1][side]});
            for (size_t k = 1; k < chain.size(); ++k)
                if (chain[k].v != chain[k - 1].v) addEdge(chain[k - 1].v, chain[k].v, kNone, static_cast<RoadId>(i));
        }
    }
    // corners around each node: sidewalks wrap around the outside of the intersection (never across
    // the carriageway); crossings are the only way over a road
    for (const Node& n : m_nodes) {
        const size_t deg = n.roads.size();
        const Vec2 npos = n.d.pos;
        for (size_t k = 0; k < deg; ++k) {
            const size_t j = (k + 1) % deg;
            const int leftSide = n.roadEnd[k] == 0 ? 1 : 0;
            const int rightSide = n.roadEnd[j] == 0 ? 0 : 1;
            const PedVertexId vl = m_sideVertex[n.roads[k]][n.roadEnd[k]][leftSide];
            const PedVertexId vr = m_sideVertex[n.roads[j]][n.roadEnd[j]][rightSide];
            const Vec2 outK = n.roadEnd[k] == 0 ? m_roads[n.roads[k]].dir : -m_roads[n.roads[k]].dir;
            const Vec2 outJ = n.roadEnd[j] == 0 ? m_roads[n.roads[j]].dir : -m_roads[n.roads[j]].dir;
            if (deg == 1) {
                const Road& r = m_roads[n.roads[0]];
                const float reach = n.setback - 0.5f - kCrossingWidth * 0.5f + r.d.sidewalk * 0.5f + r.halfWidth * 0.0f;
                const PedVertexId w1 = addVertex(m_pedVerts[vl] - outK * reach);
                const PedVertexId w2 = addVertex(m_pedVerts[vr] - outK * reach);
                addEdge(vl, w1, kNone, kNone);
                addEdge(w1, w2, kNone, kNone);
                addEdge(w2, vr, kNone, kNone);
                continue;
            }
            const float cr = Cross2(outK, outJ);
            if (std::fabs(cr) > 0.25f) {
                // apex = intersection of the two sidewalk centre lines
                const Vec2 p0 = m_pedVerts[vl], p1 = m_pedVerts[vr];
                const float t = Cross2(p1 - p0, outJ) / cr;
                const Vec2 apex = p0 + outK * t;
                if (glm::distance(apex, npos) < 80.0f) {
                    const PedVertexId w = addVertex(apex);
                    addEdge(vl, w, kNone, kNone);
                    addEdge(w, vr, kNone, kNone);
                    continue;
                }
            }
            if (vl != vr) addEdge(vl, vr, kNone, kNone);
        }
    }
    m_pedAdj.assign(m_pedVerts.size(), {});
    for (size_t e = 0; e < m_pedEdges.size(); ++e) {
        m_pedAdj[m_pedEdges[e].a].push_back(static_cast<uint32_t>(e));
        m_pedAdj[m_pedEdges[e].b].push_back(static_cast<uint32_t>(e));
    }
}

void RoadNetwork::BuildParking() {
    for (const ParkingDesc& pd : m_desc.parking) {
        const Road& r = m_roads[pd.road];
        const int dir = pd.side == 1 ? 0 : 1;
        const Lane& lane = m_lanes[r.lanes[dir][0]];
        const float half = pd.length * 0.5f;
        if (lane.length < pd.length + 4.0f) continue;
        ParkingSpot sp;
        sp.id = static_cast<ParkingId>(m_parking.size());
        sp.road = pd.road;
        sp.dir = static_cast<uint8_t>(dir);
        sp.lane = lane.id;
        sp.length = pd.length;
        const float s = dir == 0 ? pd.t * lane.length : (1.0f - pd.t) * lane.length;
        sp.s = std::clamp(s, half + 2.0f, lane.length - half - 2.0f);
        sp.heading = lane.DirAt(sp.s);
        sp.pos = lane.PosAt(sp.s) + RightOf(sp.heading) * (lane.width * 0.5f + 1.2f);
        m_parking.push_back(sp);
    }
}

void RoadNetwork::BuildSpatial() {
    m_laneGrid.Init(m_bmin - Vec2(60.0f), m_bmax + Vec2(60.0f), 32.0f);
    for (const Lane& l : m_lanes)
        for (size_t i = 1; i < l.pts.size(); ++i)
            m_laneGrid.InsertBox(l.id, glm::min(l.pts[i - 1], l.pts[i]), glm::max(l.pts[i - 1], l.pts[i]));
}

void RoadNetwork::LanesNear(Vec2 p, float radius, std::vector<LaneId>& out) const {
    out.clear();
    m_laneGrid.QueryRadius(p, radius, out);
    SpatialGrid::Unique(out);
}

LaneId RoadNetwork::NearestLane(Vec2 p, float maxDist, float* sOut) const {
    std::vector<LaneId> cand;
    LanesNear(p, maxDist, cand);
    float best = maxDist;
    LaneId bestLane = kNone;
    float bestS = 0.0f;
    for (LaneId id : cand) {
        const Lane& l = m_lanes[id];
        for (size_t i = 1; i < l.pts.size(); ++i) {
            float t = 0.0f;
            const float d = SegDist(p, l.pts[i - 1], l.pts[i], &t);
            if (d < best) {
                best = d;
                bestLane = id;
                bestS = l.cum[i - 1] + (l.cum[i] - l.cum[i - 1]) * t;
            }
        }
    }
    if (sOut) *sOut = bestS;
    return bestLane;
}

PedVertexId RoadNetwork::NearestPedVertex(Vec2 p) const {
    PedVertexId best = kNone;
    float bd = 1e30f;
    for (size_t i = 0; i < m_pedVerts.size(); ++i) {
        const float d = Len2(m_pedVerts[i] - p);
        if (d < bd) { bd = d; best = static_cast<PedVertexId>(i); }
    }
    return best;
}

size_t RoadNetwork::RoadLaneCount() const {
    size_t n = 0;
    for (const Lane& l : m_lanes) n += l.connector ? 0 : 1;
    return n;
}
size_t RoadNetwork::ConnectorCount() const { return m_lanes.size() - RoadLaneCount(); }

// ---------------------------------------------------------------------------------------------
//  Routing
// ---------------------------------------------------------------------------------------------
bool RoadNetwork::FindRoute(const RouteQuery& q, std::vector<RoadStep>& steps) const {
    steps.clear();
    if (q.start.road == kNone || q.start.road >= m_roads.size()) return false;
    const size_t nStates = m_roads.size() * 2;
    thread_local std::vector<float> g;
    thread_local std::vector<uint32_t> stamp, parent;
    thread_local uint32_t gen = 0;
    if (g.size() != nStates) { g.assign(nStates, 0.0f); stamp.assign(nStates, 0); parent.assign(nStates, 0); gen = 0; }
    ++gen;
    constexpr uint32_t kSentinel = 0xFFFFFFFEu;
    auto sid = [](RoadStep s) { return s.road * 2u + s.dir; };
    auto fromId = [](uint32_t id) { return RoadStep{id / 2u, static_cast<uint8_t>(id % 2u)}; };
    auto getG = [&](uint32_t id) { return stamp[id] == gen ? g[id] : 1e30f; };
    const float vmax = std::max(m_maxSpeed, 1.0f);
    const Vec2 goalPos = q.goalIsEdge ? m_nodes[StepFromNode(q.goalEdge)].d.pos : m_nodes[q.goalNode].d.pos;
    auto heur = [&](RoadStep s) { return glm::distance(m_nodes[StepToNode(s)].d.pos, goalPos) / vmax; };
    auto edgeCost = [&](RoadStep s) {
        float c = m_roads[s.road].length / m_roads[s.road].d.speedLimit;
        if (q.roadPenalty && s.road < q.roadPenalty->size()) c += (*q.roadPenalty)[s.road];
        return c;
    };
    using QE = std::pair<float, uint32_t>;
    std::priority_queue<QE, std::vector<QE>, std::greater<QE>> open;
    const uint32_t startId = sid(q.start);
    const bool loopStart = q.goalIsEdge && q.forceLoop && q.start == q.goalEdge;

    auto relax = [&](RoadStep from, uint32_t fromId_, float gFrom, bool asStart) {
        const NodeId n = StepToNode(from);
        const Node& node = m_nodes[n];
        for (size_t k = 0; k < node.roads.size(); ++k) {
            const RoadId rid = node.roads[k];
            if (rid == from.road && node.roads.size() != 1) continue;
            const uint8_t dir = m_roads[rid].d.a == n ? 0 : 1;
            if (!m_roads[rid].Exists(dir)) continue;
            const RoadStep nxt{rid, dir};
            float c = gFrom + edgeCost(nxt);
            if (node.signalized) c += 4.0f;
            const Turn t = ClassifyTurn(StepHeading(from), StepHeading(nxt));
            if (t == Turn::Left) c += 3.0f;
            const uint32_t nid = sid(nxt);
            if (c < getG(nid)) {
                g[nid] = c;
                stamp[nid] = gen;
                parent[nid] = asStart ? kSentinel : fromId_;
                open.push({c + heur(nxt), nid});
            }
        }
    };

    if (loopStart) {
        relax(q.start, startId, 0.0f, true);
    } else {
        g[startId] = 0.0f;
        stamp[startId] = gen;
        parent[startId] = kSentinel;
        open.push({heur(q.start), startId});
    }
    uint32_t goalId = kNone;
    size_t guard = 0;
    while (!open.empty() && ++guard < 4'000'000) {
        const auto [f, id] = open.top();
        open.pop();
        const RoadStep cur = fromId(id);
        const float gc = getG(id);
        if (f > gc + heur(cur) + 1e-3f) continue; // stale
        const bool isGoal = q.goalIsEdge ? cur == q.goalEdge : StepToNode(cur) == q.goalNode;
        if (isGoal) { goalId = id; break; }
        relax(cur, id, gc, false);
    }
    if (goalId == kNone) return false;
    std::vector<RoadStep> rev;
    uint32_t cur = goalId;
    for (size_t i = 0; i < nStates + 2; ++i) {
        rev.push_back(fromId(cur));
        if (parent[cur] == kSentinel) break;
        cur = parent[cur];
    }
    std::reverse(rev.begin(), rev.end());
    if (!(rev.front() == q.start)) rev.insert(rev.begin(), q.start);
    steps = std::move(rev);
    return true;
}

bool RoadNetwork::FindPedPath(PedVertexId from, PedVertexId to, std::vector<PedVertexId>& verts, float crossingPenalty) const {
    verts.clear();
    const size_t n = m_pedVerts.size();
    if (from >= n || to >= n) return false;
    if (from == to) { verts.push_back(from); return true; }
    thread_local std::vector<float> g;
    thread_local std::vector<uint32_t> stamp, parent;
    thread_local uint32_t gen = 0;
    if (g.size() != n) { g.assign(n, 0.0f); stamp.assign(n, 0); parent.assign(n, 0); gen = 0; }
    ++gen;
    using QE = std::pair<float, uint32_t>;
    std::priority_queue<QE, std::vector<QE>, std::greater<QE>> open;
    auto getG = [&](uint32_t v) { return stamp[v] == gen ? g[v] : 1e30f; };
    g[from] = 0.0f;
    stamp[from] = gen;
    parent[from] = kNone;
    open.push({glm::distance(m_pedVerts[from], m_pedVerts[to]), from});
    bool found = false;
    while (!open.empty()) {
        const auto [f, v] = open.top();
        open.pop();
        if (v == to) { found = true; break; }
        const float gv = getG(v);
        if (f > gv + glm::distance(m_pedVerts[v], m_pedVerts[to]) + 1e-3f) continue;
        for (uint32_t ei : m_pedAdj[v]) {
            const PedEdge& e = m_pedEdges[ei];
            const uint32_t w = e.a == v ? e.b : e.a;
            const float c = gv + e.length + (e.crossing != kNone ? crossingPenalty : 0.0f);
            if (c < getG(w)) {
                g[w] = c;
                stamp[w] = gen;
                parent[w] = v;
                open.push({c + glm::distance(m_pedVerts[w], m_pedVerts[to]), w});
            }
        }
    }
    if (!found) return false;
    for (uint32_t v = to; v != kNone; v = parent[v]) verts.push_back(v);
    std::reverse(verts.begin(), verts.end());
    return true;
}

} // namespace mage::city
