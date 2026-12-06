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
        if (r.a == r.b) return SetErr(error, p + "endpoints are the same node"), false;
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
    for (const RoadDesc& r : d.roads)
        j["roads"].push_back({{"a", r.a}, {"b", r.b}, {"lanes", r.lanesPerDir}, {"laneWidth", r.laneWidth},
                              {"speed", r.speedLimit}, {"sidewalk", r.sidewalk}, {"oneWay", r.oneWay}});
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
