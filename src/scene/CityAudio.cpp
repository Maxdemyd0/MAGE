// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/CityAudio.h"

#include "audio/AudioEngine.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace mage {

namespace {

constexpr uint32_t kRate = 48000;
constexpr float kPi2 = 6.28318530718f;

// Two-tone car horn with soft attack / release (original, synthesized).
std::vector<float> SynthHorn() {
    std::vector<float> s(kRate * 6 / 10);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / kRate;
        const float env = std::min({1.0f, t / 0.02f, (0.6f - t) / 0.06f});
        auto reed = [&](float f) { return std::sin(kPi2 * f * t) + 0.5f * std::sin(kPi2 * 2.0f * f * t) + 0.25f * std::sin(kPi2 * 3.0f * f * t); };
        s[i] = 0.18f * std::max(0.0f, env) * (reed(405.0f) + reed(508.0f));
    }
    return s;
}

// Short brake squeal: a wavering high partial over filtered noise.
std::vector<float> SynthSqueal() {
    std::vector<float> s(kRate / 2);
    uint32_t seed = 0x9e3779b9u;
    float phase = 0.0f, low = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / kRate;
        seed = seed * 1664525u + 1013904223u;
        const float noise = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
        low += 0.35f * (noise - low);
        phase += kPi2 * (2300.0f + 90.0f * std::sin(kPi2 * 23.0f * t)) / kRate;
        const float env = std::min(1.0f, t / 0.03f) * std::exp(-3.0f * t);
        s[i] = env * (0.22f * std::sin(phase) + 0.12f * (noise - low));
    }
    return s;
}

const char* SurfaceName(CitySurface s) {
    switch (s) {
    case CitySurface::Asphalt: return "asphalt";
    case CitySurface::Grass: return "grass";
    case CitySurface::Gravel: return "gravel";
    default: return "concrete";
    }
}

} // namespace

bool CityAudio::Init(AudioEngine& audio) {
    if (!audio.Ready()) return false;
    if (!audio.HasSound("city://horn")) audio.RegisterSound("city://horn", SynthHorn(), 1, kRate);
    if (!audio.HasSound("city://brake_squeal")) audio.RegisterSound("city://brake_squeal", SynthSqueal(), 1, kRate);
    return true;
}

void CityAudio::SetDowntown(AudioEngine& audio, const glm::vec2& centre, float radius) {
    if (!audio.Ready()) return;
    if (m_zone) audio.RemoveZone(m_zone);
    AcousticZoneDesc z;
    z.name = "downtown_street";
    z.min = {centre.x - radius, -2.0f, centre.y - radius};
    z.max = {centre.x + radius, 40.0f, centre.y + radius};
    z.reverb = ReverbPreset("street");
    z.fade = 25.0f;
    z.indoor = false;
    m_zone = audio.AddZone(z);
}

void CityAudio::Update(AudioEngine& audio, const glm::vec3& listener, const std::vector<CityVehicleSound>& vehicles, float rain, float dt) {
    if (!audio.Ready() || dt <= 0.0f) return;
    for (auto& kv : m_history) kv.second.seen = false;
    for (auto& kv : m_tyres) kv.second.seen = false;

    std::vector<std::pair<float, const CityVehicleSound*>> moving;
    uint32_t nearby = 0;
    for (const CityVehicleSound& v : vehicles) {
        const float d = glm::distance(v.position, listener);
        if (d < 80.0f && !v.parked) ++nearby;

        // Acceleration from the speed history (smoothed): load colouring of the engine and brake squeal.
        History& h = m_history[v.id];
        const bool known = h.speed > 0.0f || h.accel != 0.0f;
        const float raw = known ? std::clamp((v.speed - h.speed) / dt, -12.0f, 12.0f) : 0.0f;
        h.accel += (raw - h.accel) * std::min(1.0f, dt * 8.0f);
        h.speed = v.speed;
        h.seen = true;
        h.squealCooldown = std::max(0.0f, h.squealCooldown - dt);
        if (v.engineEmitter && audio.IsValid(v.engineEmitter)) {
            const float load = std::clamp(h.accel / 2.5f, 0.0f, 1.0f);
            audio.SetEmitterLowpass(v.engineEmitter, 2600.0f + 11000.0f * load);   // dull when coasting, bright under throttle
        }
        if (h.accel < -3.8f && v.speed > 3.0f && h.squealCooldown == 0.0f && d < kTyreRange) {
            EmitterDesc e;
            e.file = "city://brake_squeal";
            e.bus = AudioBus::Vehicles;
            e.volume = 0.35f;
            e.position = v.position;
            e.destroyWhenDone = true;
            e.outdoor = true;
            e.attenuation.minDistance = 3.0f;
            e.attenuation.maxDistance = 60.0f;
            if (audio.CreateEmitter(e)) ++m_stats.squeals;
            h.squealCooldown = 2.5f;
        }
        if (!v.parked && v.speed > 0.8f && d < kTyreRange) moving.push_back({d, &v});
    }
    std::erase_if(m_history, [](const auto& kv) { return !kv.second.seen; });

    // Tyre noise on the nearest moving vehicles only; wet tyres when the road is wet.
    std::sort(moving.begin(), moving.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (moving.size() > kMaxTyreEmitters) moving.resize(kMaxTyreEmitters);
    const bool wet = rain > 0.15f;
    for (const auto& [d, v] : moving) {
        Tyre& t = m_tyres[v->id];
        if (t.emitter && (t.wet != wet || !audio.IsValid(t.emitter))) { audio.DestroyEmitter(t.emitter); t.emitter = 0; }
        if (!t.emitter) {
            EmitterDesc e;
            e.file = wet ? "mage://tire_wet_loop" : "mage://tire_roll_loop";
            e.bus = AudioBus::Vehicles;
            e.loop = true;
            e.volume = 0.0f;
            e.position = v->position;
            e.outdoor = true;
            e.priority = 110;
            e.attenuation.minDistance = 3.0f;
            e.attenuation.maxDistance = kTyreRange;
            t.emitter = audio.CreateEmitter(e);
            t.wet = wet;
        }
        t.seen = true;
        const float k = std::clamp(v->speed / 18.0f, 0.0f, 1.0f);
        audio.SetEmitterTransform(t.emitter, v->position, glm::length(v->velocity) > 0.1f ? glm::normalize(v->velocity) : glm::vec3(0, 0, 1));
        audio.SetEmitterVelocity(t.emitter, v->velocity);
        audio.SetEmitterVolume(t.emitter, (wet ? 0.75f : 0.55f) * k);
        audio.SetEmitterPitch(t.emitter, 0.75f + 0.55f * k);
    }
    for (auto it = m_tyres.begin(); it != m_tyres.end();) {
        if (it->second.seen) { ++it; continue; }
        if (it->second.emitter) audio.DestroyEmitter(it->second.emitter);
        it = m_tyres.erase(it);
    }

    // Distant traffic bed: follows how many vehicles are actually moving around the listener.
    if (!m_bed || !audio.IsValid(m_bed)) {
        EmitterDesc e;
        e.file = "mage://city_loop";
        e.bus = AudioBus::Ambience;
        e.loop = true;
        e.spatial = false;
        e.occlusion = false;
        e.volume = 0.0f;
        e.priority = 160;
        m_bed = audio.CreateEmitter(e);
    }
    audio.SetEmitterVolume(m_bed, 0.30f * std::clamp(static_cast<float>(nearby) / 24.0f, 0.0f, 1.0f));
    m_stats.tyreEmitters = static_cast<uint32_t>(m_tyres.size());
    m_stats.nearbyVehicles = nearby;
}

void CityAudio::Footstep(AudioEngine& audio, const glm::vec3& position, CitySurface surface, float rain) {
    if (!audio.Ready()) return;
    const uint32_t n = m_stepCounter++;
    EmitterDesc e;
    e.file = std::format("mage://footstep/{}/{}", SurfaceName(surface), n % 4);
    e.bus = AudioBus::Footsteps;
    e.volume = 0.22f;
    e.pitch = 0.94f + 0.03f * static_cast<float>((n * 7) % 5);
    e.position = position;
    e.destroyWhenDone = true;
    e.outdoor = true;
    e.priority = 80;
    e.attenuation.minDistance = 1.5f;
    e.attenuation.maxDistance = 28.0f;
    if (audio.CreateEmitter(e)) ++m_stats.footsteps;
    if (rain > 0.15f) {
        e.file = std::format("mage://footstep/wet/{}", (n + 1) % 4);
        e.volume = 0.18f * std::min(1.0f, rain * 1.5f);
        audio.CreateEmitter(e);
    }
}

void CityAudio::Horn(AudioEngine& audio, const glm::vec3& position) {
    if (!audio.Ready()) return;
    EmitterDesc e;
    e.file = "city://horn";
    e.bus = AudioBus::Vehicles;
    e.volume = 0.5f;
    e.position = position;
    e.destroyWhenDone = true;
    e.outdoor = true;
    e.priority = 190;
    e.attenuation.minDistance = 5.0f;
    e.attenuation.maxDistance = 90.0f;
    if (audio.CreateEmitter(e)) ++m_stats.horns;
}

void CityAudio::Shutdown(AudioEngine& audio) {
    for (auto& kv : m_tyres)
        if (kv.second.emitter) audio.DestroyEmitter(kv.second.emitter);
    m_tyres.clear();
    m_history.clear();
    if (m_bed) audio.DestroyEmitter(m_bed);
    m_bed = 0;
    if (m_zone) audio.RemoveZone(m_zone);
    m_zone = 0;
    m_stats = {};
}

} // namespace mage
