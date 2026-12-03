// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "environment/EnvironmentAudio.h"
#include "environment/Environment.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace mage {

namespace {
float Smooth(float current, float target, float dt, float rate) { return current + (target - current) * (1.0f - std::exp(-dt * rate)); }
AudioBus BusFromName(const std::string& s) {
    for (int i = 0; i < static_cast<int>(AudioBus::Count); ++i)
        if (s == AudioBusName(static_cast<AudioBus>(i))) return static_cast<AudioBus>(i);
    return AudioBus::Ambience;
}
} // namespace

void EnvironmentAudio::Init(AudioEngine& audio, EnvironmentSystem& environment) {
    m_audio = &audio;
    m_env = &environment;
    if (!audio.Ready()) return;
    m_rain = Loop("mage://rain_loop", AudioBus::Ambience, 0.0f, true, 200);
    m_wind = Loop("mage://wind_loop", AudioBus::Ambience, 0.0f, true, 190);
    m_birds = Loop("mage://birds_loop", AudioBus::Ambience, 0.0f, true, 150);
    m_crickets = Loop("mage://crickets_loop", AudioBus::Ambience, 0.0f, true, 150);
    m_city = Loop("mage://city_loop", AudioBus::Ambience, 0.0f, true, 140);
    m_underwater = Loop("mage://underwater_loop", AudioBus::Ambience, 0.0f, false, 210);
    m_configDirty = true;
}

void EnvironmentAudio::Shutdown() {
    if (!m_audio) return;
    for (EmitterHandle h : {m_rain, m_wind, m_birds, m_crickets, m_city, m_underwater}) m_audio->DestroyEmitter(h);
    for (EmitterHandle h : m_waterLaps) m_audio->DestroyEmitter(h);
    for (auto& [id, v] : m_vehicles) for (EmitterHandle h : {v.engine, v.roll, v.wet, v.skid}) m_audio->DestroyEmitter(h);
    for (Placed& p : m_placed) m_audio->DestroyEmitter(p.emitter);
    for (ZoneHandle z : m_zones) m_audio->RemoveZone(z);
    m_waterLaps.clear();
    m_vehicles.clear();
    m_placed.clear();
    m_zones.clear();
    m_rain = m_wind = m_birds = m_crickets = m_city = m_underwater = 0;
    m_audio = nullptr;
}

EmitterHandle EnvironmentAudio::Loop(const std::string& file, AudioBus bus, float volume, bool outdoor, int priority) {
    EmitterDesc d;
    d.file = file;
    d.bus = bus;
    d.loop = true;
    d.volume = volume;
    d.outdoor = outdoor;
    d.priority = priority;
    d.spatial = true;
    d.occlusion = false;
    d.spread = 1.0f;
    d.reverbSend = 0.3f;
    d.attenuation.model = Attenuation::None;
    d.areaHalfExtents = glm::vec3(400.0f, 200.0f, 400.0f); // the bed surrounds the listener
    return m_audio->CreateEmitter(d);
}

void EnvironmentAudio::SyncConfig() {
    m_configDirty = false;
    const EnvironmentConfig& cfg = m_env->Config();
    // Placed sounds: keep the ones whose config is unchanged, rebuild the rest.
    std::vector<Placed> keep;
    for (Placed& p : m_placed) {
        auto it = std::find_if(cfg.sounds.begin(), cfg.sounds.end(), [&](const AudioEmitterConfig& s) {
            return s.name == p.config.name && s.file == p.config.file && s.position == p.config.position && s.volume == p.config.volume &&
                   s.areaHalfExtents == p.config.areaHalfExtents && s.maxDistance == p.config.maxDistance && s.timeOfDay == p.config.timeOfDay;
        });
        if (it != cfg.sounds.end()) keep.push_back(p);
        else m_audio->DestroyEmitter(p.emitter);
    }
    m_placed = std::move(keep);
    for (const AudioEmitterConfig& s : cfg.sounds) {
        if (std::any_of(m_placed.begin(), m_placed.end(), [&](const Placed& p) { return p.config.name == s.name && p.config.file == s.file && p.config.position == s.position; }))
            continue;
        EmitterDesc d;
        d.file = s.file;
        d.bus = BusFromName(s.bus);
        d.loop = true;
        d.volume = 0.0f;
        d.position = s.position;
        d.areaHalfExtents = s.areaHalfExtents;
        d.outdoor = s.outdoor;
        d.attenuation.minDistance = s.minDistance;
        d.attenuation.maxDistance = s.maxDistance;
        d.priority = 120;
        Placed p;
        p.emitter = m_audio->CreateEmitter(d);
        p.config = s;
        if (p.emitter) m_placed.push_back(p);
    }
    // Zones (rebuilt; they are cheap).
    for (ZoneHandle z : m_zones) m_audio->RemoveZone(z);
    m_zones.clear();
    for (const AcousticZoneConfig& z : cfg.acousticZones) {
        AcousticZoneDesc d;
        d.name = z.name;
        d.min = z.min;
        d.max = z.max;
        d.fade = z.fade;
        d.priority = z.priority;
        d.indoor = z.indoor;
        if (z.preset == "auto" && m_measure) d.reverb = m_measure((z.min + z.max) * 0.5f, (z.max - z.min) * 0.5f);
        else d.reverb = ReverbPreset(z.preset);
        m_zones.push_back(m_audio->AddZone(d));
    }
    // Water: one lapping bed per body along its footprint.
    for (EmitterHandle h : m_waterLaps) m_audio->DestroyEmitter(h);
    m_waterLaps.clear();
    for (size_t i = 0; i < cfg.water.size(); ++i) {
        const WaterBodyDesc& w = cfg.water[i];
        EmitterDesc d;
        d.file = "mage://water_lap_loop";
        d.bus = AudioBus::Ambience;
        d.loop = true;
        d.volume = 0.0f;
        d.position = glm::vec3((w.min.x + w.max.x) * 0.5f, w.surfaceHeight, (w.min.y + w.max.y) * 0.5f);
        d.areaHalfExtents = glm::vec3((w.max.x - w.min.x) * 0.5f, 0.5f, (w.max.y - w.min.y) * 0.5f);
        d.attenuation.minDistance = 2.0f;
        d.attenuation.maxDistance = 45.0f;
        d.outdoor = true;
        d.priority = 110;
        m_waterLaps.push_back(m_audio->CreateEmitter(d));
    }
    m_stats.placedSounds = static_cast<uint32_t>(m_placed.size());
    m_stats.zones = static_cast<uint32_t>(m_zones.size());
}

void EnvironmentAudio::Update(float dt, const glm::vec3& listener, bool sheltered) {
    if (!m_audio || !m_audio->Ready()) return;
    if (m_configDirty) SyncConfig();
    const EnvironmentState& st = m_env->State();
    const WeatherState& w = st.weather;
    for (EmitterHandle h : {m_rain, m_wind, m_birds, m_crickets, m_city, m_underwater}) m_audio->SetEmitterTransform(h, listener, {0, 0, 1});

    // Under the water surface: everything muffled, bubbling bed.
    const WaterSample water = m_env->SampleWater(listener);
    const bool underwater = water.inside && water.depth > 0.05f;
    m_audio->SetMasterLowpass(underwater ? 520.0f : 20000.0f);
    m_audio->SetEmitterVolume(m_underwater, underwater ? 0.7f : 0.0f);

    // Shelter (a roof above, but no zone): muffle the outdoor beds like an indoor zone would.
    m_shelterSmooth = Smooth(m_shelterSmooth, sheltered && !m_audio->ListenerIndoor() ? 1.0f : 0.0f, dt, 3.0f);
    const float shelterGain = 1.0f - 0.55f * m_shelterSmooth;
    const float shelterLp = std::exp(std::log(20000.0f) + (std::log(1200.0f) - std::log(20000.0f)) * m_shelterSmooth);

    const float rainTarget = std::clamp(st.rain * 1.4f, 0.0f, 1.0f) * rainGain;
    m_stats.rainVolume = Smooth(m_stats.rainVolume, rainTarget, dt, 1.5f);
    m_audio->SetEmitterVolume(m_rain, m_stats.rainVolume * shelterGain);
    m_audio->SetEmitterLowpass(m_rain, shelterLp);
    m_audio->SetEmitterPitch(m_rain, 0.9f + 0.25f * st.rain);

    const float windSpeed = glm::length(st.wind);
    const float windTarget = std::clamp((windSpeed - 1.5f) / 14.0f, 0.0f, 1.0f) * 0.8f * windGain;
    m_stats.windVolume = Smooth(m_stats.windVolume, windTarget, dt, 2.0f);
    m_audio->SetEmitterVolume(m_wind, m_stats.windVolume * shelterGain);
    m_audio->SetEmitterLowpass(m_wind, shelterLp);
    m_audio->SetEmitterPitch(m_wind, 0.8f + 0.03f * windSpeed);

    // Day and night ambience (birds stop in rain and wind; crickets need a warm, dry night).
    const float day = std::clamp((st.sunElevation + 2.0f) / 10.0f, 0.0f, 1.0f);
    const float calm = std::clamp(1.0f - st.rain * 3.0f - std::max(windSpeed - 6.0f, 0.0f) / 6.0f, 0.0f, 1.0f);
    const float birds = day * calm * 0.45f * ambienceGain;
    const float crickets = (1.0f - day) * calm * std::clamp((st.airTemperature - 10.0f) / 6.0f, 0.0f, 1.0f) * 0.35f * ambienceGain;
    m_stats.birdsVolume = Smooth(m_stats.birdsVolume, birds, dt, 0.5f);
    m_stats.cricketsVolume = Smooth(m_stats.cricketsVolume, crickets, dt, 0.5f);
    m_audio->SetEmitterVolume(m_birds, m_stats.birdsVolume * shelterGain);
    m_audio->SetEmitterVolume(m_crickets, m_stats.cricketsVolume * shelterGain);
    m_audio->SetEmitterVolume(m_city, (0.12f + 0.08f * day) * ambienceGain * shelterGain);

    // Thunder: the flash is immediate, the sound waits distance / speed of sound.
    for (const LightningStrike& s : m_env->TakeStrikes()) {
        EmitterDesc d;
        m_rng = m_rng * 1664525u + 1013904223u;
        d.file = std::format("mage://thunder/{}", (m_rng >> 16) % 3);
        d.bus = AudioBus::Ambience;
        d.position = s.position + glm::vec3(0.0f, 600.0f, 0.0f);
        d.startDelay = std::max(glm::distance(s.position, listener) / m_audio->speedOfSound, 0.0f);
        d.volume = std::clamp(2.2f * s.intensity * thunderGain, 0.0f, 3.0f);
        d.attenuation = AttenuationCurve{Attenuation::Inverse, 300.0f, 9000.0f, 1.0f, {}};
        d.outdoor = true;
        d.occlusion = false;
        d.spread = 0.6f;
        d.reverbSend = 1.5f;
        d.priority = 230;
        d.destroyWhenDone = true;
        d.dopplerScale = 0.0f;
        if (m_audio->CreateEmitter(d)) ++m_stats.thunderScheduled;
    }

    // Water lapping grows with the wind.
    for (EmitterHandle h : m_waterLaps) m_audio->SetEmitterVolume(h, (0.25f + 0.06f * windSpeed) * ambienceGain);

    // Placed sounds: day / night filters fade them in and out.
    for (Placed& p : m_placed) {
        float target = 1.0f;
        if (p.config.timeOfDay == "day") target = day;
        else if (p.config.timeOfDay == "night") target = 1.0f - day;
        p.fade = Smooth(p.fade, target, dt, 1.0f);
        m_audio->SetEmitterVolume(p.emitter, p.config.volume * p.fade);
    }
    m_stats.rainAudible = m_audio->EmitterAudibility(m_rain) / std::max(m_audio->BusVolume(AudioBus::Ambience), 1e-3f);
    m_stats.sheltered = m_shelterSmooth > 0.5f;
    m_stats.underwater = underwater;
    m_stats.vehicles = static_cast<uint32_t>(m_vehicles.size());
}

void EnvironmentAudio::PlayFootstep(const FootstepEvent& e) {
    if (!m_audio || !m_audio->Ready()) return;
    m_rng = m_rng * 1664525u + 1013904223u;
    const int variant = static_cast<int>((m_rng >> 16) % 4);
    std::string set = e.surface;
    float wetLayer = std::clamp(e.wetness * 0.35f + e.puddle / 6.0f, 0.0f, 1.0f);
    if (e.waterDepth > 0.05f) { set = "water"; wetLayer = 0.0f; }
    else if (e.snow > 2.0f) set = "snow";
    else if (e.puddle > 1.5f) { set = "water"; wetLayer *= 0.5f; }
    const float loud = std::clamp(0.35f + e.speed * 0.12f, 0.3f, 1.0f) * e.weight * footstepGain;
    EmitterDesc d;
    d.file = std::format("mage://footstep/{}/{}", set, variant);
    if (!m_audio->HasSound(d.file)) d.file = std::format("mage://footstep/concrete/{}", variant);
    d.bus = AudioBus::Footsteps;
    d.position = e.position;
    d.volume = loud;
    d.pitch = 0.92f + 0.16f * static_cast<float>((m_rng >> 8) & 255) / 255.0f;
    d.attenuation = AttenuationCurve{Attenuation::Inverse, 1.0f, 30.0f, 1.0f, {}};
    d.priority = e.listenerOwned ? 180 : 60;
    d.destroyWhenDone = true;
    d.async = false;
    d.reverbSend = 0.8f;
    m_audio->CreateEmitter(d);
    if (wetLayer > 0.05f) {
        d.file = std::format("mage://footstep/wet/{}", (variant + 1) % 4);
        d.volume = loud * wetLayer;
        m_audio->CreateEmitter(d);
    }
    ++m_stats.footsteps;
}

void EnvironmentAudio::PlaySplash(const glm::vec3& position, float speed) {
    if (!m_audio || !m_audio->Ready()) return;
    m_rng = m_rng * 1664525u + 1013904223u;
    EmitterDesc d;
    d.file = std::format("mage://splash/{}", (m_rng >> 16) % 3);
    d.bus = AudioBus::Effects;
    d.position = position;
    d.volume = std::clamp(0.25f + speed * 0.15f, 0.2f, 1.6f);
    d.pitch = std::clamp(1.2f - speed * 0.04f, 0.7f, 1.2f);
    d.attenuation = AttenuationCurve{Attenuation::Inverse, 2.0f, 60.0f, 1.0f, {}};
    d.priority = 170;
    d.destroyWhenDone = true;
    d.async = false;
    m_audio->CreateEmitter(d);
    ++m_stats.splashes;
}

void EnvironmentAudio::PlayImpact(const glm::vec3& position, float strength) {
    if (!m_audio || !m_audio->Ready()) return;
    m_rng = m_rng * 1664525u + 1013904223u;
    EmitterDesc d;
    d.file = std::format("mage://impact/{}", (m_rng >> 16) % 3);
    d.position = position;
    d.volume = std::clamp(strength, 0.1f, 2.0f);
    d.attenuation = AttenuationCurve{Attenuation::Inverse, 2.0f, 80.0f, 1.0f, {}};
    d.destroyWhenDone = true;
    d.async = false;
    m_audio->CreateEmitter(d);
}

void EnvironmentAudio::UpdateVehicle(uint64_t id, const VehicleAudioInput& in) {
    if (!m_audio || !m_audio->Ready()) return;
    auto [it, created] = m_vehicles.try_emplace(id);
    VehicleSound& v = it->second;
    auto make = [&](const char* file, int priority) {
        EmitterDesc d;
        d.file = file;
        d.bus = AudioBus::Vehicles;
        d.loop = true;
        d.volume = 0.0f;
        d.position = in.position;
        d.attenuation = AttenuationCurve{Attenuation::Inverse, 3.0f, 120.0f, 1.0f, {}};
        d.priority = in.player ? priority + 60 : priority;
        d.async = false;
        return m_audio->CreateEmitter(d);
    };
    if (created) {
        v.engine = make("mage://engine_loop", 150);
        v.roll = make("mage://tire_roll_loop", 120);
        v.wet = make("mage://tire_wet_loop", 110);
        v.skid = make("mage://tire_skid_loop", 115);
        if (EmitterDesc* d = m_audio->EditEmitter(v.engine)) { d->cone = SoundCone{200.0f, 340.0f, 0.6f, 3000.0f}; }
    }
    v.rpmSmooth += (in.rpm - v.rpmSmooth) * 0.35f;
    const float speed = in.speedKmh / 3.6f;
    const float ground = in.wheelsInContact > 0 ? 1.0f : 0.0f;
    for (EmitterHandle h : {v.engine, v.roll, v.wet, v.skid}) {
        m_audio->SetEmitterTransform(h, in.position, -in.forward); // engine heard best in front (cone faces forward)
        m_audio->SetEmitterVelocity(h, in.velocity);
    }
    m_audio->SetEmitterTransform(v.engine, in.position, in.forward);
    m_audio->SetEmitterPitch(v.engine, std::clamp(v.rpmSmooth / 1800.0f, 0.35f, 4.0f));
    m_audio->SetEmitterVolume(v.engine, (0.35f + 0.55f * std::abs(in.throttle)) * vehicleGain);
    m_audio->SetEmitterLowpass(v.engine, 2500.0f + 9000.0f * std::abs(in.throttle)); // load opens the sound
    // Tires: dry roll, wet hiss (water on the road), skid when slipping on a grippy surface.
    const float roll = std::clamp(speed / 25.0f, 0.0f, 1.0f) * ground;
    const float wet = std::clamp(in.wetness + in.puddle / 4.0f, 0.0f, 1.0f);
    const float snowMuffle = std::clamp(1.0f - in.snow / 20.0f, 0.4f, 1.0f);
    m_audio->SetEmitterVolume(v.roll, roll * 0.6f * snowMuffle * (1.0f - 0.4f * wet) * vehicleGain);
    m_audio->SetEmitterPitch(v.roll, 0.7f + 0.6f * roll);
    m_audio->SetEmitterVolume(v.wet, roll * wet * 0.9f * vehicleGain);
    m_audio->SetEmitterPitch(v.wet, 0.8f + 0.5f * roll);
    const float skid = std::clamp((in.slip - 0.12f) * 2.5f, 0.0f, 1.0f) * ground * std::clamp(speed / 4.0f, 0.0f, 1.0f) * (1.0f - 0.8f * wet) * snowMuffle;
    m_audio->SetEmitterVolume(v.skid, skid * 0.8f * vehicleGain);
}

void EnvironmentAudio::RemoveVehicle(uint64_t id) {
    auto it = m_vehicles.find(id);
    if (it == m_vehicles.end() || !m_audio) return;
    for (EmitterHandle h : {it->second.engine, it->second.roll, it->second.wet, it->second.skid}) m_audio->DestroyEmitter(h);
    m_vehicles.erase(it);
}

} // namespace mage
