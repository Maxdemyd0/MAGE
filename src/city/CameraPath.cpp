// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CameraPath.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace mage::city {

namespace {
template <typename T>
T CatmullRom(const T& p0, const T& p1, const T& p2, const T& p3, float t) {
    const float t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}
float Smooth(float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }
} // namespace

bool CameraPath::Valid() const {
    if (keys.empty()) return false;
    for (size_t i = 1; i < keys.size(); ++i)
        if (!(keys[i].time > keys[i - 1].time)) return false;
    for (const CameraKey& k : keys)
        if (!std::isfinite(k.position.x + k.position.y + k.position.z + k.target.x + k.target.y + k.target.z) || !(k.fovDegrees > 5.0f && k.fovDegrees < 150.0f)) return false;
    return true;
}

CameraPose CameraPath::Sample(float t) const {
    CameraPose out;
    if (keys.empty()) return out;
    if (keys.size() == 1) return {keys[0].position, keys[0].target, keys[0].fovDegrees};
    const float dur = Duration();
    if (loop && dur > 0.0f) t = std::fmod(std::fmod(t, dur) + dur, dur);
    t = std::clamp(t, keys.front().time, keys.back().time);
    size_t i = 0;
    while (i + 2 < keys.size() && t > keys[i + 1].time) ++i;
    const float span = keys[i + 1].time - keys[i].time;
    const float u = span > 1e-6f ? (t - keys[i].time) / span : 0.0f;
    auto at = [&](long idx) -> const CameraKey& {
        if (idx < 0) return keys.front();
        if (idx >= static_cast<long>(keys.size())) return keys.back();
        return keys[idx];
    };
    const CameraKey &k0 = at(static_cast<long>(i) - 1), &k1 = keys[i], &k2 = keys[i + 1], &k3 = at(static_cast<long>(i) + 2);
    out.position = CatmullRom(k0.position, k1.position, k2.position, k3.position, u);
    out.target = CatmullRom(k0.target, k1.target, k2.target, k3.target, u);
    out.fovDegrees = std::clamp(CatmullRom(k0.fovDegrees, k1.fovDegrees, k2.fovDegrees, k3.fovDegrees, u), 10.0f, 140.0f);
    return out;
}

float ShowcaseSequence::TotalDuration() const {
    float t = 0.0f;
    for (const ShowcaseShot& s : shots) t += s.duration;
    return t;
}

ShowcaseState ShowcaseSequence::Evaluate(float t) const {
    ShowcaseState st;
    if (shots.empty()) { st.finished = true; return st; }
    const float total = TotalDuration();
    if (loop && total > 0.0f) t = std::fmod(std::fmod(t, total) + total, total);
    else if (t >= total) { st.finished = true; t = total - 1e-4f; }
    float acc = 0.0f;
    size_t i = 0;
    for (; i + 1 < shots.size(); ++i) {
        if (t < acc + shots[i].duration) break;
        acc += shots[i].duration;
    }
    const ShowcaseShot& s = shots[i];
    st.shot = static_cast<int>(i);
    st.localTime = std::clamp(t - acc, 0.0f, s.duration);
    const float pathT = s.duration > 0.0f ? st.localTime / s.duration * s.path.Duration() : 0.0f;
    st.pose = s.path.Sample(pathT);
    const float u = s.duration > 0.0f ? st.localTime / s.duration : 0.0f;
    st.hour = s.hourEnd >= 0.0f ? s.hour + (s.hourEnd - s.hour) * u : s.hour;
    st.rain = s.rain;
    const float f = std::min(s.fade, s.duration * 0.5f);
    float black = 0.0f;
    if (f > 1e-4f) {
        black = std::max(1.0f - Smooth(st.localTime / f), 1.0f - Smooth((s.duration - st.localTime) / f));
    }
    st.blackAlpha = std::clamp(black, 0.0f, 1.0f);
    return st;
}

bool ShowcaseSequence::Parse(const std::string& text, ShowcaseSequence& out, std::string* error) {
    using nlohmann::json;
    auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("shots") || !j["shots"].is_array()) return fail("showcase: needs a shots array");
    ShowcaseSequence seq;
    seq.loop = j.value("loop", true);
    auto vec3 = [&](const json& v, glm::vec3& o) {
        if (!v.is_array() || v.size() != 3) return false;
        o = {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
        return true;
    };
    try {
        for (const json& sj : j["shots"]) {
            ShowcaseShot s;
            s.name = sj.value("name", std::string("shot"));
            s.hour = sj.value("hour", 12.0f);
            s.hourEnd = sj.value("hourEnd", -1.0f);
            s.rain = sj.value("rain", 0.0f);
            s.duration = sj.value("duration", 10.0f);
            s.fade = sj.value("fade", 1.0f);
            s.path.loop = false;
            if (!sj.contains("keys") || !sj["keys"].is_array()) return fail("showcase shot '" + s.name + "': needs keys");
            for (const json& kj : sj["keys"]) {
                CameraKey k;
                k.time = kj.value("t", 0.0f);
                k.fovDegrees = kj.value("fov", 60.0f);
                if (!kj.contains("pos") || !vec3(kj["pos"], k.position) || !kj.contains("target") || !vec3(kj["target"], k.target))
                    return fail("showcase shot '" + s.name + "': key needs pos and target [x,y,z]");
                s.path.keys.push_back(k);
            }
            if (!s.path.Valid()) return fail("showcase shot '" + s.name + "': keys must have increasing times and finite values");
            if (!(s.duration > 0.1f)) return fail("showcase shot '" + s.name + "': duration too short");
            if (s.rain < 0.0f || s.rain > 1.0f) return fail("showcase shot '" + s.name + "': rain must be 0..1");
            seq.shots.push_back(std::move(s));
        }
    } catch (const std::exception& e) {
        return fail(std::string("showcase: ") + e.what());
    }
    if (seq.shots.empty()) return fail("showcase: no shots");
    out = std::move(seq);
    return true;
}

bool ShowcaseSequence::Load(const std::string& path, ShowcaseSequence& out, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (error) *error = "cannot open " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    return Parse(ss.str(), out, error);
}

std::string ShowcaseSequence::Serialize() const {
    using nlohmann::json;
    json j;
    j["loop"] = loop;
    j["shots"] = json::array();
    for (const ShowcaseShot& s : shots) {
        json sj = {{"name", s.name}, {"hour", s.hour}, {"rain", s.rain}, {"duration", s.duration}, {"fade", s.fade}};
        if (s.hourEnd >= 0.0f) sj["hourEnd"] = s.hourEnd;
        sj["keys"] = json::array();
        for (const CameraKey& k : s.path.keys)
            sj["keys"].push_back({{"t", k.time}, {"pos", {k.position.x, k.position.y, k.position.z}}, {"target", {k.target.x, k.target.y, k.target.z}}, {"fov", k.fovDegrees}});
        j["shots"].push_back(sj);
    }
    return j.dump(1);
}

} // namespace mage::city
