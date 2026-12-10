// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CityGeometry.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

namespace mage::city {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kSidewalkH = 0.15f;
constexpr float kMarkY = 0.014f;

// ------------------------------------------------------------------ deterministic hashing
uint64_t Mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}
float H(uint64_t seed, uint64_t a, uint64_t b = 0, uint64_t c = 0) {
    const uint64_t h = Mix(seed * 0x9E3779B97F4A7C15ULL ^ Mix(a + 0x1234567ULL) ^ Mix((b + 0x77ULL) * 0x2545F4914F6CDD1DULL) ^ Mix((c + 0x99ULL) * 0x9E3779B1ULL));
    return static_cast<float>(h >> 40) / static_cast<float>(1u << 24);
}

using V3 = glm::vec3;

V3 Col(float r, float g, float b) { return {r, g, b}; }
V3 Jitter(V3 c, float amount, float h) { return glm::clamp(c * (1.0f + (h - 0.5f) * 2.0f * amount), V3(0.0f), V3(1.0f)); }

// ------------------------------------------------------------------ mesh builder
struct Builder {
    float chunkSize = 160.0f;
    std::map<std::pair<int, int>, CityChunk> chunks;

    CityChunk& Chunk(float x, float z) {
        const int cx = static_cast<int>(std::floor(x / chunkSize)), cz = static_cast<int>(std::floor(z / chunkSize));
        CityChunk& c = chunks[{cx, cz}];
        c.cx = cx;
        c.cz = cz;
        return c;
    }
    CityMeshData& Mesh(float x, float z, MaterialClass m) {
        CityChunk& c = Chunk(x, z);
        for (CityMeshData& md : c.meshes)
            if (md.material == m) return md;
        c.meshes.emplace_back();
        c.meshes.back().material = m;
        return c.meshes.back();
    }
    void Collider(float x, float z, const CityCollider& col) { Chunk(x, z).colliders.push_back(col); }

    static uint32_t Vert(CityMeshData& m, V3 p, V3 n, glm::vec2 uv, V3 c) {
        m.vertices.push_back({p, n, uv, c});
        m.boundsMin = glm::min(m.boundsMin, p);
        m.boundsMax = glm::max(m.boundsMax, p);
        return static_cast<uint32_t>(m.vertices.size() - 1);
    }
    // Quad p0..p3 counter-clockwise seen from the front; uv spans the quad (u: p0->p1, v: p0->p3 in metres).
    static void Quad(CityMeshData& m, V3 p0, V3 p1, V3 p2, V3 p3, V3 color, bool uvMetres = true) {
        V3 n = glm::cross(p1 - p0, p3 - p0);
        const float l = glm::length(n);
        n = l > 1e-9f ? n / l : V3(0, 1, 0);
        const float u = uvMetres ? glm::length(p1 - p0) : 1.0f, v = uvMetres ? glm::length(p3 - p0) : 1.0f;
        const uint32_t a = Vert(m, p0, n, {0, 0}, color), b = Vert(m, p1, n, {u, 0}, color), c = Vert(m, p2, n, {u, v}, color), d = Vert(m, p3, n, {0, v}, color);
        m.indices.insert(m.indices.end(), {a, b, c, a, c, d});
    }
    static void Tri(CityMeshData& m, V3 p0, V3 p1, V3 p2, V3 color) {
        V3 n = glm::cross(p1 - p0, p2 - p0);
        const float l = glm::length(n);
        n = l > 1e-9f ? n / l : V3(0, 1, 0);
        const uint32_t a = Vert(m, p0, n, {0, 0}, color), b = Vert(m, p1, n, {1, 0}, color), c = Vert(m, p2, n, {0, 1}, color);
        m.indices.insert(m.indices.end(), {a, b, c});
    }
    // Convex polygon (counter-clockwise from above) at height y with up normal, fan triangulated.
    void FlatPoly(MaterialClass mc, const std::vector<Vec2>& pts, float y, V3 color) {
        if (pts.size() < 3) return;
        Vec2 c(0, 0);
        for (const Vec2& p : pts) c += p;
        c /= static_cast<float>(pts.size());
        CityMeshData& m = Mesh(c.x, c.y, mc);
        std::vector<uint32_t> ids;
        for (const Vec2& p : pts) ids.push_back(Vert(m, {p.x, y, p.y}, {0, 1, 0}, {p.x * 0.25f, p.y * 0.25f}, color));
        for (size_t i = 1; i + 1 < ids.size(); ++i) m.indices.insert(m.indices.end(), {ids[0], ids[i + 1], ids[i]});
    }
    // Rectangle on the ground: centre line start 'a' heading 'dir', along [s0,s1], lateral [l0,l1] (right positive).
    void GroundRect(MaterialClass mc, Vec2 a, Vec2 dir, float s0, float s1, float l0, float l1, float y, V3 color) {
        const Vec2 r = RightOf(dir);
        const Vec2 p00 = a + dir * s0 + r * l0, p01 = a + dir * s0 + r * l1, p11 = a + dir * s1 + r * l1, p10 = a + dir * s1 + r * l0;
        const Vec2 c = (p00 + p11) * 0.5f;
        CityMeshData& m = Mesh(c.x, c.y, mc);
        // winding: counter-clockwise from above (+y normal)
        const uint32_t i0 = Vert(m, {p00.x, y, p00.y}, {0, 1, 0}, {0, 0}, color), i1 = Vert(m, {p01.x, y, p01.y}, {0, 1, 0}, {l1 - l0, 0}, color),
                       i2 = Vert(m, {p11.x, y, p11.y}, {0, 1, 0}, {l1 - l0, s1 - s0}, color), i3 = Vert(m, {p10.x, y, p10.y}, {0, 1, 0}, {0, s1 - s0}, color);
        // p00,p01 differ along +right, p10 along +dir; up = dir x right (in xz) -> check orientation at runtime
        const V3 e1(p01.x - p00.x, 0, p01.y - p00.y), e2(p10.x - p00.x, 0, p10.y - p00.y);
        if (glm::cross(e1, e2).y > 0.0f) m.indices.insert(m.indices.end(), {i0, i1, i2, i0, i2, i3});
        else m.indices.insert(m.indices.end(), {i0, i2, i1, i0, i3, i2});
    }
    // Oriented box (no bottom face). u axis = (cos yaw..) : yaw rotates +Z toward +X (matches CityWorld).
    void Box(MaterialClass mc, V3 center, V3 half, float yaw, V3 color, bool top = true) {
        const float s = std::sin(yaw), c = std::cos(yaw);
        const V3 fz(s, 0, c), fx(c, 0, -s); // local +Z / +X in world
        auto P = [&](float lx, float ly, float lz) { return center + fx * (lx * half.x) + V3(0, ly * half.y, 0) + fz * (lz * half.z); };
        CityMeshData& m = Mesh(center.x, center.z, mc);
        Quad(m, P(-1, -1, 1), P(1, -1, 1), P(1, 1, 1), P(-1, 1, 1), color);     // +Z
        Quad(m, P(1, -1, -1), P(-1, -1, -1), P(-1, 1, -1), P(1, 1, -1), color); // -Z
        Quad(m, P(1, -1, 1), P(1, -1, -1), P(1, 1, -1), P(1, 1, 1), color);     // +X
        Quad(m, P(-1, -1, -1), P(-1, -1, 1), P(-1, 1, 1), P(-1, 1, -1), color); // -X
        if (top) Quad(m, P(-1, 1, 1), P(1, 1, 1), P(1, 1, -1), P(-1, 1, -1), color);
    }
    void Cylinder(MaterialClass mc, V3 base, float r0, float r1, float h, int seg, V3 color, V3 bendPerHeight = V3(0.0f)) {
        CityMeshData& m = Mesh(base.x, base.z, mc);
        for (int i = 0; i < seg; ++i) {
            const float a0 = 2.0f * kPi * static_cast<float>(i) / seg, a1 = 2.0f * kPi * static_cast<float>(i + 1) / seg;
            const V3 d0(std::sin(a0), 0, std::cos(a0)), d1(std::sin(a1), 0, std::cos(a1));
            const V3 top = base + V3(0, h, 0) + bendPerHeight * h;
            const V3 p0 = base + d0 * r0, p1 = base + d1 * r0, p2 = top + d1 * r1, p3 = top + d0 * r1;
            const V3 nm = glm::normalize(d0 + d1);
            const uint32_t a = Vert(m, p0, d0, {0, 0}, color), b = Vert(m, p1, d1, {1, 0}, color), c = Vert(m, p2, d1, {1, 1}, color), d = Vert(m, p3, d0, {0, 1}, color);
            (void)nm;
            m.indices.insert(m.indices.end(), {a, d, c, a, c, b});
        }
    }
    // Low-poly ellipsoid (foliage blobs, coconuts).
    void Blob(MaterialClass mc, V3 centre, V3 radii, V3 color, int seg = 8, int rings = 4, float jitterSeed = 0.0f) {
        CityMeshData& m = Mesh(centre.x, centre.z, mc);
        std::vector<uint32_t> ids;
        for (int r = 0; r <= rings; ++r) {
            const float v = kPi * static_cast<float>(r) / rings;
            for (int s = 0; s < seg; ++s) {
                const float u = 2.0f * kPi * static_cast<float>(s) / seg;
                V3 n(std::sin(v) * std::sin(u), std::cos(v), std::sin(v) * std::cos(u));
                const float j = 1.0f + 0.12f * (H(static_cast<uint64_t>(jitterSeed * 1000.0f) + 7, r, s) - 0.5f);
                const V3 p = centre + n * radii * j;
                ids.push_back(Vert(m, p, n, {u, v}, Jitter(color, 0.12f, H(static_cast<uint64_t>(jitterSeed * 977.0f) + 3, r, s))));
            }
        }
        for (int r = 0; r < rings; ++r)
            for (int s = 0; s < seg; ++s) {
                const uint32_t a = ids[r * seg + s], b = ids[r * seg + (s + 1) % seg], c = ids[(r + 1) * seg + (s + 1) % seg], d = ids[(r + 1) * seg + s];
                m.indices.insert(m.indices.end(), {a, c, b, a, d, c});
            }
    }
};

// ------------------------------------------------------------------ geometry helpers
struct Obb2 {
    Vec2 c{0, 0};
    Vec2 ax{1, 0}, ay{0, 1};
    float hx = 1, hy = 1;
};
bool Overlap(const Obb2& a, const Obb2& b, float margin) {
    const Vec2 axes[4] = {a.ax, a.ay, b.ax, b.ay};
    for (const Vec2& n : axes) {
        const float ra = a.hx * std::fabs(glm::dot(a.ax, n)) + a.hy * std::fabs(glm::dot(a.ay, n));
        const float rb = b.hx * std::fabs(glm::dot(b.ax, n)) + b.hy * std::fabs(glm::dot(b.ay, n));
        if (std::fabs(glm::dot(b.c - a.c, n)) > ra + rb + margin) return false;
    }
    return true;
}
float SegDistance(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 ab = b - a;
    const float l2 = Len2(ab);
    const float t = l2 > 1e-9f ? std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    return std::sqrt(Len2(p - (a + ab * t)));
}
bool InRect(Vec2 p, const DistrictDesc::Rect& r, float margin = 0.0f) {
    return p.x >= r.min.x - margin && p.x <= r.max.x + margin && p.y >= r.min.y - margin && p.y <= r.max.y + margin;
}
bool InAny(Vec2 p, const std::vector<DistrictDesc::Rect>& v, float margin = 0.0f) {
    for (const auto& r : v)
        if (InRect(p, r, margin)) return true;
    return false;
}
Vec2 Rot(Vec2 v, float yaw) { // sim-plane vector from yaw (0 faces +y of the sim plane == world +Z)
    return {v.x * std::cos(yaw) + v.y * std::sin(yaw), -v.x * std::sin(yaw) + v.y * std::cos(yaw)};
}
float YawOfDir(Vec2 d) { return std::atan2(d.x, d.y); }

// ------------------------------------------------------------------ the generator
class Generator {
public:
    Generator(const RoadNetwork& net, const DistrictDesc& dd) : m_net(net), m_dd(dd) { m_b.chunkSize = dd.chunkSize; }

    CityGeometry Run() {
        Ground();
        for (RoadId r = 0; r < m_net.Roads().size(); ++r) RoadSurface(r);
        for (NodeId n = 0; n < m_net.Nodes().size(); ++n) Intersection(n);
        for (RoadId r = 0; r < m_net.Roads().size(); ++r) Markings(r);
        Crosswalks();
        ParkingStalls();
        for (RoadId r = 0; r < m_net.Roads().size(); ++r) Buildings(r);
        Parks();
        for (RoadId r = 0; r < m_net.Roads().size(); ++r) StreetProps(r);
        BusShelters();
        SignalPoles();
        Finish();
        return std::move(m_out);
    }

private:
    const RoadNetwork& m_net;
    const DistrictDesc& m_dd;
    Builder m_b;
    CityGeometry m_out;
    std::vector<Obb2> m_placed;
    std::vector<std::array<Vec2, 2>> m_lampPos; // lamp positions per placement (avoid trees)
    std::vector<Vec2> m_propPts;

    const V3 kAsphalt = Col(0.12f, 0.12f, 0.13f), kSidewalk = Col(0.46f, 0.45f, 0.42f), kKerb = Col(0.36f, 0.35f, 0.33f);
    const V3 kWhite = Col(0.92f, 0.92f, 0.9f), kYellow = Col(0.95f, 0.72f, 0.1f);

    // ---- ground ---------------------------------------------------------------------------------
    void Ground() {
        const float half = m_dd.groundSize, tile = std::max(16.0f, m_dd.groundSize / 28.0f);
        const int n = static_cast<int>(std::ceil(half * 2.0f / tile));
        const Vec2 origin = (m_net.BoundsMin() + m_net.BoundsMax()) * 0.5f - Vec2(half, half);
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                const Vec2 lo = origin + Vec2(i * tile, j * tile), hi = lo + Vec2(tile, tile), c = (lo + hi) * 0.5f;
                if (InAny(c, m_dd.water)) continue;
                V3 col = Col(0.40f, 0.42f, 0.36f);
                MaterialClass mc = MaterialClass::Concrete;
                if (InAny(c, m_dd.sand)) { col = Col(0.82f, 0.74f, 0.55f); mc = MaterialClass::Sand; }
                else if (InAny(c, m_dd.parks)) { col = Col(0.22f, 0.45f, 0.18f); mc = MaterialClass::Foliage; }
                else if (InAny(c, m_dd.plazas)) { col = Col(0.7f, 0.66f, 0.6f); }
                else col = Jitter(Col(0.46f, 0.45f, 0.41f), 0.06f, H(m_dd.seed, i, j));
                m_b.FlatPoly(mc, {lo, {hi.x, lo.y}, hi, {lo.x, hi.y}}, -0.03f, col);
            }
        for (const auto& w : m_dd.water) {
            m_b.FlatPoly(MaterialClass::Water, {w.min, {w.max.x, w.min.y}, w.max, {w.min.x, w.max.y}}, -0.35f, Col(0.05f, 0.25f, 0.32f));
            const Vec2 c = (w.min + w.max) * 0.5f;
            CityCollider col;
            col.kind = CityCollider::Kind::Water;
            col.center = {c.x, -2.0f, c.y};
            col.halfExtents = {(w.max.x - w.min.x) * 0.5f, 1.65f, (w.max.y - w.min.y) * 0.5f};
            m_b.Collider(c.x, c.y, col);
        }
    }

    // ---- roads, intersections, sidewalks -----------------------------------------------------------------
    void RoadSurface(RoadId ri) {
        const Road& r = m_net.Roads()[ri];
        const float s0 = m_net.Nodes()[r.d.a].setback, s1 = r.length - m_net.Nodes()[r.d.b].setback;
        if (s1 <= s0) return;
        const float hw = r.halfWidth, sw = r.d.sidewalk;
        m_b.GroundRect(MaterialClass::Asphalt, r.a, r.dir, s0, s1, -hw, hw, 0.0f, kAsphalt);
        for (int side = 0; side < 2; ++side) {
            const float sg = side == 0 ? 1.0f : -1.0f;
            const float l0 = sg > 0 ? hw : -(hw + sw), l1 = sg > 0 ? hw + sw : -hw;
            m_b.GroundRect(MaterialClass::Concrete, r.a, r.dir, s0, s1, l0, l1, kSidewalkH, kSidewalk);
            // kerb face along the carriageway edge
            const Vec2 right = RightOf(r.dir);
            const Vec2 p0 = r.a + r.dir * s0 + right * (sg * hw), p1 = r.a + r.dir * s1 + right * (sg * hw);
            CityMeshData& m = m_b.Mesh((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f, MaterialClass::Concrete);
            const V3 a0(p0.x, 0, p0.y), a1(p1.x, 0, p1.y), b0(p0.x, kSidewalkH, p0.y), b1(p1.x, kSidewalkH, p1.y);
            if (sg > 0) Builder::Quad(m, a1, a0, b0, b1, kKerb); // faces the carriageway (-right)
            else Builder::Quad(m, a0, a1, b1, b0, kKerb);
        }
    }

    void Intersection(NodeId ni) {
        const Node& n = m_net.Nodes()[ni];
        const size_t deg = n.roads.size();
        if (deg == 0) return;
        const Vec2 np = n.d.pos;
        struct Arm { Vec2 out, right, edgeR, edgeL, outerR, outerL; float hw, sw; };
        std::vector<Arm> arms;
        for (size_t k = 0; k < deg; ++k) {
            const Road& r = m_net.Roads()[n.roads[k]];
            Arm a;
            a.out = n.roadEnd[k] == 0 ? r.dir : -r.dir;
            a.right = RightOf(a.out);
            a.hw = r.halfWidth;
            a.sw = r.d.sidewalk;
            const Vec2 base = np + a.out * n.setback;
            a.edgeR = base + a.right * a.hw;
            a.edgeL = base - a.right * a.hw;
            a.outerR = base + a.right * (a.hw + a.sw);
            a.outerL = base - a.right * (a.hw + a.sw);
            arms.push_back(a);
        }
        // carriageway fan: arms are sorted ccw, so right edge first, then left edge of each arm
        // (looking outward, "right" is clockwise => the previous neighbour side).
        std::vector<Vec2> poly;
        for (const Arm& a : arms) {
            poly.push_back(a.edgeR);
            poly.push_back(a.edgeL);
        }
        if (deg == 1) { // dead end: round-ish cap behind the node
            const Arm& a = arms[0];
            const Vec2 back = np - a.out * a.hw;
            poly.clear();
            poly.push_back(a.edgeR);
            poly.push_back(a.edgeL);
            poly.push_back(np - a.right * a.hw);
            poly.push_back(back - a.right * a.hw * 0.4f);
            poly.push_back(back + a.right * a.hw * 0.4f);
            poly.push_back(np + a.right * a.hw);
            // order: edgeR (right), ... must be ccw from above; build and normalise winding below
        }
        FlatPolyAutoWind(MaterialClass::Asphalt, poly, 0.0f, kAsphalt, np);
        // corner sidewalk patches between consecutive arms
        for (size_t k = 0; k < deg; ++k) {
            const size_t j = (k + 1) % deg;
            if (deg == 1) break;
            const Arm& ak = arms[k];
            const Arm& aj = arms[j];
            // between arm k (its left side) and arm j (its right side)
            const Vec2 kIn = ak.edgeL, kOut = ak.outerL, jIn = aj.edgeR, jOut = aj.outerR;
            const float cr = Cross2(ak.out, aj.out);
            std::vector<Vec2> patch;
            Vec2 apex;
            bool haveApex = false;
            if (std::fabs(cr) > 0.25f && cr > 0.0f) {
                // intersect the two outer lines: kOut + ak.out * t = jOut + aj.out * u
                const float t = Cross2(jOut - kOut, aj.out) / Cross2(ak.out, aj.out);
                apex = kOut + ak.out * t;
                haveApex = std::isfinite(apex.x) && std::isfinite(apex.y) && glm::distance(apex, np) < 40.0f;
            }
            if (haveApex) patch = {kIn, kOut, apex, jOut, jIn};
            else patch = {kIn, kOut, jOut, jIn};
            FlatPolyAutoWind(MaterialClass::Concrete, patch, kSidewalkH, kSidewalk, (kIn + jIn) * 0.5f);
            // kerb face along the fillet edge kIn -> jIn
            CityMeshData& m = m_b.Mesh(kIn.x, kIn.y, MaterialClass::Concrete);
            const V3 a0(kIn.x, 0, kIn.y), a1(jIn.x, 0, jIn.y), b0(kIn.x, kSidewalkH, kIn.y), b1(jIn.x, kSidewalkH, jIn.y);
            const V3 nrm = glm::cross(a1 - a0, b0 - a0);
            const V3 toNode = V3(np.x - kIn.x, 0, np.y - kIn.y);
            if (glm::dot(nrm, toNode) > 0.0f) Builder::Quad(m, a0, a1, b1, b0, kKerb);
            else Builder::Quad(m, a1, a0, b0, b1, kKerb);
        }
    }

    // polygon whose winding is unknown: orient counter-clockwise from above.
    void FlatPolyAutoWind(MaterialClass mc, std::vector<Vec2> pts, float y, V3 color, Vec2 center) {
        if (pts.size() < 3) return;
        // fan from a centre point for star-shaped polygons (intersection) keeps concave fans valid
        float area = 0.0f;
        for (size_t i = 0; i < pts.size(); ++i) {
            const Vec2 a = pts[i], b = pts[(i + 1) % pts.size()];
            area += a.x * b.y - b.x * a.y;
        }
        // in the (x, z) world plane seen from above (+y toward viewer) counter-clockwise is clockwise in (x,z)
        // (x right, z toward viewer-down); FlatPoly emits (0, i+1, i) so pass the list in "positive area" order.
        if (area < 0.0f) std::reverse(pts.begin(), pts.end());
        CityMeshData& m = m_b.Mesh(center.x, center.y, mc);
        std::vector<uint32_t> ids;
        for (const Vec2& p : pts) ids.push_back(Builder::Vert(m, {p.x, y, p.y}, {0, 1, 0}, {p.x * 0.25f, p.y * 0.25f}, color));
        const uint32_t c = Builder::Vert(m, {center.x, y, center.y}, {0, 1, 0}, {center.x * 0.25f, center.y * 0.25f}, color);
        for (size_t i = 0; i < ids.size(); ++i) m.indices.insert(m.indices.end(), {c, ids[(i + 1) % ids.size()], ids[i]});
    }

    // ---- markings ------------------------------------------------------------------------------------------
    void Markings(RoadId ri) {
        const Road& r = m_net.Roads()[ri];
        const float s0 = std::max(r.setback[0], m_net.Nodes()[r.d.a].setback), s1 = r.length - std::max(r.setback[1], m_net.Nodes()[r.d.b].setback);
        if (s1 <= s0 + 2.0f) return;
        const float hw = r.halfWidth, lw = r.d.laneWidth;
        // edge lines
        for (float sg : {-1.0f, 1.0f}) m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, s0, s1, sg * (hw - 0.35f) - 0.06f, sg * (hw - 0.35f) + 0.06f, kMarkY, kWhite);
        if (!r.d.oneWay) {
            m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, s0, s1, -0.18f, -0.06f, kMarkY, kYellow);
            m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, s0, s1, 0.06f, 0.18f, kMarkY, kYellow);
        }
        // dashed lane dividers
        for (int k = 1; k < r.d.lanesPerDir; ++k)
            for (float sg : {-1.0f, 1.0f})
                for (float s = s0 + 1.0f; s + 3.0f < s1; s += 9.0f) m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, s, s + 3.0f, sg * k * lw - 0.06f, sg * k * lw + 0.06f, kMarkY, kWhite);
        // stop lines (approach lanes only), right of the direction of travel
        for (int end = 0; end < 2; ++end) {
            if (m_net.Nodes()[end == 0 ? r.d.a : r.d.b].roads.size() < 2 || m_net.Nodes()[end == 0 ? r.d.a : r.d.b].d.bend) continue;
            const float sd = end == 1 ? r.length - r.setback[1] : r.setback[0];
            const float lo = end == 1 ? 0.0f : -hw, hi = end == 1 ? hw : 0.0f; // approaching b: right half; approaching a: left half
            const float off = end == 1 ? 0.0f : 0.0f;
            (void)off;
            m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, sd - 0.25f, sd + 0.25f, lo + 0.1f, hi - 0.1f, kMarkY, kWhite);
            // straight-ahead lane arrows ahead of the stop line (shaft + stepped head pointing at the junction)
            if (r.d.oneWay || s1 - s0 < 18.0f) continue;
            const float toward = end == 1 ? 1.0f : -1.0f;
            for (int k = 0; k < r.d.lanesPerDir; ++k) {
                const float lc = (end == 1 ? 1.0f : -1.0f) * (static_cast<float>(k) + 0.5f) * lw;
                auto piece = [&](float from, float to, float half) {   // distances behind the stop line
                    const float a = sd - toward * from, b = sd - toward * to;
                    m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, std::min(a, b), std::max(a, b), lc - half, lc + half, kMarkY, kWhite);
                };
                piece(7.0f, 4.9f, 0.09f);
                piece(4.9f, 4.6f, 0.45f);
                piece(4.6f, 4.3f, 0.30f);
                piece(4.3f, 4.0f, 0.15f);
            }
        }
    }

    void Crosswalks() {
        for (const Crossing& c : m_net.Crossings()) {
            const Road& r = m_net.Roads()[c.road];
            const float hw = r.halfWidth;
            const float ca = c.roadDist;
            const float w = c.width;
            for (float l = -hw + 0.55f; l < hw - 0.3f; l += 1.1f) m_b.GroundRect(MaterialClass::Marking, r.a, r.dir, ca - w * 0.5f, ca + w * 0.5f, l, l + 0.55f, kMarkY, kWhite);
            ++m_out.stats.crosswalks;
        }
    }

    void ParkingStalls() {
        for (const ParkingSpot& p : m_net.Parking()) {
            const Vec2 right = RightOf(p.heading);
            // the kerb is on the right of the lane's direction
            for (float e : {-0.5f, 0.5f}) {
                const Vec2 c = p.pos + p.heading * (e * p.length);
                const Vec2 a = c - right * 1.5f; // towards the road centre
                m_b.GroundRect(MaterialClass::Marking, a, right, 0.0f, 3.1f, -0.05f, 0.05f, kMarkY, kWhite);
            }
        }
    }

    // ---- buildings -------------------------------------------------------------------------------------------
    bool ClearOfRoads(const Obb2& o, RoadId skip, float margin) const {
        const Vec2 corners[4] = {o.c + o.ax * o.hx + o.ay * o.hy, o.c + o.ax * o.hx - o.ay * o.hy, o.c - o.ax * o.hx + o.ay * o.hy, o.c - o.ax * o.hx - o.ay * o.hy};
        std::vector<Vec2> pts(std::begin(corners), std::end(corners));
        for (float t = -1.0f; t <= 1.0f; t += 0.5f) {
            pts.push_back(o.c + o.ax * (o.hx * t) + o.ay * o.hy);
            pts.push_back(o.c + o.ax * (o.hx * t) - o.ay * o.hy);
            pts.push_back(o.c + o.ay * (o.hy * t) + o.ax * o.hx);
            pts.push_back(o.c + o.ay * (o.hy * t) - o.ax * o.hx);
        }
        pts.push_back(o.c);
        for (RoadId rj = 0; rj < m_net.Roads().size(); ++rj) {
            if (rj == skip) continue;
            const Road& q = m_net.Roads()[rj];
            if (q.d.group != kNone && q.d.group == m_net.Roads()[skip].d.group) continue; // same curved road
            const float lim = q.halfWidth + q.d.sidewalk + margin;
            for (const Vec2& p : pts)
                if (SegDistance(p, q.a, q.b) < lim) return false;
        }
        // node boxes (intersection corner patches reach beyond the arms)
        for (const Node& nd : m_net.Nodes())
            for (const Vec2& p : pts)
                if (glm::distance(p, nd.d.pos) < nd.setback + 0.3f) return false;
        return true;
    }

    void Buildings(RoadId ri) {
        const Road& r = m_net.Roads()[ri];
        const Vec2 right = RightOf(r.dir);
        const float s0 = std::max(r.setback[0], m_net.Nodes()[r.d.a].setback) + 1.0f, s1 = r.length - std::max(r.setback[1], m_net.Nodes()[r.d.b].setback) - 1.0f;
        for (int side = 0; side < 2; ++side) {
            const float sg = side == 0 ? 1.0f : -1.0f;
            const Vec2 out = right * sg; // away from the road centre
            float s = s0;
            int slot = 0;
            while (s < s1 - 8.0f) {
                const uint64_t key = ri * 1000 + side * 100 + slot;
                ++slot;
                const float hw = r.halfWidth + r.d.sidewalk + 0.25f;
                // lot centre (before depth) for district class
                const Vec2 probe = r.a + r.dir * (s + 8.0f) + out * (hw + 8.0f);
                const float dn = glm::distance(probe, m_dd.downtownCenter) / std::max(1.0f, m_dd.downtownRadius);
                const float hr = H(m_dd.seed, key, 1);
                int style;
                const bool nearSand = NearRect(probe, m_dd.sand, 70.0f);
                if (nearSand && hr < 0.7f) style = 4;
                else if (dn < 0.8f) style = hr < 0.3f ? 1 : (hr < 0.65f ? 0 : 2);
                else if (dn < 1.6f) style = hr < 0.1f ? 3 : (hr < 0.55f ? 0 : 2);
                else style = hr < 0.55f ? 3 : (hr < 0.8f ? 0 : 2);
                float w = style == 1 ? 22.0f + H(m_dd.seed, key, 2) * 10.0f : (style == 3 ? 10.0f + H(m_dd.seed, key, 2) * 5.0f : 13.0f + H(m_dd.seed, key, 2) * 12.0f);
                const float d = style == 1 ? 26.0f : (style == 3 ? 11.0f : (style == 4 ? 19.0f : 17.0f + H(m_dd.seed, key, 3) * 7.0f));
                if (s + w > s1) w = s1 - s;
                if (w < 7.0f) break;
                const float yard = style == 3 ? 4.0f + H(m_dd.seed, key, 4) * 3.0f : 0.0f;
                const Vec2 frontMid = r.a + r.dir * (s + w * 0.5f) + out * (hw + yard);
                const Vec2 centre = frontMid + out * (d * 0.5f);
                Obb2 o;
                o.c = centre;
                o.ax = r.dir;
                o.ay = out;
                o.hx = w * 0.5f;
                o.hy = d * 0.5f;
                bool ok = ClearOfRoads(o, ri, 0.4f) && !InAny(centre, m_dd.water, 6.0f) && !InAny(centre, m_dd.parks, 1.0f) && !InAny(centre, m_dd.plazas, 1.0f);
                // all four corners must be on land
                for (float sx : {-1.0f, 1.0f})
                    for (float sy : {-1.0f, 1.0f})
                        if (InAny(centre + o.ax * (o.hx * sx) + o.ay * (o.hy * sy), m_dd.water, 3.0f)) ok = false;
                if (ok)
                    for (const Obb2& q : m_placed)
                        if (Overlap(o, q, 0.6f)) { ok = false; break; }
                if (ok) {
                    m_placed.push_back(o);
                    AddBuilding(centre, -out, r.dir, w, d, style, dn, key); // facade faces the street
                } else {
                    ++m_out.rejectedBuildings;
                }
                const float gap = style == 3 ? 3.0f + H(m_dd.seed, key, 5) * 4.0f : (dn < 1.0f ? 0.4f : 1.2f + H(m_dd.seed, key, 5) * 2.0f);
                s += w + gap;
            }
        }
    }

    static bool NearRect(Vec2 p, const std::vector<DistrictDesc::Rect>& v, float margin) { return InAny(p, v, margin); }

    // 'front' points from the building to the street, 'along' is the facade direction.
    void AddBuilding(Vec2 centre, Vec2 outward, Vec2 along, float w, float d, int style, float downtown, uint64_t key) {
        const uint64_t seed = m_dd.seed * 31 + key;
        const bool storefront = m_dd.storefronts && (style == 2 || style == 0 || style == 1) && H(seed, 11) < (style == 2 ? 1.0f : 0.55f);
        int floors;
        switch (style) {
        case 1: floors = 8 + static_cast<int>(H(seed, 12) * 14.0f * std::max(0.35f, 1.2f - downtown)); break;
        case 0: floors = 4 + static_cast<int>(H(seed, 12) * 5.0f); break;
        case 2: floors = 2 + static_cast<int>(H(seed, 12) * 3.0f); break;
        case 4: floors = 5 + static_cast<int>(H(seed, 12) * 5.0f); break;
        default: floors = 1 + static_cast<int>(H(seed, 12) * 2.0f); break;
        }
        const float groundH = storefront ? 4.4f : 3.4f, floorH = 3.2f;
        const float height = groundH + (floors - 1) * floorH + (style == 3 ? 0.0f : 0.0f);
        // palette (original: coastal pastels, brick, concrete, glass)
        static const V3 pastel[] = {Col(0.93f, 0.88f, 0.76f), Col(0.95f, 0.78f, 0.72f), Col(0.74f, 0.88f, 0.84f), Col(0.97f, 0.93f, 0.82f), Col(0.84f, 0.72f, 0.62f),
                                    Col(0.66f, 0.78f, 0.90f), Col(0.96f, 0.84f, 0.60f), Col(0.88f, 0.90f, 0.92f)};
        static const V3 brick[] = {Col(0.55f, 0.28f, 0.22f), Col(0.62f, 0.36f, 0.26f), Col(0.45f, 0.30f, 0.27f)};
        V3 wall;
        if (style == 1) wall = Jitter(Col(0.17f, 0.19f, 0.22f), 0.25f, H(seed, 13));
        else if (style == 2 && H(seed, 14) < 0.4f) wall = brick[static_cast<int>(H(seed, 15) * 3) % 3];
        else wall = pastel[static_cast<int>(H(seed, 16) * 8) % 8];
        const float yaw = YawOfDir(outward); // facade normal
        const V3 c3(centre.x, 0.0f, centre.y);
        Builder& b = m_b;
        // local frame: front normal n (world), along a
        const V3 n3(outward.x, 0, outward.y), a3(along.x, 0, along.y);
        const float hx = w * 0.5f, hz = d * 0.5f;
        // building box: yaw such that local +Z == outward
        b.Box(MaterialClass::Paint, c3 + V3(0, height * 0.5f, 0), {hx, height * 0.5f, hz}, yaw, wall);
        // box local +X: fx = (cos yaw, 0, -sin yaw). If the facade direction 'along' is its mirror, extents are symmetric so it does not matter.
        auto at = [&](float lx, float y, float lz) { return c3 + a3 * lx + n3 * lz + V3(0, y, 0); };
        const float sgn = glm::dot(a3, V3(std::cos(yaw), 0, -std::sin(yaw))) >= 0.0f ? 1.0f : -1.0f;
        (void)sgn;
        // roof
        if (style == 3) {
            const V3 roofCol = H(seed, 17) < 0.5f ? Col(0.62f, 0.30f, 0.22f) : Col(0.40f, 0.42f, 0.46f);
            const float rh = 2.6f + H(seed, 18);
            CityMeshData& m = b.Mesh(centre.x, centre.y, MaterialClass::Paint);
            // gable running along 'a3'
            const V3 e0 = at(-hx - 0.4f, height, hz + 0.4f), e1 = at(hx + 0.4f, height, hz + 0.4f), e2 = at(hx + 0.4f, height, -hz - 0.4f), e3 = at(-hx - 0.4f, height, -hz - 0.4f);
            const V3 r0 = at(-hx - 0.4f, height + rh, 0), r1 = at(hx + 0.4f, height + rh, 0);
            Builder::Quad(m, e1, e0, r0, r1, roofCol, false); // front slope (normal +n)
            Builder::Quad(m, e3, e2, r1, r0, roofCol, false); // back slope
            Builder::Tri(m, e0, e3, r0, wall);
            Builder::Tri(m, e2, e1, r1, wall);
            // porch
            b.Box(MaterialClass::Paint, at(0, 0.15f, hz + 1.2f), {hx * 0.3f, 0.15f, 1.2f}, yaw, Col(0.75f, 0.73f, 0.7f));
            b.Box(MaterialClass::Paint, at(0, 2.7f, hz + 1.2f), {hx * 0.3f, 0.08f, 1.3f}, yaw, roofCol);
        } else {
            // parapet + roof clutter
            const V3 coping = Jitter(wall, 0.1f, 0.7f) * 0.9f;
            b.Box(MaterialClass::Paint, at(0, height + 0.45f, hz - 0.15f), {hx, 0.45f, 0.15f}, yaw, coping);
            b.Box(MaterialClass::Paint, at(0, height + 0.45f, -hz + 0.15f), {hx, 0.45f, 0.15f}, yaw, coping);
            b.Box(MaterialClass::Paint, at(hx - 0.15f, height + 0.45f, 0), {0.15f, 0.45f, hz}, yaw, coping);
            b.Box(MaterialClass::Paint, at(-hx + 0.15f, height + 0.45f, 0), {0.15f, 0.45f, hz}, yaw, coping);
            b.Box(MaterialClass::Paint, at(-hx * 0.3f, height + 1.0f, -hz * 0.2f), {std::min(2.5f, hx * 0.3f), 0.8f, std::min(2.0f, hz * 0.3f)}, yaw, Col(0.55f, 0.55f, 0.57f));
            if (style == 1) {
                b.Box(MaterialClass::Paint, at(0, height + 3.0f, 0), {hx * 0.45f, 2.5f, hz * 0.45f}, yaw, Jitter(wall, 0.1f, 0.3f));
                b.Cylinder(MaterialClass::Metal, at(hx * 0.2f, height + 5.5f, 0), 0.12f, 0.05f, 6.0f, 6, Col(0.6f, 0.6f, 0.62f));
            }
        }
        // windows on the front and the two sides
        const bool glassy = style == 1;
        // facade character: every building gets its own detail variant, accent colour and window rhythm
        static const V3 accents[] = {Col(0.18f, 0.40f, 0.30f), Col(0.20f, 0.30f, 0.52f), Col(0.62f, 0.20f, 0.18f), Col(0.90f, 0.88f, 0.82f), Col(0.25f, 0.25f, 0.28f), Col(0.78f, 0.55f, 0.18f)};
        const V3 accent = accents[static_cast<int>(H(seed, 51) * 6) % 6];
        const int variant = glassy ? 0 : static_cast<int>(H(seed, 50) * 5) % 5; // 0 plain, 1 balconies, 2 shutters, 3 awnings, 4 accent pilasters
        const float curtainChance = 0.15f + 0.3f * H(seed, 52);
        const float colW = glassy ? 2.2f : 2.6f + 1.2f * H(seed, 53);
        auto facade = [&](V3 origin, V3 dirAcross, V3 normal, float len, bool front) {
            const int cols = std::max(1, static_cast<int>((len - 1.0f) / colW));
            const float step = len / cols;
            for (int f = (front && storefront ? 1 : 0); f < floors; ++f) {
                const float y0 = (f == 0 ? 1.0f : groundH + (f - 1) * floorH + 0.9f);
                const float wh = glassy ? floorH - 1.0f : 1.7f, ww = glassy ? step - 0.25f : 1.35f;
                for (int c = 0; c < cols; ++c) {
                    const float cx = (c + 0.5f) * step - len * 0.5f;
                    const V3 base = origin + dirAcross * cx + normal * 0.03f;
                    const uint64_t hk = key * 10000 + f * 97 + c;
                    const bool lit = H(seed, hk, 7) < 0.34f;
                    const float tv = 0.75f + 0.5f * H(seed, hk, 11);
                    const V3 tint = (glassy ? Col(0.35f, 0.55f, 0.68f) : Col(0.10f, 0.15f, 0.20f)) * tv;
                    const V3 q0 = base - dirAcross * (ww * 0.5f) + V3(0, y0, 0), q1 = base + dirAcross * (ww * 0.5f) + V3(0, y0, 0);
                    const V3 q2 = q1 + V3(0, wh, 0), q3 = q0 + V3(0, wh, 0);
                    CityMeshData& gm = m_b.Mesh(base.x, base.z, MaterialClass::Glass);
                    Builder::Quad(gm, q0, q1, q2, q3, tint);
                    if (lit) {
                        const V3 off = normal * 0.02f;
                        CityMeshData& em = m_b.Mesh(base.x, base.z, MaterialClass::Emissive);
                        const V3 warm = Jitter(Col(1.0f, 0.78f, 0.45f), 0.25f, H(seed, hk, 9));
                        Builder::Quad(em, q0 + off, q1 + off, q2 + off, q3 + off, warm * (0.22f + 0.28f * H(seed, hk, 10)));
                    }
                    if (!glassy) { // lintel + frame sides + sill
                        const V3 frame = Col(0.82f, 0.81f, 0.78f);
                        const float yw = YawOfDir(Vec2(normal.x, normal.z));
                        b.Box(MaterialClass::Paint, base + V3(0, y0 + wh + 0.09f, 0) + normal * 0.07f, {ww * 0.5f + 0.14f, 0.09f, 0.08f}, yw, frame);
                        b.Box(MaterialClass::Paint, base - dirAcross * (ww * 0.5f + 0.05f) + V3(0, y0 + wh * 0.5f, 0) + normal * 0.05f, {0.05f, wh * 0.5f, 0.05f}, yw, frame);
                        b.Box(MaterialClass::Paint, base + dirAcross * (ww * 0.5f + 0.05f) + V3(0, y0 + wh * 0.5f, 0) + normal * 0.05f, {0.05f, wh * 0.5f, 0.05f}, yw, frame);
                        b.Box(MaterialClass::Paint, base + V3(0, y0 - 0.07f, 0) + normal * 0.08f, {ww * 0.5f + 0.1f, 0.06f, 0.1f}, YawOfDir(Vec2(normal.x, normal.z)), Col(0.86f, 0.85f, 0.82f));
                        // curtains / blinds break up the uniform dark glass (drawn over the top part of the pane)
                        if (!lit && H(seed, hk, 12) < curtainChance) {
                            const float drop = wh * (0.3f + 0.5f * H(seed, hk, 13));
                            const V3 cc = Jitter(Col(0.86f, 0.82f, 0.72f), 0.2f, H(seed, hk, 14));
                            CityMeshData& cm = m_b.Mesh(base.x, base.z, MaterialClass::Paint);
                            const V3 o = normal * 0.045f;
                            Builder::Quad(cm, q0 + V3(0, wh - drop, 0) + o, q1 + V3(0, wh - drop, 0) + o, q2 + o, q3 + o, cc);
                        }
                        const bool upper = f >= 1;
                        if (front && upper && variant == 1 && (c % 2 == 0) && f >= 2) { // balcony with railing
                            const float bw = ww * 0.5f + 0.3f;
                            b.Box(MaterialClass::Paint, base + V3(0, y0 - 0.12f, 0) + normal * 0.6f, {bw, 0.07f, 0.6f}, yw, wall * 0.85f);
                            b.Box(MaterialClass::Metal, base + V3(0, y0 + 0.95f, 0) + normal * 1.17f, {bw, 0.025f, 0.025f}, yw, Col(0.15f, 0.15f, 0.17f));
                            for (int k = -2; k <= 2; ++k)
                                b.Box(MaterialClass::Metal, base + dirAcross * (bw * 0.45f * static_cast<float>(k)) + V3(0, y0 + 0.45f, 0) + normal * 1.17f, {0.02f, 0.47f, 0.02f}, yw, Col(0.15f, 0.15f, 0.17f));
                        }
                        if (upper && variant == 2) // shutters
                            for (float sd : {-1.0f, 1.0f})
                                b.Box(MaterialClass::Paint, base + dirAcross * (sd * (ww * 0.5f + 0.34f)) + V3(0, y0 + wh * 0.5f, 0) + normal * 0.06f, {0.27f, wh * 0.5f, 0.03f}, yw, accent);
                        if (front && upper && variant == 3 && H(seed, hk, 15) < 0.8f) // awning
                            b.Box(MaterialClass::Paint, base + V3(0, y0 + wh + 0.22f, 0) + normal * 0.48f, {ww * 0.5f + 0.15f, 0.04f, 0.46f}, yw, accent);
                        if (front && upper && H(seed, hk, 16) < 0.05f) // air conditioner under the sill
                            b.Box(MaterialClass::Metal, base + V3(0, y0 - 0.38f, 0) + normal * 0.3f, {0.34f, 0.24f, 0.22f}, yw, Col(0.62f, 0.63f, 0.65f));
                    }
                }
            }
        };
        // glass check: normal facing must match the quad winding; Quad uses (p0,p1,p2,p3) with p1-p0 = dirAcross, p3-p0 = up => normal = across x up
        auto frontOrigin = at(0, 0, hz);
        facade(frontOrigin, a3, n3, w, true);
        facade(at(hx, 0, 0), -n3, a3, d, false);
        facade(at(-hx, 0, 0), n3, -a3, d, false);
        // ---- architectural trim: plinth, floor bands, cornice, corner pilasters (towers: mullion fins + spandrels + roof sign)
        if (style != 3) {
            const V3 trimCol = glm::clamp(wall * 1.07f + V3(0.04f), V3(0.0f), V3(1.0f));
            const V3 darkTrim = wall * 0.78f;
            auto band = [&](float y, float out, float t, V3 col) {
                b.Box(MaterialClass::Paint, at(0, y, hz + out * 0.5f), {hx + out, t, out * 0.5f + 0.01f}, yaw, col);
                b.Box(MaterialClass::Paint, at(hx + out * 0.5f, y, 0), {out * 0.5f + 0.01f, t, hz + out}, yaw, col);
                b.Box(MaterialClass::Paint, at(-hx - out * 0.5f, y, 0), {out * 0.5f + 0.01f, t, hz + out}, yaw, col);
            };
            if (!glassy) {
                band(0.35f, 0.1f, 0.35f, darkTrim);                                  // plinth
                for (int f = 1; f < floors; ++f) band(groundH + (f - 1) * floorH - 0.05f + (storefront && f == 1 ? 0.0f : 0.0f), 0.07f, 0.09f, trimCol);
                band(height - 0.12f, 0.32f, 0.2f, trimCol);                          // cornice
                for (float sx : {-1.0f, 1.0f})
                    for (float sz : {-1.0f, 1.0f}) b.Box(MaterialClass::Paint, at(sx * hx, height * 0.5f, sz * hz), {0.28f, height * 0.5f, 0.28f}, yaw, darkTrim);
            } else {
                band(0.5f, 0.12f, 0.5f, Col(0.12f, 0.13f, 0.15f));                     // podium base
                for (int f = 1; f < floors; ++f) band(groundH + (f - 1) * floorH - 0.1f, 0.09f, 0.28f, Col(0.2f, 0.22f, 0.25f)); // spandrels
                const int cols = std::max(1, static_cast<int>((w - 1.0f) / colW));
                for (int c = 0; c <= cols; ++c) {
                    const float cx = -w * 0.5f + w * c / cols;
                    b.Box(MaterialClass::Metal, at(cx, height * 0.5f, hz + 0.07f), {0.07f, height * 0.5f, 0.09f}, yaw, Col(0.16f, 0.17f, 0.19f));
                }
                // illuminated roof sign (original abstract mark: two bars), colour per tower
                static const V3 brand[] = {Col(0.2f, 0.7f, 1.0f), Col(1.0f, 0.5f, 0.2f), Col(0.6f, 1.0f, 0.5f), Col(1.0f, 0.3f, 0.6f)};
                const V3 bc = brand[static_cast<int>(H(seed, 41) * 4) % 4];
                CityMeshData& sm = m_b.Mesh(centre.x, centre.y, MaterialClass::Emissive);
                const float sw = std::min(w * 0.5f, 8.0f);
                const V3 s0 = at(-sw * 0.5f, height - 1.8f, hz + 0.12f), s1 = at(sw * 0.5f, height - 1.8f, hz + 0.12f);
                Builder::Quad(sm, s0, s1, s1 + V3(0, 0.5f, 0), s0 + V3(0, 0.5f, 0), bc * 0.7f);
                Builder::Quad(sm, s0 + V3(0, 0.8f, 0), s1 - a3 * (sw * 0.4f) + V3(0, 0.8f, 0), s1 - a3 * (sw * 0.4f) + V3(0, 1.1f, 0), s0 + V3(0, 1.1f, 0), bc * 0.7f);
            }
        }
        if (variant == 4) { // accent pilasters framing the facade, and a banded top
            for (float sx : {-0.5f, -0.17f, 0.17f, 0.5f})
                b.Box(MaterialClass::Paint, at(sx * (w - 1.0f), height * 0.5f, hz + 0.12f), {0.22f, height * 0.5f, 0.12f}, yaw, accent * 0.9f);
            b.Box(MaterialClass::Paint, at(0, height - 1.0f, hz + 0.06f), {hx, 0.3f, 0.08f}, yaw, accent);
        }
        if (style != 3 && !glassy && H(seed, 60) < 0.4f) { // rooftop water tank on legs
            const V3 tp = at(hx * 0.45f, height + 1.0f, -hz * 0.4f);
            for (float lx : {-0.5f, 0.5f})
                for (float lz : {-0.5f, 0.5f}) b.Box(MaterialClass::Metal, tp + a3 * lx + n3 * lz + V3(0, 0.0f, 0), {0.06f, 0.9f, 0.06f}, yaw, Col(0.3f, 0.3f, 0.32f));
            b.Cylinder(MaterialClass::Paint, tp + V3(0, 0.9f, 0), 0.8f, 0.8f, 1.5f, 10, Col(0.45f, 0.33f, 0.24f));
            b.Cylinder(MaterialClass::Paint, tp + V3(0, 2.4f, 0), 0.82f, 0.05f, 0.5f, 10, Col(0.38f, 0.28f, 0.2f));
        }
        if (glassy && floors > 14) { // stepped crown on the tallest towers
            b.Box(MaterialClass::Paint, at(0, height + 6.4f, 0), {hx * 0.28f, 1.8f, hz * 0.28f}, yaw, Col(0.14f, 0.15f, 0.17f));
        }
        if (storefront) Storefront(at(0, 0, hz), a3, n3, w, groundH, seed, key, wall);
        else {
            // entrance door + canopy
            const V3 door = at(((H(seed, 21) - 0.5f) * (w - 6.0f)), 0, hz + 0.04f);
            CityMeshData& gm = m_b.Mesh(door.x, door.z, MaterialClass::Glass);
            Builder::Quad(gm, door - a3 * 0.8f, door + a3 * 0.8f, door + a3 * 0.8f + V3(0, 2.4f, 0), door - a3 * 0.8f + V3(0, 2.4f, 0), Col(0.12f, 0.17f, 0.2f));
            b.Box(MaterialClass::Paint, door + n3 * 0.7f + V3(0, 2.7f, 0), {1.1f, 0.06f, 0.7f}, yaw, Col(0.3f, 0.3f, 0.32f));
        }
        // collider
        CityCollider col;
        col.kind = CityCollider::Kind::Building;
        col.center = c3 + V3(0, height * 0.5f, 0);
        col.halfExtents = {hx, height * 0.5f, hz};
        col.yaw = yaw;
        // yaw rotates local +Z toward outward; local x is 'along' up to sign (symmetric)
        b.Collider(centre.x, centre.y, col);
        CityBuildingInfo bi;
        bi.center = c3;
        bi.size = {w, d};
        bi.height = height;
        bi.yaw = yaw;
        bi.floors = floors;
        bi.style = style;
        bi.storefront = storefront;
        bi.name = "Building_" + std::to_string(m_out.buildings.size());
        m_out.buildings.push_back(bi);
        ++m_out.stats.buildings;
    }

    void Storefront(V3 origin, V3 a3, V3 n3, float w, float groundH, uint64_t seed, uint64_t key, V3 wall) {
        const float yaw = YawOfDir(Vec2(n3.x, n3.z));
        static const V3 awn[] = {Col(0.80f, 0.15f, 0.15f), Col(0.12f, 0.35f, 0.55f), Col(0.12f, 0.45f, 0.30f), Col(0.90f, 0.62f, 0.10f), Col(0.25f, 0.25f, 0.28f), Col(0.55f, 0.18f, 0.45f)};
        static const V3 sign[] = {Col(1.0f, 0.35f, 0.2f), Col(0.3f, 0.8f, 1.0f), Col(1.0f, 0.9f, 0.4f), Col(0.5f, 1.0f, 0.5f), Col(1.0f, 0.4f, 0.8f)};
        const V3 ac = awn[static_cast<int>(H(seed, 31) * 6) % 6], sc = sign[static_cast<int>(H(seed, 32) * 5) % 5];
        const float inset = 0.6f;
        // glass shopfront
        const V3 p0 = origin + a3 * (-w * 0.5f + inset) + n3 * 0.05f + V3(0, 0.5f, 0), p1 = origin + a3 * (w * 0.5f - inset) + n3 * 0.05f + V3(0, 0.5f, 0);
        CityMeshData& gm = m_b.Mesh(origin.x, origin.z, MaterialClass::Glass);
        Builder::Quad(gm, p0, p1, p1 + V3(0, 2.7f, 0), p0 + V3(0, 2.7f, 0), Col(0.15f, 0.22f, 0.25f));
        // warm interior glow strip (evening)
        CityMeshData& em = m_b.Mesh(origin.x, origin.z, MaterialClass::Emissive);
        const V3 g0 = p0 + n3 * 0.02f + V3(0, 0.2f, 0), g1 = p1 + n3 * 0.02f + V3(0, 0.2f, 0);
        Builder::Quad(em, g0 + V3(0, 1.0f, 0), g1 + V3(0, 1.0f, 0), g1 + V3(0, 2.2f, 0), g0 + V3(0, 2.2f, 0), Col(1.0f, 0.82f, 0.55f) * 0.3f);
        // frame mullions
        const int mull = std::max(1, static_cast<int>(w / 4.0f));
        for (int i = 0; i <= mull; ++i) {
            const V3 mp = origin + a3 * (-w * 0.5f + inset + (w - 2 * inset) * i / mull) + n3 * 0.08f + V3(0, 1.85f, 0);
            m_b.Box(MaterialClass::Metal, mp, {0.05f, 1.4f, 0.05f}, yaw, Col(0.15f, 0.15f, 0.17f));
        }
        // slanted striped awning
        const int stripes = std::max(2, static_cast<int>(w / 1.0f));
        CityMeshData& am = m_b.Mesh(origin.x, origin.z, MaterialClass::Paint);
        const float aw = (w - 1.0f) / stripes;
        for (int i = 0; i < stripes; ++i) {
            const V3 col = (i & 1) ? ac : Col(0.94f, 0.93f, 0.9f);
            const V3 l = origin + a3 * (-w * 0.5f + 0.5f + aw * i), rr = l + a3 * aw;
            const V3 top0 = l + n3 * 0.1f + V3(0, 3.5f, 0), top1 = rr + n3 * 0.1f + V3(0, 3.5f, 0);
            const V3 bot0 = l + n3 * 1.7f + V3(0, 3.0f, 0), bot1 = rr + n3 * 1.7f + V3(0, 3.0f, 0);
            Builder::Quad(am, top0, top1, bot1, bot0, col, false);
            Builder::Quad(am, bot0, bot1, bot1 - V3(0, 0.25f, 0), bot0 - V3(0, 0.25f, 0), col, false);
        }
        // sign board (emissive) above the awning
        const float sw = std::min(w - 2.0f, 4.0f + H(seed, 33) * 4.0f);
        m_b.Box(MaterialClass::Paint, origin + n3 * 0.15f + V3(0, groundH - 0.05f, 0), {sw * 0.5f + 0.1f, 0.38f, 0.12f}, yaw, Col(0.12f, 0.12f, 0.14f));
        CityMeshData& sm = m_b.Mesh(origin.x, origin.z, MaterialClass::Emissive);
        const V3 s0 = origin + a3 * (-sw * 0.5f) + n3 * 0.28f + V3(0, groundH - 0.35f, 0), s1 = origin + a3 * (sw * 0.5f) + n3 * 0.28f + V3(0, groundH - 0.35f, 0);
        Builder::Quad(sm, s0, s1, s1 + V3(0, 0.6f, 0), s0 + V3(0, 0.6f, 0), sc * 0.8f);
        // door
        const V3 dp = origin + a3 * ((H(seed, 34) - 0.5f) * (w - 5.0f)) + n3 * 0.07f;
        CityMeshData& dm = m_b.Mesh(dp.x, dp.z, MaterialClass::Paint);
        Builder::Quad(dm, dp - a3 * 0.7f + V3(0, 0.05f, 0), dp + a3 * 0.7f + V3(0, 0.05f, 0), dp + a3 * 0.7f + V3(0, 2.4f, 0), dp - a3 * 0.7f + V3(0, 2.4f, 0), Col(0.25f, 0.2f, 0.18f));
        // door frame, handle, threshold step
        m_b.Box(MaterialClass::Metal, dp + n3 * 0.04f + V3(0, 1.25f, 0) - a3 * 0.78f, {0.07f, 1.25f, 0.06f}, yaw, Col(0.12f, 0.12f, 0.14f));
        m_b.Box(MaterialClass::Metal, dp + n3 * 0.04f + V3(0, 1.25f, 0) + a3 * 0.78f, {0.07f, 1.25f, 0.06f}, yaw, Col(0.12f, 0.12f, 0.14f));
        m_b.Box(MaterialClass::Metal, dp + n3 * 0.04f + V3(0, 2.5f, 0), {0.85f, 0.07f, 0.06f}, yaw, Col(0.12f, 0.12f, 0.14f));
        m_b.Box(MaterialClass::Metal, dp + n3 * 0.11f + a3 * 0.5f + V3(0, 1.05f, 0), {0.03f, 0.14f, 0.03f}, yaw, Col(0.75f, 0.7f, 0.5f));
        m_b.Box(MaterialClass::Concrete, dp + n3 * 0.3f + V3(0, 0.04f, 0), {0.9f, 0.04f, 0.3f}, yaw, Col(0.55f, 0.55f, 0.55f));
        // wall lantern above the door (emissive) and a planter with shrubs either side
        m_b.Box(MaterialClass::Emissive, dp + n3 * 0.16f + V3(0, 2.75f, 0), {0.1f, 0.13f, 0.08f}, yaw, Col(1.0f, 0.8f, 0.5f) * 0.6f);
        for (int side = -1; side <= 1; side += 2) {
            const V3 pc = dp + a3 * (1.5f * static_cast<float>(side)) + n3 * 0.45f;
            if (std::abs((pc - origin).x * a3.x + (pc - origin).z * a3.z) > w * 0.5f - 0.7f) continue;
            m_b.Box(MaterialClass::Wood, pc + V3(0, 0.28f, 0), {0.5f, 0.28f, 0.28f}, yaw, Col(0.38f, 0.26f, 0.16f));
            const float gv = 0.8f + 0.4f * H(seed, 40 + side);
            m_b.Box(MaterialClass::Foliage, pc + V3(0, 0.75f, 0), {0.42f, 0.24f, 0.22f}, yaw, Col(0.12f, 0.35f * gv, 0.12f));
            m_b.Box(MaterialClass::Foliage, pc + V3(0.05f, 1.0f, 0), {0.3f, 0.2f, 0.18f}, yaw + 0.5f, Col(0.16f, 0.42f * gv, 0.14f));
        }
        (void)key;
        (void)wall;
    }

    // ---- parks, props ---------------------------------------------------------------------------------------------
    void Parks() {
        int pi = 0;
        for (const auto& p : m_dd.parks) {
            const Vec2 sz = p.max - p.min;
            const int n = std::max(3, static_cast<int>(sz.x * sz.y / 140.0f));
            for (int i = 0; i < n; ++i) {
                const Vec2 pos = p.min + Vec2(H(m_dd.seed, 500 + pi, i, 1) * sz.x, H(m_dd.seed, 500 + pi, i, 2) * sz.y);
                if (H(m_dd.seed, 500 + pi, i, 3) < 0.45f && m_dd.palms) AddPalm(pos, 700 + pi * 100 + i);
                else AddBroadleaf(pos, 700 + pi * 100 + i);
            }
            // paths: two crossing paths
            const Vec2 c = (p.min + p.max) * 0.5f;
            m_b.GroundRect(MaterialClass::Concrete, {p.min.x, c.y}, {1, 0}, 0.0f, sz.x, -1.0f, 1.0f, -0.015f, Col(0.72f, 0.68f, 0.6f));
            m_b.GroundRect(MaterialClass::Concrete, {c.x, p.min.y}, {0, 1}, 0.0f, sz.y, -1.0f, 1.0f, -0.014f, Col(0.72f, 0.68f, 0.6f));
            // shrubs and flower beds along the paths (low, no colliders)
            static const V3 bloom[] = {Col(0.85f, 0.25f, 0.30f), Col(0.95f, 0.75f, 0.20f), Col(0.70f, 0.40f, 0.85f), Col(0.95f, 0.95f, 0.92f)};
            for (float t = 4.0f; t < sz.x - 4.0f; t += 5.5f)
                for (float side : {-1.7f, 1.7f}) {
                    const Vec2 sp(p.min.x + t, c.y + side);
                    if (std::abs(sp.x - c.x) < 4.5f) continue;
                    const float v = H(m_dd.seed, 900 + pi, static_cast<uint64_t>(t * 10), side > 0 ? 1 : 2);
                    if (v < 0.55f)
                        m_b.Blob(MaterialClass::Foliage, {sp.x, 0.35f, sp.y}, {0.6f, 0.45f, 0.6f}, Jitter(Col(0.22f, 0.50f, 0.18f), 0.2f, v), 7, 3, t);
                    else {
                        m_b.Box(MaterialClass::Wood, {sp.x, 0.08f, sp.y}, {1.1f, 0.08f, 0.4f}, 0.0f, Col(0.28f, 0.18f, 0.10f));
                        for (int f = 0; f < 6; ++f)
                            m_b.Blob(MaterialClass::Foliage, {sp.x - 0.9f + 0.36f * f, 0.25f, sp.y + ((f & 1) ? 0.14f : -0.14f)}, {0.15f, 0.13f, 0.15f},
                                     bloom[static_cast<int>(v * 40) % 4], 5, 3, static_cast<float>(f));
                    }
                }
            AddBench(c + Vec2(2.5f, 1.8f), 0.0f);
            AddBench(c + Vec2(-2.5f, -1.8f), kPi);
            ++pi;
        }
    }

    void AddBench(Vec2 p, float yaw) {
        const V3 c(p.x, 0, p.y);
        m_b.Box(MaterialClass::Wood, c + V3(0, 0.45f, 0), {0.9f, 0.04f, 0.25f}, yaw, Col(0.45f, 0.30f, 0.18f));
        m_b.Box(MaterialClass::Wood, c + V3(0, 0.8f, -0.22f * std::cos(0.0f)), {0.9f, 0.25f, 0.03f}, yaw, Col(0.45f, 0.30f, 0.18f));
        m_b.Box(MaterialClass::Metal, c + V3(0.8f, 0.22f, 0), {0.04f, 0.22f, 0.22f}, yaw, Col(0.12f, 0.12f, 0.14f));
        m_b.Box(MaterialClass::Metal, c + V3(-0.8f, 0.22f, 0), {0.04f, 0.22f, 0.22f}, yaw, Col(0.12f, 0.12f, 0.14f));
        AddCollider(CityCollider::Kind::Prop, c + V3(0, 0.5f, 0), {0.9f, 0.5f, 0.3f}, yaw);
        ++m_out.stats.props;
    }
    void AddBin(Vec2 p) {
        m_b.Cylinder(MaterialClass::Metal, {p.x, kSidewalkH, p.y}, 0.28f, 0.32f, 0.9f, 8, Col(0.15f, 0.28f, 0.18f));
        AddCollider(CityCollider::Kind::Prop, {p.x, kSidewalkH + 0.45f, p.y}, {0.3f, 0.45f, 0.3f}, 0.0f);
        ++m_out.stats.props;
    }
    void AddHydrant(Vec2 p) {
        m_b.Cylinder(MaterialClass::Metal, {p.x, kSidewalkH, p.y}, 0.14f, 0.12f, 0.7f, 8, Col(0.78f, 0.12f, 0.1f));
        m_b.Blob(MaterialClass::Metal, {p.x, kSidewalkH + 0.75f, p.y}, {0.15f, 0.1f, 0.15f}, Col(0.78f, 0.12f, 0.1f), 6, 3);
        ++m_out.stats.props;
    }
    void AddCollider(CityCollider::Kind k, V3 c, V3 half, float yaw) {
        CityCollider col;
        col.kind = k;
        col.center = c;
        col.halfExtents = half;
        col.yaw = yaw;
        m_b.Collider(c.x, c.z, col);
    }

    void AddLamp(Vec2 p, Vec2 towardsRoad) {
        const float yaw = YawOfDir(towardsRoad);
        const V3 base(p.x, kSidewalkH, p.y);
        m_b.Cylinder(MaterialClass::Metal, base, 0.11f, 0.07f, 7.2f, 8, Col(0.18f, 0.19f, 0.2f));
        const V3 tip = base + V3(0, 7.2f, 0), arm = tip + V3(towardsRoad.x, 0, towardsRoad.y) * 1.9f;
        m_b.Box(MaterialClass::Metal, (tip + arm) * 0.5f + V3(0, 0.05f, 0), {0.05f, 0.05f, 0.95f}, yaw, Col(0.18f, 0.19f, 0.2f));
        m_b.Box(MaterialClass::Metal, arm + V3(0, 0.0f, 0), {0.2f, 0.08f, 0.38f}, yaw, Col(0.22f, 0.23f, 0.24f));
        CityMeshData& em = m_b.Mesh(arm.x, arm.z, MaterialClass::Emissive);
        const V3 fx(std::cos(yaw), 0, -std::sin(yaw)), fz(std::sin(yaw), 0, std::cos(yaw));
        const V3 q = arm - V3(0, 0.09f, 0);
        Builder::Quad(em, q - fx * 0.17f - fz * 0.32f, q + fx * 0.17f - fz * 0.32f, q + fx * 0.17f + fz * 0.32f, q - fx * 0.17f + fz * 0.32f, Col(1.0f, 0.85f, 0.6f));
        AddCollider(CityCollider::Kind::Prop, base + V3(0, 1.8f, 0), {0.14f, 1.8f, 0.14f}, 0.0f);
        m_out.lamps.push_back({arm - V3(0, 0.3f, 0), 1.0f});
        ++m_out.stats.lamps;
    }

    void AddBroadleaf(Vec2 p, uint64_t id) {
        // species: round shade tree, tall narrow poplar, flowering tree, olive-grey Mediterranean tree
        const int species = static_cast<int>(H(m_dd.seed, id, 70) * 4) % 4;
        float h = 3.2f + H(m_dd.seed, id, 1) * 1.8f, rad = 1.8f + H(m_dd.seed, id, 2) * 1.2f;
        V3 leafBase = Col(0.28f, 0.56f, 0.20f);
        V3 squash(1.0f, 0.85f, 1.0f);
        if (species == 1) { h += 2.2f; rad *= 0.6f; squash = V3(0.75f, 1.5f, 0.75f); leafBase = Col(0.22f, 0.48f, 0.18f); }
        else if (species == 2) { leafBase = H(m_dd.seed, id, 71) < 0.5f ? Col(0.88f, 0.55f, 0.66f) : Col(0.93f, 0.82f, 0.34f); rad *= 0.9f; }
        else if (species == 3) { leafBase = Col(0.45f, 0.52f, 0.34f); rad *= 1.1f; h -= 0.4f; }
        const V3 base(p.x, 0.0f, p.y);
        m_b.Cylinder(MaterialClass::Wood, base, 0.22f, 0.15f, h, 7, species == 3 ? Col(0.42f, 0.36f, 0.3f) : Col(0.34f, 0.24f, 0.16f));
        // low shrub at the foot of the tree
        m_b.Blob(MaterialClass::Foliage, base + V3(0.55f, 0.28f, 0.2f), {0.55f, 0.32f, 0.55f}, Jitter(Col(0.2f, 0.42f, 0.18f), 0.2f, H(m_dd.seed, id, 72)), 7, 4, static_cast<float>(id) + 7.0f);
        const V3 leaf = Jitter(leafBase, 0.18f, H(m_dd.seed, id, 3));
        m_b.Blob(MaterialClass::Foliage, base + V3(0, h + rad * 0.55f * squash.y, 0), {rad * squash.x, rad * squash.y, rad * squash.z}, leaf, 9, 5, static_cast<float>(id));
        m_b.Blob(MaterialClass::Foliage, base + V3(rad * 0.55f, h + rad * 0.2f, rad * 0.2f), {rad * 0.65f, rad * 0.55f, rad * 0.65f}, leaf * 0.9f, 7, 4, static_cast<float>(id) + 1.0f);
        m_b.Blob(MaterialClass::Foliage, base + V3(-rad * 0.45f, h + rad * 0.75f, -rad * 0.3f), {rad * 0.6f, rad * 0.5f, rad * 0.6f}, leaf * 1.12f, 7, 4, static_cast<float>(id) + 2.0f);
        AddCollider(CityCollider::Kind::Tree, base + V3(0, 1.8f, 0), {0.25f, 1.8f, 0.25f}, 0.0f);
        ++m_out.stats.trees;
    }

    void AddPalm(Vec2 p, uint64_t id) {
        const float h = 7.0f + H(m_dd.seed, id, 1) * 6.0f;
        const float bendA = H(m_dd.seed, id, 2) * 2.0f * kPi, bendM = 0.06f + H(m_dd.seed, id, 3) * 0.1f;
        const V3 bend(std::sin(bendA) * bendM, 0, std::cos(bendA) * bendM);
        V3 base(p.x, kSidewalkH * 0.0f, p.y);
        const int segs = 8;
        V3 cur = base;
        const float segH = h / segs;
        for (int i = 0; i < segs; ++i) {
            const float r0 = 0.28f - 0.12f * static_cast<float>(i) / segs, r1 = 0.28f - 0.12f * static_cast<float>(i + 1) / segs;
            const V3 tone = (i & 1) ? Col(0.46f, 0.38f, 0.30f) : Col(0.40f, 0.33f, 0.26f);
            const float t = static_cast<float>(i) / segs;
            m_b.Cylinder(MaterialClass::Wood, cur, r0, r1, segH, 7, tone, bend * (0.6f + t * 1.4f));
            cur += V3(0, segH, 0) + bend * (0.6f + t * 1.4f) * segH;
        }
        const V3 crown = cur;
        // fronds: drooping quads
        const int nf = 11;
        for (int f = 0; f < nf; ++f) {
            const float a = 2.0f * kPi * (f + H(m_dd.seed, id, 10 + f) * 0.4f) / nf;
            const V3 dir(std::sin(a), 0, std::cos(a)), side = glm::cross(dir, V3(0, 1, 0));
            const float len = 3.3f + H(m_dd.seed, id, 30 + f) * 1.2f;
            const V3 leaf = Jitter(Col(0.16f, 0.42f, 0.14f), 0.2f, H(m_dd.seed, id, 50 + f));
            CityMeshData& m = m_b.Mesh(crown.x, crown.z, MaterialClass::Foliage);
            V3 prev = crown + V3(0, 0.1f, 0);
            const int seg = 5;
            for (int s = 1; s <= seg; ++s) {
                const float t = static_cast<float>(s) / seg;
                const V3 pt = crown + dir * (len * t) + V3(0, std::sin(t * 2.2f) * 1.1f - t * t * 1.3f + 0.1f, 0);
                const float wdt = 0.55f * std::sin(t * kPi * 0.9f + 0.15f) + 0.05f;
                const float wdp = 0.55f * std::sin((t - 1.0f / seg) * kPi * 0.9f + 0.15f) + 0.05f;
                Builder::Quad(m, prev - side * wdp, prev + side * wdp, pt + side * wdt, pt - side * wdt, leaf);
                prev = pt;
            }
        }
        m_b.Blob(MaterialClass::Wood, crown + V3(0.15f, -0.25f, 0.1f), {0.2f, 0.2f, 0.2f}, Col(0.28f, 0.2f, 0.1f), 6, 3, static_cast<float>(id));
        m_b.Blob(MaterialClass::Wood, crown + V3(-0.15f, -0.3f, -0.1f), {0.18f, 0.18f, 0.18f}, Col(0.28f, 0.2f, 0.1f), 6, 3, static_cast<float>(id) + 3.0f);
        AddCollider(CityCollider::Kind::Tree, base + V3(0, 2.2f, 0), {0.22f, 2.2f, 0.22f}, 0.0f);
        ++m_out.stats.trees;
    }

    void StreetProps(RoadId ri) {
        const Road& r = m_net.Roads()[ri];
        const Vec2 right = RightOf(r.dir);
        const float s0 = std::max(r.setback[0], m_net.Nodes()[r.d.a].setback) + 3.0f, s1 = r.length - std::max(r.setback[1], m_net.Nodes()[r.d.b].setback) - 3.0f;
        auto nearCrossing = [&](float s) {
            for (const Crossing& c : m_net.Crossings())
                if (c.road == ri && std::fabs(c.roadDist - s) < c.width * 0.5f + 2.5f) return true;
            return false;
        };
        const bool boulevard = r.d.lanesPerDir >= 2;
        for (int side = 0; side < 2; ++side) {
            const float sg = side == 0 ? 1.0f : -1.0f;
            const Vec2 toRoad = -right * sg;
            const float latKerb = r.halfWidth + 0.55f;
            int idx = 0;
            // lamps, staggered between sides
            for (float s = s0 + (side ? m_dd.lampSpacing * 0.5f : 0.0f); s < s1; s += m_dd.lampSpacing, ++idx) {
                if (nearCrossing(s)) continue;
                const Vec2 p = r.a + r.dir * s + right * (sg * latKerb);
                if (InAny(p, m_dd.water, 1.0f)) continue;
                AddLamp(p, toRoad);
                m_propPts.push_back(p);
            }
            // trees
            idx = 0;
            for (float s = s0 + 4.0f + (side ? m_dd.treeSpacing * 0.5f : 0.0f); s < s1 - 2.0f; s += m_dd.treeSpacing, ++idx) {
                if (nearCrossing(s)) continue;
                const Vec2 p = r.a + r.dir * s + right * (sg * (r.halfWidth + 1.15f));
                if (InAny(p, m_dd.water, 1.0f)) continue;
                bool clash = false;
                for (const Vec2& q : m_propPts)
                    if (Len2(q - p) < 2.8f * 2.8f) { clash = true; break; }
                if (clash) continue;
                const uint64_t id = ri * 5000 + side * 2500 + idx;
                const bool palm = m_dd.palms && (boulevard || H(m_dd.seed, id, 99) < 0.6f);
                if (palm) AddPalm(p, id);
                else AddBroadleaf(p, id);
                m_propPts.push_back(p);
            }
            // furniture
            idx = 0;
            for (float s = s0 + 12.0f; s < s1 - 6.0f; s += 41.0f, ++idx) {
                if (nearCrossing(s)) continue;
                const float pick = H(m_dd.seed, ri * 77 + side, idx, 5);
                const Vec2 p = r.a + r.dir * s + right * (sg * (r.halfWidth + 0.7f));
                bool clash = false;
                for (const Vec2& q : m_propPts)
                    if (Len2(q - p) < 2.0f * 2.0f) { clash = true; break; }
                if (clash || InAny(p, m_dd.water, 1.0f)) continue;
                if (pick < 0.4f) AddBin(p);
                else if (pick < 0.7f) AddHydrant(p);
                else AddBench(r.a + r.dir * s + right * (sg * (r.halfWidth + 1.9f)), YawOfDir(toRoad) + kPi);
                m_propPts.push_back(p);
            }
        }
    }

    void BusShelters() {
        for (const Poi& p : m_net.Pois()) {
            if (p.kind != PoiKind::Transit) continue;
            // snap to nearest road side
            float best = 1e30f;
            RoadId bi = 0;
            float bt = 0.0f;
            for (RoadId i = 0; i < m_net.Roads().size(); ++i) {
                const Road& r = m_net.Roads()[i];
                const Vec2 ab = r.b - r.a;
                const float t = std::clamp(glm::dot(p.pos - r.a, ab) / Len2(ab), 0.0f, 1.0f);
                const float d = glm::distance(p.pos, r.a + ab * t);
                if (d < best) { best = d; bi = i; bt = t; }
            }
            const Road& r = m_net.Roads()[bi];
            const Vec2 right = RightOf(r.dir);
            const float sg = glm::dot(p.pos - r.a, right) >= 0.0f ? 1.0f : -1.0f;
            const Vec2 c = r.a + r.dir * (bt * r.length) + right * (sg * (r.halfWidth + 1.4f));
            const float yaw = YawOfDir(-right * sg);
            const V3 c3(c.x, kSidewalkH, c.y);
            m_b.Box(MaterialClass::Metal, c3 + V3(0, 2.4f, 0), {1.6f, 0.05f, 0.8f}, yaw, Col(0.2f, 0.22f, 0.25f));
            for (float sx : {-1.5f, 1.5f}) m_b.Box(MaterialClass::Metal, c3 + V3(std::cos(yaw) * sx, 1.2f, -std::sin(yaw) * sx), {0.05f, 1.2f, 0.7f}, yaw, Col(0.2f, 0.22f, 0.25f));
            CityMeshData& g = m_b.Mesh(c3.x, c3.z, MaterialClass::Glass);
            const V3 fx(std::cos(yaw), 0, -std::sin(yaw)), fz(std::sin(yaw), 0, std::cos(yaw));
            const V3 back = c3 - fz * 0.7f;
            Builder::Quad(g, back - fx * 1.5f + V3(0, 0.3f, 0), back + fx * 1.5f + V3(0, 0.3f, 0), back + fx * 1.5f + V3(0, 2.3f, 0), back - fx * 1.5f + V3(0, 2.3f, 0), Col(0.2f, 0.3f, 0.35f));
            AddBench(c + Vec2(fz.x, fz.z) * -0.2f, yaw);
            AddCollider(CityCollider::Kind::Prop, c3 + V3(0, 1.2f, 0), {1.6f, 1.2f, 0.8f}, yaw);
            ++m_out.stats.props;
        }
    }

    void SignalPoles() {
        for (NodeId ni = 0; ni < m_net.Nodes().size(); ++ni) {
            const Node& n = m_net.Nodes()[ni];
            if (!n.signalized) continue;
            for (size_t k = 0; k < n.roads.size(); ++k) {
                const Road& r = m_net.Roads()[n.roads[k]];
                const Vec2 out = n.roadEnd[k] == 0 ? r.dir : -r.dir;
                const Vec2 rightOfApproach = -RightOf(out);
                const float setback = r.setback[n.roadEnd[k]];
                const Vec2 p = n.d.pos + out * (setback + 1.8f) + rightOfApproach * (r.halfWidth + 0.5f);
                const V3 base(p.x, kSidewalkH, p.y);
                const float yaw = YawOfDir(out); // head faces the approaching traffic
                m_b.Cylinder(MaterialClass::Metal, base, 0.09f, 0.07f, 3.6f, 8, Col(0.2f, 0.21f, 0.22f));
                const V3 headC = base + V3(0, 3.3f, 0) + V3(out.x, 0, out.y) * 0.25f;
                m_b.Box(MaterialClass::Paint, headC, {0.17f, 0.5f, 0.12f}, yaw, Col(0.07f, 0.07f, 0.08f));
                AddCollider(CityCollider::Kind::Prop, base + V3(0, 1.8f, 0), {0.12f, 1.8f, 0.12f}, 0.0f);
                CitySignalHead h;
                h.node = ni;
                h.road = n.roads[k];
                h.roadEnd = n.roadEnd[k];
                h.phase = n.roadPhase[k];
                h.position = headC + V3(out.x, 0, out.y) * 0.13f;
                h.yaw = yaw;
                m_out.signalHeads.push_back(h);
                ++m_out.stats.signalHeads;
            }
        }
    }

    void Finish() {
        m_out.chunks.reserve(m_b.chunks.size());
        for (auto& kv : m_b.chunks) {
            CityChunk& c = kv.second;
            std::sort(c.meshes.begin(), c.meshes.end(), [](const CityMeshData& a, const CityMeshData& b) { return a.material < b.material; });
            m_out.chunks.push_back(std::move(c));
        }
        for (const CityChunk& c : m_out.chunks) {
            m_out.stats.triangles += c.Triangles();
            m_out.stats.colliders += c.colliders.size();
            for (const CityMeshData& m : c.meshes) m_out.stats.vertices += m.vertices.size();
        }
    }
};

} // namespace

size_t CityChunk::Triangles() const {
    size_t t = 0;
    for (const CityMeshData& m : meshes) t += m.TriangleCount();
    return t;
}

const CityChunk* CityGeometry::FindChunk(int cx, int cz) const {
    for (const CityChunk& c : chunks)
        if (c.cx == cx && c.cz == cz) return &c;
    return nullptr;
}

CityGeometry BuildCityGeometry(const RoadNetwork& net, const DistrictDesc& district) {
    DistrictDesc dd = district;
    if (dd.downtownRadius <= 1.0f) dd.downtownRadius = 150.0f;
    Generator g(net, dd);
    return g.Run();
}

// ------------------------------------------------------------------ district description
bool ParseDistrictDesc(const std::string& text, DistrictDesc& out, std::string* error) {
    using nlohmann::json;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        if (error) *error = "district: not a JSON object";
        return false;
    }
    out = DistrictDesc();
    if (!j.contains("district")) return true; // optional section: defaults
    const json& d = j["district"];
    if (!d.is_object()) {
        if (error) *error = "district: section must be an object";
        return false;
    }
    auto vec = [&](const json& v, Vec2& o) {
        if (v.is_array() && v.size() == 2) { o = {v[0].get<float>(), v[1].get<float>()}; return true; }
        return false;
    };
    auto rects = [&](const char* key, std::vector<DistrictDesc::Rect>& v) {
        if (!d.contains(key)) return true;
        for (const json& r : d[key]) {
            if (!r.is_array() || r.size() != 4) {
                if (error) *error = std::string("district.") + key + ": rect needs [x0,z0,x1,z1]";
                return false;
            }
            DistrictDesc::Rect rc;
            rc.min = {std::min(r[0].get<float>(), r[2].get<float>()), std::min(r[1].get<float>(), r[3].get<float>())};
            rc.max = {std::max(r[0].get<float>(), r[2].get<float>()), std::max(r[1].get<float>(), r[3].get<float>())};
            v.push_back(rc);
        }
        return true;
    };
    try {
        if (d.contains("seed")) out.seed = d["seed"].get<uint64_t>();
        if (d.contains("downtownCenter") && !vec(d["downtownCenter"], out.downtownCenter)) {
            if (error) *error = "district.downtownCenter must be [x,z]";
            return false;
        }
        if (d.contains("downtownRadius")) out.downtownRadius = d["downtownRadius"].get<float>();
        if (d.contains("groundSize")) out.groundSize = d["groundSize"].get<float>();
        if (d.contains("palms")) out.palms = d["palms"].get<bool>();
        if (d.contains("storefronts")) out.storefronts = d["storefronts"].get<bool>();
        if (d.contains("lampSpacing")) out.lampSpacing = d["lampSpacing"].get<float>();
        if (d.contains("treeSpacing")) out.treeSpacing = d["treeSpacing"].get<float>();
        if (!rects("water", out.water) || !rects("sand", out.sand) || !rects("parks", out.parks) || !rects("plazas", out.plazas)) return false;
    } catch (const std::exception& e) {
        if (error) *error = std::string("district: ") + e.what();
        return false;
    }
    if (out.lampSpacing < 8.0f || out.treeSpacing < 4.0f || out.groundSize < 50.0f) {
        if (error) *error = "district: spacing/size out of range";
        return false;
    }
    return true;
}

bool LoadDistrictDescFile(const std::string& path, DistrictDesc& out, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return ParseDistrictDesc(ss.str(), out, error);
}

// ------------------------------------------------------------------ vehicle + pedestrian prototypes
namespace {
CityModelPart MakePart(const char* name, V3 pivot = V3(0.0f)) {
    CityModelPart p;
    p.name = name;
    p.pivot = pivot;
    return p;
}
// Builds boxes into a part mesh (local space).
void PartBox(CityModelPart& p, V3 centre, V3 half, V3 col, bool top = true) {
    Builder b;
    b.chunkSize = 1e6f;
    b.Box(p.mesh.material, centre, half, 0.0f, col, top);
    // Builder stored it in its own chunk; move it over
    for (auto& kv : b.chunks)
        for (CityMeshData& m : kv.second.meshes) {
            const uint32_t base = static_cast<uint32_t>(p.mesh.vertices.size());
            p.mesh.vertices.insert(p.mesh.vertices.end(), m.vertices.begin(), m.vertices.end());
            for (uint32_t i : m.indices) p.mesh.indices.push_back(base + i);
            p.mesh.boundsMin = glm::min(p.mesh.boundsMin, m.boundsMin);
            p.mesh.boundsMax = glm::max(p.mesh.boundsMax, m.boundsMax);
        }
}
void PartCylinderX(CityModelPart& p, V3 centre, float r, float halfWidth, V3 col, int seg = 12) {
    // wheel / disc around the X axis
    CityMeshData& m = p.mesh;
    for (int i = 0; i < seg; ++i) {
        const float a0 = 2.0f * kPi * i / seg, a1 = 2.0f * kPi * (i + 1) / seg;
        const V3 d0(0, std::sin(a0), std::cos(a0)), d1(0, std::sin(a1), std::cos(a1));
        const V3 p0 = centre + d0 * r, p1 = centre + d1 * r;
        const V3 off(halfWidth, 0, 0);
        Builder::Quad(m, p0 - off, p1 - off, p1 + off, p0 + off, col * (0.8f + 0.2f * std::sin(a0 * 3.0f)));
        Builder::Tri(m, centre + off, p0 + off, p1 + off, col * 0.7f);
        Builder::Tri(m, centre - off, p1 - off, p0 - off, col * 0.7f);
    }
}
} // namespace

namespace {
// Quad with the winding chosen so that the normal points away from 'inside'.
void QuadOut(CityMeshData& m, V3 a, V3 b, V3 c, V3 d, V3 col, V3 inside) {
    const V3 n = glm::cross(b - a, d - a);
    const V3 centre = (a + b + c + d) * 0.25f;
    if (glm::dot(n, centre - inside) >= 0.0f) Builder::Quad(m, a, b, c, d, col, false);
    else Builder::Quad(m, a, d, c, b, col, false);
}
// Closed hexahedron from a bottom and a top quad (same corner order); colours per face group.
void PartFrustum(CityMeshData& m, const V3 bo[4], const V3 to[4], V3 col, V3 topCol) {
    V3 inside(0.0f);
    for (int i = 0; i < 4; ++i) inside += bo[i] + to[i];
    inside /= 8.0f;
    QuadOut(m, bo[0], bo[1], bo[2], bo[3], col * 0.5f, inside);
    QuadOut(m, to[0], to[1], to[2], to[3], topCol, inside);
    for (int i = 0; i < 4; ++i) QuadOut(m, bo[i], bo[(i + 1) % 4], to[(i + 1) % 4], to[i], col, inside);
}
// Rectangle inset on a quad face of a frustum (windows): scale about the face centre and push outward.
void FaceInset(CityMeshData& m, V3 a, V3 b, V3 c, V3 d, float inset, float push, V3 col, V3 inside) {
    const V3 centre = (a + b + c + d) * 0.25f;
    const V3 n = glm::normalize(glm::cross(b - a, d - a));
    const V3 out = glm::dot(n, centre - inside) >= 0.0f ? n : -n;
    auto f = [&](V3 p) { return centre + (p - centre) * (1.0f - inset) + out * push; };
    QuadOut(m, f(a), f(b), f(c), f(d), col, inside);
}
} // namespace

CityModel BuildVehicleModel(uint32_t variant) {
    CityModel mdl;
    const uint32_t style = variant % 5; // 0 sedan 1 hatch 2 SUV 3 van 4 taxi
    static const V3 colours[] = {Col(0.75f, 0.1f, 0.1f), Col(0.1f, 0.25f, 0.6f), Col(0.85f, 0.85f, 0.87f), Col(0.1f, 0.1f, 0.11f), Col(0.55f, 0.57f, 0.6f),
                                 Col(0.1f, 0.4f, 0.28f), Col(0.9f, 0.7f, 0.12f), Col(0.45f, 0.2f, 0.12f)};
    V3 body = colours[(variant / 5) % 8];
    // length, width, total height, cabin length / height, cabin centre offset, windshield + rear slope (metres of run)
    float len = 4.5f, wid = 1.8f, hgt = 1.45f, cabinLen = 2.3f, cabinH = 0.55f, cabinBack = -0.25f, slopeF = 0.55f, slopeR = 0.45f;
    if (style == 1) { len = 4.0f; cabinLen = 2.5f; cabinBack = -0.45f; slopeR = 0.2f; }
    if (style == 2) { len = 4.7f; wid = 1.9f; hgt = 1.75f; cabinLen = 3.0f; cabinH = 0.68f; cabinBack = -0.5f; slopeF = 0.45f; slopeR = 0.15f; }
    if (style == 3) { len = 5.2f; wid = 2.0f; hgt = 2.2f; cabinLen = 4.4f; cabinH = 1.05f; cabinBack = -0.4f; slopeF = 0.7f; slopeR = 0.0f; }
    if (style == 4) body = Col(0.95f, 0.75f, 0.1f);
    mdl.length = len;
    mdl.width = wid;
    mdl.height = hgt;
    mdl.wheelBase = len * 0.6f;
    mdl.wheelRadius = style >= 2 ? 0.38f : 0.33f;
    const float wr = mdl.wheelRadius;
    const float hw = wid * 0.5f, hl = len * 0.5f;
    const float lowH = hgt * 0.34f;
    const float y0 = wr * 0.55f, yb = wr + lowH;         // sill and belt line
    const V3 dark = Col(0.07f, 0.07f, 0.08f), chrome = Col(0.72f, 0.74f, 0.78f);

    CityModelPart b = MakePart("body");
    b.mesh.material = MaterialClass::Paint;
    // lower body: tapered towards the nose and the roof line of the shoulders
    {
        const V3 bo[4] = {{-hw * 0.96f, y0, -hl}, {hw * 0.96f, y0, -hl}, {hw * 0.92f, y0, hl}, {-hw * 0.92f, y0, hl}};
        const V3 to[4] = {{-hw * 0.9f, yb, -hl * 0.97f}, {hw * 0.9f, yb, -hl * 0.97f}, {hw * 0.84f, yb - 0.04f, hl * 0.95f}, {-hw * 0.84f, yb - 0.04f, hl * 0.95f}};
        PartFrustum(b.mesh, bo, to, body, body * 1.06f);
    }
    // cabin (greenhouse) with sloped windshield / rear window
    const float zf = cabinBack + cabinLen * 0.5f, zr = cabinBack - cabinLen * 0.5f;
    const V3 cbo[4] = {{-hw * 0.84f, yb - 0.02f, zr}, {hw * 0.84f, yb - 0.02f, zr}, {hw * 0.84f, yb - 0.02f, zf}, {-hw * 0.84f, yb - 0.02f, zf}};
    const V3 cto[4] = {{-hw * 0.72f, yb + cabinH, zr + slopeR}, {hw * 0.72f, yb + cabinH, zr + slopeR}, {hw * 0.72f, yb + cabinH, zf - slopeF}, {-hw * 0.72f, yb + cabinH, zf - slopeF}};
    const bool twoTone = style != 4 && ((variant / 40) % 3 == 0);
    const V3 roofTone = twoTone ? ((variant / 7) % 2 ? Col(0.09f, 0.09f, 0.1f) : Col(0.9f, 0.9f, 0.88f)) : body * 1.12f;
    PartFrustum(b.mesh, cbo, cto, twoTone ? body : body * 0.98f, roofTone);
    V3 cin(0.0f);
    for (int i = 0; i < 4; ++i) cin += cbo[i] + cto[i];
    cin /= 8.0f;
    // wheel arches: dark patches on both flanks, door seams, grille, plates, mirrors, bumpers, chrome strip
    const float axle = mdl.wheelBase * 0.5f;
    for (int i = 0; i < 4; ++i) {
        const float sx = (i & 1) ? -1.0f : 1.0f, z = i < 2 ? axle : -axle;
        PartCylinderX(b, {sx * (hw * 0.93f), wr, z}, wr + 0.07f, 0.012f, dark, 14);
    }
    for (float sx : {-1.0f, 1.0f}) {
        PartBox(b, {sx * hw * 0.935f, y0 + lowH * 0.45f, 0.35f}, {0.012f, lowH * 0.42f, 0.012f}, dark);            // door seams
        PartBox(b, {sx * hw * 0.935f, y0 + lowH * 0.45f, -0.75f}, {0.012f, lowH * 0.42f, 0.012f}, dark);
        PartBox(b, {sx * hw * 0.94f, yb - 0.22f, -0.2f}, {0.01f, 0.012f, 1.0f}, chrome);                          // body side line
        PartBox(b, {sx * (hw * 0.86f), yb + 0.02f, zf - 0.15f}, {0.12f, 0.06f, 0.09f}, body * 0.9f);                // mirrors
    }
    PartBox(b, {0, y0 + lowH * 0.35f, hl * 0.96f}, {hw * 0.5f, lowH * 0.18f, 0.025f}, dark);                      // grille
    PartBox(b, {0, y0 + lowH * 0.35f, hl * 0.965f + 0.02f}, {hw * 0.5f, 0.012f, 0.012f}, chrome);
    PartBox(b, {0, y0 + 0.08f, hl - 0.04f}, {hw * 0.96f, 0.1f, 0.1f}, dark);                                        // bumpers
    PartBox(b, {0, y0 + 0.08f, -hl + 0.04f}, {hw * 0.98f, 0.1f, 0.1f}, dark);
    PartBox(b, {0, y0 + lowH * 0.5f, -hl - 0.01f}, {0.26f, 0.07f, 0.01f}, Col(0.93f, 0.93f, 0.9f));               // rear plate
    PartBox(b, {0, y0 + 0.2f, hl + 0.0f}, {0.26f, 0.07f, 0.01f}, Col(0.93f, 0.93f, 0.9f));                          // front plate
    if (style == 4) PartBox(b, {0, yb + cabinH + 0.1f, cabinBack}, {0.32f, 0.1f, 0.17f}, Col(0.95f, 0.95f, 0.9f)); // taxi sign
    if (style == 2) { PartBox(b, {-hw * 0.7f, yb + cabinH + 0.04f, cabinBack}, {0.025f, 0.03f, cabinLen * 0.35f}, dark); PartBox(b, {hw * 0.7f, yb + cabinH + 0.04f, cabinBack}, {0.025f, 0.03f, cabinLen * 0.35f}, dark); } // roof rails
    mdl.parts.push_back(std::move(b));

    // glass: windshield, rear window, side windows with a B pillar
    CityModelPart gl = MakePart("glass");
    gl.mesh.material = MaterialClass::Glass;
    const V3 tint = Col(0.09f, 0.14f, 0.18f);
    // faces: 0 rear (bo0,bo1,to1,to0), 1 right (bo1,bo2,to2,to1), 2 front, 3 left
    FaceInset(gl.mesh, cbo[2], cbo[3], cto[3], cto[2], 0.16f, 0.012f, tint, cin);   // windshield
    FaceInset(gl.mesh, cbo[0], cbo[1], cto[1], cto[0], 0.2f, 0.012f, tint, cin);    // rear window
    for (int side = 0; side < 2; ++side) {
        const int i0 = side == 0 ? 1 : 3, i1 = side == 0 ? 2 : 0;                    // the two bottom corners of the side face
        const V3 a0 = cbo[i0], a1 = cbo[i1], t0 = cto[i0], t1 = cto[i1];
        const float split = style == 3 ? 0.3f : 0.52f;
        auto lerp = [](V3 p, V3 q, float t) { return p + (q - p) * t; };
        const V3 m0 = lerp(a0, a1, split), mt = lerp(t0, t1, split);
        FaceInset(gl.mesh, a0, m0 - (m0 - a0) * 0.06f, mt - (mt - t0) * 0.06f, t0, 0.18f, 0.012f, tint, cin);
        FaceInset(gl.mesh, m0 + (a1 - m0) * 0.06f, a1, t1, mt + (t1 - mt) * 0.06f, 0.18f, 0.012f, tint, cin);
    }
    mdl.parts.push_back(std::move(gl));

    CityModelPart hlp = MakePart("headlights");
    hlp.mesh.material = MaterialClass::Emissive;
    for (float sx : {-1.0f, 1.0f}) {
        PartBox(hlp, {sx * (hw - 0.32f), y0 + lowH * 0.62f, hl + 0.015f}, {0.2f, 0.065f, 0.02f}, Col(0.9f, 0.88f, 0.75f), false);
    }
    mdl.parts.push_back(std::move(hlp));
    CityModelPart tl = MakePart("brakelights");
    tl.mesh.material = MaterialClass::Emissive;
    for (float sx : {-1.0f, 1.0f}) {
        PartBox(tl, {sx * (hw - 0.3f), y0 + lowH * 0.7f, -hl - 0.015f}, {0.22f, 0.06f, 0.02f}, Col(0.9f, 0.05f, 0.03f), false);
    }
    mdl.parts.push_back(std::move(tl));
    const char* names[4] = {"wheel_FL", "wheel_FR", "wheel_RL", "wheel_RR"};
    for (int i = 0; i < 4; ++i) {
        const float x = (i & 1) ? -(hw - 0.17f) : (hw - 0.17f), z = i < 2 ? axle : -axle;
        CityModelPart w = MakePart(names[i], {x, wr, z});
        w.mesh.material = MaterialClass::Paint;
        PartCylinderX(w, {x, wr, z}, wr, 0.1f, Col(0.05f, 0.05f, 0.055f), 14);
        PartCylinderX(w, {x + ((i & 1) ? -0.105f : 0.105f), wr, z}, wr * 0.62f, 0.008f, Col(0.62f, 0.64f, 0.68f), 10);
        PartCylinderX(w, {x + ((i & 1) ? -0.112f : 0.112f), wr, z}, wr * 0.18f, 0.006f, Col(0.2f, 0.2f, 0.22f), 6);
        mdl.parts.push_back(std::move(w));
    }
    return mdl;
}

CityModel BuildPedestrianModel(uint32_t variant) {
    CityModel mdl;
    static const V3 skin[] = {Col(0.96f, 0.80f, 0.69f), Col(0.78f, 0.57f, 0.42f), Col(0.55f, 0.38f, 0.27f), Col(0.36f, 0.24f, 0.17f), Col(0.88f, 0.69f, 0.55f)};
    static const V3 shirt[] = {Col(0.85f, 0.2f, 0.2f), Col(0.15f, 0.4f, 0.75f), Col(0.9f, 0.85f, 0.7f), Col(0.2f, 0.6f, 0.4f), Col(0.95f, 0.7f, 0.15f), Col(0.55f, 0.25f, 0.6f), Col(0.9f, 0.9f, 0.9f), Col(0.15f, 0.15f, 0.18f)};
    static const V3 trousers[] = {Col(0.15f, 0.2f, 0.35f), Col(0.25f, 0.22f, 0.2f), Col(0.12f, 0.12f, 0.14f), Col(0.55f, 0.5f, 0.4f), Col(0.3f, 0.3f, 0.45f)};
    static const V3 hair[] = {Col(0.08f, 0.06f, 0.05f), Col(0.35f, 0.2f, 0.1f), Col(0.75f, 0.6f, 0.3f), Col(0.5f, 0.5f, 0.5f), Col(0.55f, 0.2f, 0.1f)};
    const V3 sk = skin[variant % 5], sh = shirt[(variant / 5) % 8], tr = trousers[(variant / 40) % 5], hr = hair[(variant / 200) % 5];
    const float scale = 0.92f + 0.14f * static_cast<float>((variant / 7) % 8) / 7.0f;
    mdl.height = 1.75f * scale;
    mdl.width = 0.5f;
    mdl.length = 0.3f;
    auto mk = [&](const char* name, V3 pivot, V3 centre, V3 half, V3 col) {
        CityModelPart p = MakePart(name, pivot * scale);
        p.mesh.material = MaterialClass::Paint;
        PartBox(p, centre * scale, half * scale, col);
        return p;
    };
    mdl.parts.push_back(mk("torso", {0, 1.0f, 0}, {0, 1.2f, 0}, {0.22f, 0.3f, 0.12f}, sh));
    mdl.parts.push_back(mk("head", {0, 1.52f, 0}, {0, 1.65f, 0}, {0.1f, 0.12f, 0.1f}, sk));
    mdl.parts.push_back(mk("hair", {0, 1.52f, 0}, {0, 1.74f, -0.01f}, {0.105f, 0.05f, 0.105f}, hr));
    mdl.parts.push_back(mk("armL", {0.27f, 1.45f, 0}, {0.27f, 1.2f, 0}, {0.05f, 0.27f, 0.05f}, sh));
    mdl.parts.push_back(mk("armR", {-0.27f, 1.45f, 0}, {-0.27f, 1.2f, 0}, {0.05f, 0.27f, 0.05f}, sh));
    mdl.parts.push_back(mk("legL", {0.1f, 0.92f, 0}, {0.1f, 0.46f, 0}, {0.075f, 0.46f, 0.08f}, tr));
    mdl.parts.push_back(mk("legR", {-0.1f, 0.92f, 0}, {-0.1f, 0.46f, 0}, {0.075f, 0.46f, 0.08f}, tr));
    return mdl;
}

PedPose ComputePedPose(float stridePhase, float speed) {
    PedPose p;
    const float amp = std::clamp(speed / 1.4f, 0.0f, 1.8f) * 0.55f;
    const float ph = stridePhase * 2.0f * kPi;
    p.legL = std::sin(ph) * amp;
    p.legR = -std::sin(ph) * amp;
    p.armL = -p.legL * 0.8f;
    p.armR = -p.legR * 0.8f;
    p.bob = std::fabs(std::sin(ph)) * 0.025f * std::min(speed, 2.5f);
    p.lean = std::clamp(speed / 6.0f, 0.0f, 0.3f);
    return p;
}

} // namespace mage::city
