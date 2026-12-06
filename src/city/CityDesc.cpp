// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CityDesc.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

namespace mage::city {

using json = nlohmann::json;

static void SetErr(std::string* e, const std::string& m) {
    if (e) *e = m;
}

static const char* KindName(PoiKind k) {
    switch (k) {
    case PoiKind::Home: return "home";
    case PoiKind::Work: return "work";
    case PoiKind::Shop: return "shop";
    case PoiKind::Park: return "park";
    case PoiKind::Transit: return "transit";
    }
    return "shop";
}

static bool ParseKind(const std::string& s, PoiKind& k) {
    if (s == "home") k = PoiKind::Home;
    else if (s == "work") k = PoiKind::Work;
    else if (s == "shop") k = PoiKind::Shop;
    else if (s == "park") k = PoiKind::Park;
    else if (s == "transit") k = PoiKind::Transit;
    else return false;
    return true;
}

static bool ReadVec2(const json& j, Vec2& v) {
    if (!j.is_array() || j.size() != 2 || !j[0].is_number() || !j[1].is_number()) return false;
    v = {j[0].get<float>(), j[1].get<float>()};
    return true;
}

namespace {
Vec2 CatmullRom(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float t) {
    const float t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}
} // namespace

CityDesc ExpandCurves(const CityDesc& in) {
    bool any = false;
    for (const RoadDesc& r : in.roads) any |= !r.via.empty();
    if (!any) return in;
    CityDesc out = in;
    out.roads.clear();
    out.parking.clear();
    out.crossings.clear();
    struct Chain { std::vector<uint32_t> segs; std::vector<float> cum; float total = 0.0f; };
    std::vector<Chain> chains(in.roads.size());
    constexpr float kSeg = 12.0f;
    for (size_t ri = 0; ri < in.roads.size(); ++ri) {
        const RoadDesc& r = in.roads[ri];
        Chain& ch = chains[ri];
        if (r.via.empty()) {
            ch.segs.push_back(static_cast<uint32_t>(out.roads.size()));
            ch.cum = {0.0f, glm::distance(in.nodes[r.a].pos, in.nodes[r.b].pos)};
            ch.total = ch.cum.back();
            out.roads.push_back(r);
            continue;
        }
        std::vector<Vec2> ctrl;
        ctrl.push_back(in.nodes[r.a].pos);
        for (const Vec2& v : r.via) ctrl.push_back(v);
        ctrl.push_back(in.nodes[r.b].pos);
        std::vector<Vec2> pts{ctrl.front()};
        for (size_t i = 0; i + 1 < ctrl.size(); ++i) {
            const Vec2 p0 = i == 0 ? ctrl[0] * 2.0f - ctrl[1] : ctrl[i - 1], p3 = i + 2 >= ctrl.size() ? ctrl.back() * 2.0f - ctrl[ctrl.size() - 2] : ctrl[i + 2];
            const int n = std::max(1, static_cast<int>(std::ceil(glm::distance(ctrl[i], ctrl[i + 1]) / kSeg)));
            for (int k = 1; k <= n; ++k) pts.push_back(k == n ? ctrl[i + 1] : CatmullRom(p0, ctrl[i], ctrl[i + 1], p3, static_cast<float>(k) / n));
        }
        // the end segments must be long enough for the intersection set-back of a real node
        constexpr float kEnd = 30.0f;
        while (pts.size() > 2 && glm::distance(pts[1], pts[0]) < kEnd) pts.erase(pts.begin() + 1);
        while (pts.size() > 2 && glm::distance(pts[pts.size() - 2], pts.back()) < kEnd) pts.erase(pts.end() - 2);
        uint32_t prev = r.a;
        ch.cum.push_back(0.0f);
        for (size_t i = 1; i < pts.size(); ++i) {
            uint32_t next = r.b;
            if (i + 1 < pts.size()) {
                NodeDesc nd;
                nd.pos = pts[i];
                nd.bend = true;
                nd.signal = SignalMode::Off;
                out.nodes.push_back(nd);
                next = static_cast<uint32_t>(out.nodes.size() - 1);
            }
            RoadDesc seg = r;
            seg.via.clear();
            seg.a = prev;
            seg.b = next;
            seg.group = static_cast<uint32_t>(ri);
            ch.segs.push_back(static_cast<uint32_t>(out.roads.size()));
            ch.total += glm::distance(pts[i - 1], pts[i]);
            ch.cum.push_back(ch.total);
            out.roads.push_back(seg);
            prev = next;
        }
    }
    auto locate = [&](RoadId road, float t, uint32_t& seg, float& local) {
        const Chain& ch = chains[road];
        const float d = std::clamp(t, 0.0f, 1.0f) * ch.total;
        size_t k = 0;
        while (k + 1 < ch.segs.size() && d > ch.cum[k + 1]) ++k;
        seg = ch.segs[k];
        const float len = ch.cum[k + 1] - ch.cum[k];
        local = len > 1e-3f ? std::clamp((d - ch.cum[k]) / len, 0.12f, 0.88f) : 0.5f;
    };
    for (ParkingDesc p : in.parking) {
        if (p.road >= in.roads.size()) continue;
        locate(p.road, p.t, p.road, p.t);
        out.parking.push_back(p);
    }
    for (CrossingDesc c : in.crossings) {
        if (c.road >= in.roads.size()) continue;
        locate(c.road, c.t, c.road, c.t);
        out.crossings.push_back(c);
    }
    return out;
}

bool ValidateCityDesc(const CityDesc& d, std::string* error) {
    if (d.nodes.empty()) return SetErr(error, "city has no nodes"), false;
    if (d.roads.empty()) return SetErr(error, "city has no roads"), false;
    if (!(d.timing.green > 1.0f) || !(d.timing.yellow >= 0.0f) || !(d.timing.allRed >= 0.0f))
        return SetErr(error, "bad signal timing"), false;
    for (size_t i = 0; i < d.nodes.size(); ++i)
        if (!std::isfinite(d.nodes[i].pos.x) || !std::isfinite(d.nodes[i].pos.y))
            return SetErr(error, "node " + std::to_string(i) + ": non-finite position"), false;
    for (size_t i = 0; i < d.roads.size(); ++i) {
        const RoadDesc& r = d.roads[i];
        const std::string p = "road " + std::to_string(i) + ": ";
        if (r.a >= d.nodes.size() || r.b >= d.nodes.size()) return SetErr(error, p + "node index out of range"), false;
        if (r.a == r.b && r.via.empty()) return SetErr(error, p + "endpoints are the same node"), false;
        for (const Vec2& v : r.via)
            if (!std::isfinite(v.x) || !std::isfinite(v.y)) return SetErr(error, p + "non-finite via point"), false;
        if (r.lanesPerDir < 1 || r.lanesPerDir > 4) return SetErr(error, p + "lanes must be 1..4"), false;
        if (!(r.laneWidth >= 2.0f && r.laneWidth <= 6.0f)) return SetErr(error, p + "laneWidth must be 2..6"), false;
        if (!(r.speedLimit > 1.0f && r.speedLimit < 60.0f)) return SetErr(error, p + "speed must be 1..60 m/s"), false;
        if (!(r.sidewalk >= 0.5f && r.sidewalk <= 10.0f)) return SetErr(error, p + "sidewalk must be 0.5..10"), false;
        if (glm::distance(d.nodes[r.a].pos, d.nodes[r.b].pos) < 1.0f) return SetErr(error, p + "zero length"), false;
    }
    for (size_t i = 0; i < d.parking.size(); ++i) {
        const ParkingDesc& p = d.parking[i];
        const std::string m = "parking " + std::to_string(i) + ": ";
        if (p.road >= d.roads.size()) return SetErr(error, m + "road index out of range"), false;
        if (p.side != 1 && p.side != -1) return SetErr(error, m + "side must be +1 or -1"), false;
        if (!(p.t >= 0.0f && p.t <= 1.0f) || !(p.length > 2.0f && p.length < 20.0f)) return SetErr(error, m + "bad t/length"), false;
        if (p.side == -1 && d.roads[p.road].oneWay) return SetErr(error, m + "side -1 on a one-way road"), false;
    }
    for (size_t i = 0; i < d.crossings.size(); ++i) {
        const CrossingDesc& c = d.crossings[i];
        if (c.road >= d.roads.size()) return SetErr(error, "crossing " + std::to_string(i) + ": road index out of range"), false;
        if (!(c.t >= 0.0f && c.t <= 1.0f)) return SetErr(error, "crossing " + std::to_string(i) + ": bad t"), false;
    }
    for (size_t i = 0; i < d.pois.size(); ++i)
        if (!std::isfinite(d.pois[i].pos.x) || !std::isfinite(d.pois[i].pos.y))
            return SetErr(error, "poi " + std::to_string(i) + ": non-finite position"), false;
    return true;
}

bool ParseCityDesc(const std::string& text, CityDesc& out, std::string* error) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return SetErr(error, "not valid JSON"), false;
    if (j.value("version", 0) != 1) return SetErr(error, "unsupported or missing version (expected 1)"), false;
    CityDesc d;
    if (j.contains("signalTiming") && j["signalTiming"].is_object()) {
        const json& t = j["signalTiming"];
        d.timing.green = t.value("green", d.timing.green);
        d.timing.yellow = t.value("yellow", d.timing.yellow);
        d.timing.allRed = t.value("allRed", d.timing.allRed);
    }
    if (!j.contains("nodes") || !j["nodes"].is_array()) return SetErr(error, "missing nodes array"), false;
    for (const json& n : j["nodes"]) {
        NodeDesc nd;
        if (!n.is_object() || !n.contains("pos") || !ReadVec2(n["pos"], nd.pos)) return SetErr(error, "node needs pos [x,z]"), false;
        const std::string s = n.value("signal", std::string("auto"));
        if (s == "auto") nd.signal = SignalMode::Auto;
        else if (s == "on") nd.signal = SignalMode::On;
        else if (s == "off") nd.signal = SignalMode::Off;
        else return SetErr(error, "node signal must be auto|on|off"), false;
        nd.signalOffset = n.value("offset", 0.0f);
        d.nodes.push_back(nd);
    }
    if (!j.contains("roads") || !j["roads"].is_array()) return SetErr(error, "missing roads array"), false;
    for (const json& r : j["roads"]) {
        RoadDesc rd;
        if (!r.is_object() || !r.contains("a") || !r.contains("b") || !r["a"].is_number_integer() || !r["b"].is_number_integer())
            return SetErr(error, "road needs integer a and b"), false;
        rd.a = r["a"].get<NodeId>();
        rd.b = r["b"].get<NodeId>();
        rd.lanesPerDir = r.value("lanes", rd.lanesPerDir);
        rd.laneWidth = r.value("laneWidth", rd.laneWidth);
        rd.speedLimit = r.value("speed", rd.speedLimit);
        rd.sidewalk = r.value("sidewalk", rd.sidewalk);
        rd.oneWay = r.value("oneWay", false);
        if (r.contains("via")) {
            if (!r["via"].is_array()) return SetErr(error, "road via must be an array of [x,z]"), false;
            for (const json& v : r["via"]) {
                Vec2 q;
                if (!ReadVec2(v, q)) return SetErr(error, "road via needs [x,z] points"), false;
                rd.via.push_back(q);
            }
        }
        d.roads.push_back(rd);
    }
    if (j.contains("parking")) {
        for (const json& p : j["parking"]) {
            ParkingDesc pd;
            if (!p.is_object() || !p.contains("road")) return SetErr(error, "parking needs road"), false;
            pd.road = p["road"].get<RoadId>();
            pd.side = p.value("side", 1);
            pd.t = p.value("t", 0.5f);
            pd.length = p.value("length", 6.0f);
            d.parking.push_back(pd);
        }
    }
    if (j.contains("crossings")) {
        for (const json& c : j["crossings"]) {
            CrossingDesc cd;
            if (!c.is_object() || !c.contains("road")) return SetErr(error, "crossing needs road"), false;
            cd.road = c["road"].get<RoadId>();
            cd.t = c.value("t", 0.5f);
            d.crossings.push_back(cd);
        }
    }
    if (j.contains("pois")) {
        for (const json& p : j["pois"]) {
            PoiDesc pd;
            if (!p.is_object() || !p.contains("pos") || !ReadVec2(p["pos"], pd.pos)) return SetErr(error, "poi needs pos [x,z]"), false;
            if (!ParseKind(p.value("kind", std::string("shop")), pd.kind)) return SetErr(error, "unknown poi kind"), false;
            pd.shelter = p.value("shelter", pd.kind == PoiKind::Shop || pd.kind == PoiKind::Home || pd.kind == PoiKind::Work);
            d.pois.push_back(pd);
        }
    }
    if (!ValidateCityDesc(d, error)) return false;
    out = std::move(d);
    return true;
}

std::string SerializeCityDesc(const CityDesc& d) {
    json j;
    j["version"] = 1;
    j["signalTiming"] = {{"green", d.timing.green}, {"yellow", d.timing.yellow}, {"allRed", d.timing.allRed}};
    j["nodes"] = json::array();
    for (const NodeDesc& n : d.nodes) {
        const char* m = n.signal == SignalMode::Auto ? "auto" : n.signal == SignalMode::On ? "on" : "off";
        j["nodes"].push_back({{"pos", {n.pos.x, n.pos.y}}, {"signal", m}, {"offset", n.signalOffset}});
    }
    j["roads"] = json::array();
    for (const RoadDesc& r : d.roads) {
        json rj = {{"a", r.a}, {"b", r.b}, {"lanes", r.lanesPerDir}, {"laneWidth", r.laneWidth},
                   {"speed", r.speedLimit}, {"sidewalk", r.sidewalk}, {"oneWay", r.oneWay}};
        if (!r.via.empty()) {
            rj["via"] = json::array();
            for (const Vec2& v : r.via) rj["via"].push_back({v.x, v.y});
        }
        j["roads"].push_back(rj);
    }
    j["parking"] = json::array();
    for (const ParkingDesc& p : d.parking) j["parking"].push_back({{"road", p.road}, {"side", p.side}, {"t", p.t}, {"length", p.length}});
    j["crossings"] = json::array();
    for (const CrossingDesc& c : d.crossings) j["crossings"].push_back({{"road", c.road}, {"t", c.t}});
    j["pois"] = json::array();
    for (const PoiDesc& p : d.pois) j["pois"].push_back({{"pos", {p.pos.x, p.pos.y}}, {"kind", KindName(p.kind)}, {"shelter", p.shelter}});
    return j.dump(1);
}

bool LoadCityDescFile(const std::string& path, CityDesc& out, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return SetErr(error, "cannot open " + path), false;
    std::stringstream ss;
    ss << f.rdbuf();
    return ParseCityDesc(ss.str(), out, error);
}

bool SaveCityDescFile(const std::string& path, const CityDesc& desc, std::string* error) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return SetErr(error, "cannot write " + path), false;
    f << SerializeCityDesc(desc);
    return f.good();
}

} // namespace mage::city
