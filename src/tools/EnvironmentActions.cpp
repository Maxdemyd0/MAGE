// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "tools/EnvironmentActions.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>

namespace mage {

namespace {
const char* const kWeatherNames[] = {"Clear", "Partly cloudy", "Overcast", "Rain", "Heavy rain", "Thunderstorm", "Snow", "Fog"};
const char* const kQualityNames[] = {"Low", "Medium", "High", "Ultra"};
const char* const kParticleNames[] = {"Dust", "Smoke", "Mist", "Sparks", "Splash", "Steam", "Custom"};
const char* const kReverbNames[] = {"room", "hall", "garage", "tunnel", "street", "outdoor", "underwater", "auto"};
const char* const kSounds[] = {"mage://radio_loop", "mage://water_lap_loop", "mage://birds_loop", "mage://crickets_loop", "mage://city_loop",
                               "mage://engine_loop", "mage://wind_loop", "mage://rain_loop", "mage://tone_loop"};

bool Finite(float v) { return std::isfinite(v); }
bool Finite(const glm::vec2& v) { return Finite(v.x) && Finite(v.y); }
bool Finite(const glm::vec3& v) { return Finite(v.x) && Finite(v.y) && Finite(v.z); }
bool InRange(int i, size_t n) { return i >= 0 && static_cast<size_t>(i) < n; }
float Clamp(float v, float lo, float hi) { return std::clamp(v, lo, hi); }

template <class T>
bool Erase(std::vector<T>& v, int i) {
    if (!InRange(i, v.size())) return false;
    v.erase(v.begin() + i);
    return true;
}
} // namespace

const char* const* PanelChoices::Weather() { return kWeatherNames; }
const char* const* PanelChoices::Quality() { return kQualityNames; }
const char* const* PanelChoices::Particles() { return kParticleNames; }
const char* const* PanelChoices::Reverb() { return kReverbNames; }
const char* const* PanelChoices::Sounds() { return kSounds; }

ActionResult EnvironmentActions::Done(const std::string& message, bool audio, int index) {
    if (m_notify) m_notify(audio);
    return {true, message, index};
}

// ---------------------------------------------------------------------------- time
ActionResult EnvironmentActions::SetTimeOfDay(double hours) {
    if (!std::isfinite(hours)) return Refuse("time of day must be a finite number");
    m_env.SetTimeOfDay(hours);
    return Done(std::format("time of day {:.2f} h", m_env.State().timeOfDay), false);
}
ActionResult EnvironmentActions::SetTimeScale(float v) {
    if (!Finite(v)) return Refuse("time scale must be a finite number");
    m_env.Config().clock.timeScale = Clamp(v, 0.0f, 3600.0f);
    m_env.SetTimeScale(m_env.Config().clock.timeScale);
    return Done(std::format("time scale {:.0f}", m_env.Config().clock.timeScale), false);
}
ActionResult EnvironmentActions::SetPaused(bool paused) {
    m_env.Config().clock.paused = paused;
    m_env.SetPaused(paused);
    return Done(paused ? "paused" : "running", false);
}
ActionResult EnvironmentActions::SetDayOfYear(int day) {
    m_env.SetDayOfYear(std::clamp(day, 1, 365));
    return Done(std::format("day {}", m_env.State().dayOfYear), false);
}
ActionResult EnvironmentActions::SetLatitude(float v) {
    if (!Finite(v)) return Refuse("latitude must be a finite number");
    m_env.Config().climate.latitude = Clamp(v, -66.0f, 66.0f);
    return Done("latitude", false);
}
ActionResult EnvironmentActions::SetMeanTemperature(float v) {
    if (!Finite(v)) return Refuse("temperature must be a finite number");
    m_env.Config().climate.meanTemperature = Clamp(v, -25.0f, 40.0f);
    return Done("mean temperature", false);
}

// ---------------------------------------------------------------------------- weather
ActionResult EnvironmentActions::ApplyWeatherPreset(int presetIndex, float transition) {
    if (!InRange(presetIndex, kPanelWeatherCount)) return Refuse("unknown weather preset");
    if (!Finite(transition)) return Refuse("transition must be a finite number");
    m_env.SetWeather(static_cast<WeatherType>(presetIndex), Clamp(transition, 0.0f, 3600.0f));
    return Done(std::format("weather {}", kWeatherNames[presetIndex]), false);
}
ActionResult EnvironmentActions::SetAutomaticWeather(bool enabled) {
    m_env.Config().autoWeather = enabled;
    m_env.SetAutoWeather(enabled);
    return Done(enabled ? "automatic weather on" : "automatic weather off", false);
}
ActionResult EnvironmentActions::ApplyCustomWeather(const WeatherState& in, float transition) {
    for (float v : {in.cloudCover, in.cloudDarkness, in.precipitation, in.fog, in.windSpeed, in.windDirectionDeg, in.gustiness, in.lightningRate,
                    in.temperatureOffset, in.humidity, transition})
        if (!Finite(v)) return Refuse("weather values must be finite numbers");
    WeatherState s = in;
    s.cloudCover = Clamp(s.cloudCover, 0.0f, 1.0f);
    s.cloudDarkness = Clamp(s.cloudDarkness, 0.0f, 1.0f);
    s.precipitation = Clamp(s.precipitation, 0.0f, 40.0f);
    s.fog = Clamp(s.fog, 0.0f, 30.0f);
    s.windSpeed = Clamp(s.windSpeed, 0.0f, 30.0f);
    s.windDirectionDeg = Clamp(s.windDirectionDeg, 0.0f, 359.0f);
    s.gustiness = Clamp(s.gustiness, 0.0f, 1.0f);
    s.lightningRate = Clamp(s.lightningRate, 0.0f, 10.0f);
    s.temperatureOffset = Clamp(s.temperatureOffset, -30.0f, 15.0f);
    s.humidity = Clamp(s.humidity, 0.0f, 1.0f);
    m_env.SetWeatherState(s, Clamp(transition, 0.0f, 3600.0f));
    return Done("custom weather applied", false);
}
ActionResult EnvironmentActions::TriggerLightning(const glm::vec3& position) {
    if (!Finite(position)) return Refuse("position must be finite");
    m_env.TriggerLightning(position);
    return Done("lightning", false);
}

// ---------------------------------------------------------------------------- atmosphere and quality
ActionResult EnvironmentActions::SetHaze(float v) {
    if (!Finite(v)) return Refuse("haze must be a finite number");
    m_env.Config().haze = Clamp(v, 0.1f, 6.0f);
    return Done("haze", false);
}
ActionResult EnvironmentActions::SetSunIntensity(float v) {
    if (!Finite(v)) return Refuse("sun intensity must be a finite number");
    m_env.Config().sunIntensity = Clamp(v, 0.0f, 3.0f);
    return Done("sun intensity", false);
}
ActionResult EnvironmentActions::SetNightBrightness(float v) {
    if (!Finite(v)) return Refuse("night brightness must be a finite number");
    m_env.Config().nightBrightness = Clamp(v, 0.0f, 4.0f);
    return Done("night brightness", false);
}
ActionResult EnvironmentActions::SetQuality(int q) {
    if (!InRange(q, kPanelQualityCount)) return Refuse("unknown quality level");
    m_env.SetQuality(static_cast<EnvironmentQuality>(q));
    return Done(std::format("quality {}", kQualityNames[q]), false);
}
ActionResult EnvironmentActions::SetAutomaticGrass(bool enabled) {
    m_env.Config().autoGrass = enabled;
    m_env.ConfigChanged();
    return Done(enabled ? "automatic grass on" : "automatic grass off", false);
}

// ---------------------------------------------------------------------------- water
ActionResult EnvironmentActions::AddLake(const glm::vec3& at, const glm::vec3& size) {
    if (!Finite(at) || !Finite(size)) return Refuse("lake position and size must be finite");
    const glm::vec3 s = glm::clamp(size, glm::vec3(1.0f), glm::vec3(500.0f));
    WaterBodyDesc w;
    w.name = std::format("Water {}", NextCounter());
    w.min = glm::vec2(at.x, at.z) - glm::vec2(s.x, s.z) * 0.5f;
    w.max = glm::vec2(at.x, at.z) + glm::vec2(s.x, s.z) * 0.5f;
    w.surfaceHeight = at.y;
    w.bottomHeight = at.y - s.y;
    const int i = m_env.AddWater(w);
    return Done(std::format("added {}", w.name), true, i);
}
ActionResult EnvironmentActions::RemoveWater(int index) {
    if (!InRange(index, m_env.Config().water.size())) return Refuse("no such water body");
    m_env.RemoveWater(index);
    return Done("water removed", true);
}
ActionResult EnvironmentActions::EditWater(int index, float surfaceHeight, float waveScale, const glm::vec2& flow, float turbidity, const glm::vec3& absorption, float ior) {
    if (!InRange(index, m_env.Config().water.size())) return Refuse("no such water body");
    if (!Finite(surfaceHeight) || !Finite(waveScale) || !Finite(flow) || !Finite(turbidity) || !Finite(absorption) || !Finite(ior)) return Refuse("water values must be finite");
    WaterBodyDesc& w = m_env.Config().water[static_cast<size_t>(index)];
    w.surfaceHeight = surfaceHeight;
    w.waveScale = Clamp(waveScale, 0.0f, 4.0f);
    w.flow = glm::clamp(flow, glm::vec2(-5.0f), glm::vec2(5.0f));
    w.turbidity = Clamp(turbidity, 0.0f, 1.0f);
    w.absorption = glm::clamp(absorption, glm::vec3(0.0f), glm::vec3(20.0f));
    w.ior = Clamp(ior, 1.0f, 2.5f);
    m_env.ConfigChanged();
    return Done("water edited", true, index);
}

// ---------------------------------------------------------------------------- vegetation
ActionResult EnvironmentActions::PlantArea(int layerIndex, const glm::vec3& at, float size, float densityScale) {
    const auto& layers = m_env.VegetationLayers();
    if (!InRange(layerIndex, layers.size())) return Refuse("no such vegetation layer");
    if (!Finite(at) || !Finite(size) || !Finite(densityScale)) return Refuse("area values must be finite");
    size = Clamp(size, 2.0f, 200.0f);
    VegetationArea a;
    a.layer = layers[static_cast<size_t>(layerIndex)].name;
    a.min = glm::vec2(at.x, at.z) - size * 0.5f;
    a.max = glm::vec2(at.x, at.z) + size * 0.5f;
    a.densityScale = Clamp(densityScale, 0.1f, 5.0f);
    a.anySurface = true;
    m_env.AddVegetationArea(a);
    return Done(std::format("planted {}", a.layer), false, static_cast<int>(m_env.Config().vegetationAreas.size()) - 1);
}
ActionResult EnvironmentActions::RemoveVegetationArea(int index) {
    if (!Erase(m_env.Config().vegetationAreas, index)) return Refuse("no such vegetation area");
    m_env.ConfigChanged();
    return Done("vegetation area removed", false);
}
ActionResult EnvironmentActions::SetVegetationColor(int layerIndex, const glm::vec3& color) {
    auto& layers = m_env.Config().vegetationLayers;
    if (!InRange(layerIndex, layers.size())) return Refuse("no such vegetation layer");
    if (!Finite(color)) return Refuse("colour must be finite");
    layers[static_cast<size_t>(layerIndex)].color = glm::clamp(color, glm::vec3(0.0f), glm::vec3(1.0f));
    m_env.ConfigChanged();
    return Done("vegetation colour", false);
}

// ---------------------------------------------------------------------------- sounds and acoustics
ActionResult EnvironmentActions::PlaceSound(int soundIndex, const glm::vec3& at, float volume, float range) {
    if (!InRange(soundIndex, kPanelSoundCount)) return Refuse("unknown sound");
    if (!Finite(at) || !Finite(volume) || !Finite(range)) return Refuse("sound values must be finite");
    AudioEmitterConfig s{std::format("Sound {}", NextCounter()), kSounds[soundIndex], at, {0, 0, 0}, Clamp(volume, 0.0f, 2.0f), 2.0f, Clamp(range, 5.0f, 200.0f), false, "Ambience", ""};
    m_env.Config().sounds.push_back(s);
    m_env.ConfigChanged();
    return Done("sound placed: " + s.name, true, static_cast<int>(m_env.Config().sounds.size()) - 1);
}
ActionResult EnvironmentActions::RemoveSound(int index) {
    if (!Erase(m_env.Config().sounds, index)) return Refuse("no such sound");
    m_env.ConfigChanged();
    return Done("sound removed", true);
}
ActionResult EnvironmentActions::AddAcousticZone(int reverbIndex, const glm::vec3& at, const glm::vec3& size) {
    if (!InRange(reverbIndex, kPanelReverbCount)) return Refuse("unknown reverb preset");
    if (!Finite(at) || !Finite(size)) return Refuse("zone values must be finite");
    const glm::vec3 s = glm::clamp(size, glm::vec3(1.0f), glm::vec3(200.0f));
    m_env.Config().acousticZones.push_back({std::format("Zone {}", NextCounter()), at - s * glm::vec3(0.5f, 0.0f, 0.5f), at + s * glm::vec3(0.5f, 1.0f, 0.5f),
                                            kReverbNames[reverbIndex], 1.5f, 1, true});
    m_env.ConfigChanged();
    return Done("acoustic zone added", true, static_cast<int>(m_env.Config().acousticZones.size()) - 1);
}
ActionResult EnvironmentActions::RemoveAcousticZone(int index) {
    if (!Erase(m_env.Config().acousticZones, index)) return Refuse("no such zone");
    m_env.ConfigChanged();
    return Done("acoustic zone removed", true);
}

// ---------------------------------------------------------------------------- volumes and particles
ActionResult EnvironmentActions::AddFogVolume(const glm::vec3& at) {
    if (!Finite(at)) return Refuse("position must be finite");
    m_env.Config().fogVolumes.push_back({std::format("Fog {}", NextCounter()), at - glm::vec3(8, 0, 8), at + glm::vec3(8, 3, 8), 0.04f, 2.0f, {0.85f, 0.88f, 0.92f}});
    m_env.ConfigChanged();
    return Done("fog volume added", false, static_cast<int>(m_env.Config().fogVolumes.size()) - 1);
}
ActionResult EnvironmentActions::SetFogDensity(int index, float density) {
    if (!InRange(index, m_env.Config().fogVolumes.size())) return Refuse("no such fog volume");
    if (!Finite(density)) return Refuse("density must be finite");
    m_env.Config().fogVolumes[static_cast<size_t>(index)].density = Clamp(density, 0.0f, 0.3f);
    m_env.ConfigChanged();
    return Done("fog density", false);
}
ActionResult EnvironmentActions::RemoveFogVolume(int index) {
    if (!Erase(m_env.Config().fogVolumes, index)) return Refuse("no such fog volume");
    m_env.ConfigChanged();
    return Done("fog volume removed", false);
}
ActionResult EnvironmentActions::AddSnowVolume(const glm::vec3& at) {
    if (!Finite(at)) return Refuse("position must be finite");
    m_env.Config().weatherVolumes.push_back({std::format("Snow {}", NextCounter()), at - glm::vec3(30, 50, 30), at + glm::vec3(30, 100, 30), 15.0f, WeatherPreset(WeatherType::Snow)});
    m_env.ConfigChanged();
    return Done("snow volume added", false, static_cast<int>(m_env.Config().weatherVolumes.size()) - 1);
}
ActionResult EnvironmentActions::RemoveWeatherVolume(int index) {
    if (!Erase(m_env.Config().weatherVolumes, index)) return Refuse("no such weather volume");
    m_env.ConfigChanged();
    return Done("weather volume removed", false);
}
ActionResult EnvironmentActions::AddParticleEmitter(int kindIndex, const glm::vec3& at, float rate) {
    if (!InRange(kindIndex, kPanelParticleCount)) return Refuse("unknown particle kind");
    if (!Finite(at) || !Finite(rate)) return Refuse("emitter values must be finite");
    ParticleEmitterDesc d;
    d.name = std::format("{} {}", kParticleNames[kindIndex], NextCounter());
    d.kind = static_cast<ParticleKind>(kindIndex);
    d.position = at;
    d.rate = Clamp(rate, 1.0f, 500.0f);
    d.gravity = d.kind == ParticleKind::Sparks || d.kind == ParticleKind::Splash ? 1.0f : d.kind == ParticleKind::Smoke ? -0.04f : 0.0f;
    d.emissive = d.kind == ParticleKind::Sparks;
    d.collide = d.kind == ParticleKind::Sparks || d.kind == ParticleKind::Splash;
    if (d.kind == ParticleKind::Sparks) { d.sizeGrowth = 0.0f; d.velocity = {0, 3, 0}; d.velocityJitter = 2.5f; d.size = 0.05f; d.lifetime = 1.5f; d.color = {1.0f, 0.6f, 0.2f, 1.0f}; }
    m_env.Config().particles.push_back(d);
    m_env.ConfigChanged();
    return Done("emitter added: " + d.name, false, static_cast<int>(m_env.Config().particles.size()) - 1);
}
ActionResult EnvironmentActions::RemoveParticleEmitter(int index) {
    if (!Erase(m_env.Config().particles, index)) return Refuse("no such emitter");
    m_env.ConfigChanged();
    return Done("emitter removed", false);
}

// ---------------------------------------------------------------------------- materials
ActionResult EnvironmentActions::EditSurfaceMaterial(const SurfaceMaterial& edited) {
    if (edited.name.empty() || m_env.FindMaterial(edited.name) == kNoSurface) return Refuse("unknown surface material");
    for (float v : {edited.porosity, edited.filmCapacity, edited.puddleCapacity, edited.frictionWet, edited.frictionSnow, edited.frictionIce, edited.soundTransmission, edited.soundAbsorptionHigh})
        if (!Finite(v)) return Refuse("material values must be finite");
    SurfaceMaterial m = edited;
    m.porosity = Clamp(m.porosity, 0.0f, 1.0f);
    m.filmCapacity = Clamp(m.filmCapacity, 0.0f, 3.0f);
    m.puddleCapacity = Clamp(m.puddleCapacity, 0.0f, 20.0f);
    m.frictionWet = Clamp(m.frictionWet, 0.05f, 1.5f);
    m.frictionSnow = Clamp(m.frictionSnow, 0.05f, 1.5f);
    m.frictionIce = Clamp(m.frictionIce, 0.02f, 1.0f);
    m.soundTransmission = Clamp(m.soundTransmission, 0.0f, 1.0f);
    m.soundAbsorptionHigh = Clamp(m.soundAbsorptionHigh, 0.0f, 1.0f);
    auto& list = m_env.Config().materials;
    auto it = std::find_if(list.begin(), list.end(), [&](const SurfaceMaterial& x) { return x.name == m.name; });
    if (it != list.end()) *it = m;
    else list.push_back(m);
    m_env.ConfigChanged();
    return Done("material " + m.name, false);
}

// ---------------------------------------------------------------------------- persistence
ActionResult EnvironmentActions::Save(const std::string& path) {
    if (path.empty()) return Refuse("no file name");
    const std::filesystem::path p = std::filesystem::path(path);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    if (!SaveEnvironmentConfig(path, m_env.Config())) return Refuse("could not save " + path);
    return {true, "saved " + path, -1};
}
ActionResult EnvironmentActions::Load(const std::string& path) {
    if (path.empty()) return Refuse("no file name");
    EnvironmentConfig cfg;
    std::string error;
    if (!LoadEnvironmentConfig(path, cfg, &error)) return Refuse("could not load " + path + (error.empty() ? "" : ": " + error));
    const EnvironmentConfig& old = m_env.Config();
    auto sectorOwned = [](const std::string& n) { return n.rfind("sector:", 0) == 0; };
    for (const auto& w : old.water) if (sectorOwned(w.name)) cfg.water.push_back(w);
    for (const auto& f : old.fogVolumes) if (sectorOwned(f.name)) cfg.fogVolumes.push_back(f);
    for (const auto& s : old.sounds) if (sectorOwned(s.name)) cfg.sounds.push_back(s);
    for (const auto& z : old.acousticZones) if (sectorOwned(z.name)) cfg.acousticZones.push_back(z);
    for (const auto& p : old.particles) if (sectorOwned(p.name)) cfg.particles.push_back(p);
    m_env.ApplyConfig(cfg);
    return Done("loaded " + path, true);
}

} // namespace mage
