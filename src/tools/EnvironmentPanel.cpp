// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "tools/EnvironmentPanel.h"
#include "audio/AudioEngine.h"
#include "core/Engine.h"
#include "environment/EnvironmentAudio.h"
#include "renderer/Renderer.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <string>

namespace mage {

namespace {

const char* kWeatherNames[] = {"Clear", "Partly cloudy", "Overcast", "Rain", "Heavy rain", "Thunderstorm", "Snow", "Fog"};
const char* kQualityNames[] = {"Low", "Medium", "High", "Ultra"};
const char* kParticleNames[] = {"Dust", "Smoke", "Mist", "Sparks", "Splash", "Steam", "Custom"};
const char* kReverbNames[] = {"room", "hall", "garage", "tunnel", "street", "outdoor", "underwater", "auto"};
const char* kSounds[] = {"mage://radio_loop", "mage://water_lap_loop", "mage://birds_loop", "mage://crickets_loop", "mage://city_loop",
                         "mage://engine_loop", "mage://wind_loop", "mage://rain_loop", "mage://tone_loop"};

struct PanelState {
    int weather = 0;
    float transition = 120.0f;
    WeatherState custom = WeatherPreset(WeatherType::Clear);
    bool customLive = false;
    char file[260] = "environment/default.json";
    std::string status;
    int vegLayer = 2;
    float vegSize = 20.0f, vegDensity = 1.0f;
    int soundIndex = 0;
    float soundVolume = 1.0f, soundRange = 40.0f;
    int reverbIndex = 0;
    glm::vec3 zoneSize{8.0f, 4.0f, 8.0f};
    int particleKind = 1;
    float particleRate = 20.0f;
    glm::vec3 waterSize{12.0f, 2.0f, 12.0f};
    int counter = 0;
};
PanelState& State() {
    static PanelState s;
    return s;
}

template <class T, class Name>
void ListWithRemove(std::vector<T>& items, Name name, bool& changed) {
    for (size_t i = 0; i < items.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", name(items[i]).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("remove")) {
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
}

} // namespace

void DrawEnvironmentPanel(Engine& engine, bool* open, const glm::vec3& at) {
    if (!engine.EnvironmentEnabled()) return;
    ImGui::SetNextWindowSize(ImVec2(430, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Environment", open)) {
        ImGui::End();
        return;
    }
    EnvironmentSystem& env = engine.GetEnvironment();
    EnvironmentConfig& cfg = env.Config();
    const EnvironmentState& st = env.State();
    PanelState& p = State();
    bool changed = false, audioChanged = false;

    if (ImGui::CollapsingHeader("Time", ImGuiTreeNodeFlags_DefaultOpen)) {
        float hours = static_cast<float>(st.timeOfDay);
        if (ImGui::SliderFloat("Time of day (h)", &hours, 0.0f, 23.99f, "%.2f")) env.SetTimeOfDay(hours);
        ImGui::SliderFloat("Speed (game s / s)", &cfg.clock.timeScale, 0.0f, 3600.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
        ImGui::Checkbox("Paused", &cfg.clock.paused);
        int day = st.dayOfYear;
        if (ImGui::SliderInt("Day of year", &day, 1, 365)) env.SetDayOfYear(day);
        ImGui::SliderFloat("Latitude", &cfg.climate.latitude, -66.0f, 66.0f, "%.1f");
        ImGui::SliderFloat("Mean temperature (C)", &cfg.climate.meanTemperature, -25.0f, 40.0f, "%.1f");
        ImGui::Text("Sun %+.1f deg, moon phase %.2f, air %.1f C, humidity %.0f %%", st.sunElevation, st.moonPhase, st.airTemperature, st.humidity * 100.0f);
    }
    if (ImGui::CollapsingHeader("Weather", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Combo("Preset", &p.weather, kWeatherNames, IM_ARRAYSIZE(kWeatherNames));
        ImGui::SliderFloat("Transition (game s)", &p.transition, 0.0f, 3600.0f, "%.0f");
        if (ImGui::Button("Apply preset")) env.SetWeather(static_cast<WeatherType>(p.weather), p.transition);
        ImGui::SameLine();
        if (ImGui::Checkbox("Automatic weather", &cfg.autoWeather)) env.SetAutoWeather(cfg.autoWeather);
        ImGui::Text("Now: %s -> %s (%.0f %%)", WeatherName(st.currentWeather), WeatherName(st.targetWeather), st.transition * 100.0f);
        if (ImGui::TreeNode("Custom weather")) {
            if (ImGui::Button("Copy current")) p.custom = st.weather;
            bool edit = false;
            edit |= ImGui::SliderFloat("Cloud cover", &p.custom.cloudCover, 0.0f, 1.0f);
            edit |= ImGui::SliderFloat("Cloud darkness", &p.custom.cloudDarkness, 0.0f, 1.0f);
            edit |= ImGui::SliderFloat("Precipitation (mm/h)", &p.custom.precipitation, 0.0f, 40.0f);
            edit |= ImGui::SliderFloat("Fog (1/km)", &p.custom.fog, 0.0f, 30.0f);
            edit |= ImGui::SliderFloat("Wind (m/s)", &p.custom.windSpeed, 0.0f, 30.0f);
            edit |= ImGui::SliderFloat("Wind from (deg)", &p.custom.windDirectionDeg, 0.0f, 359.0f);
            edit |= ImGui::SliderFloat("Gustiness", &p.custom.gustiness, 0.0f, 1.0f);
            edit |= ImGui::SliderFloat("Lightning (/min)", &p.custom.lightningRate, 0.0f, 10.0f);
            edit |= ImGui::SliderFloat("Temperature offset (C)", &p.custom.temperatureOffset, -30.0f, 15.0f);
            edit |= ImGui::SliderFloat("Humidity", &p.custom.humidity, 0.0f, 1.0f);
            ImGui::Checkbox("Live", &p.customLive);
            if ((edit && p.customLive) || ImGui::Button("Apply custom")) env.SetWeatherState(p.custom, p.customLive ? 0.0f : p.transition);
            ImGui::TreePop();
        }
        if (ImGui::Button("Lightning strike")) env.TriggerLightning(at + glm::vec3(500.0f, 0.0f, 700.0f));
    }
    if (ImGui::CollapsingHeader("Atmosphere and quality")) {
        ImGui::SliderFloat("Haze", &cfg.haze, 0.1f, 6.0f);
        ImGui::SliderFloat("Sun intensity", &cfg.sunIntensity, 0.0f, 3.0f);
        ImGui::SliderFloat("Night brightness", &cfg.nightBrightness, 0.0f, 4.0f);
        int q = static_cast<int>(cfg.quality);
        if (ImGui::Combo("Quality", &q, kQualityNames, IM_ARRAYSIZE(kQualityNames))) env.SetQuality(static_cast<EnvironmentQuality>(q));
        changed |= ImGui::Checkbox("Automatic grass", &cfg.autoGrass);
    }
    if (ImGui::CollapsingHeader("Water")) {
        ImGui::DragFloat3("New size (x, depth, z)", &p.waterSize.x, 0.2f, 1.0f, 500.0f);
        if (ImGui::Button("Add lake at target")) {
            WaterBodyDesc w;
            w.name = std::format("Water {}", ++p.counter);
            w.min = glm::vec2(at.x, at.z) - glm::vec2(p.waterSize.x, p.waterSize.z) * 0.5f;
            w.max = glm::vec2(at.x, at.z) + glm::vec2(p.waterSize.x, p.waterSize.z) * 0.5f;
            w.surfaceHeight = at.y;
            w.bottomHeight = at.y - p.waterSize.y;
            env.AddWater(w);
            audioChanged = true;
        }
        for (size_t i = 0; i < cfg.water.size(); ++i) {
            WaterBodyDesc& w = cfg.water[i];
            ImGui::PushID(static_cast<int>(i) + 1000);
            if (ImGui::TreeNode(w.name.c_str())) {
                changed |= ImGui::DragFloat("Surface height", &w.surfaceHeight, 0.02f);
                ImGui::SliderFloat("Wave scale", &w.waveScale, 0.0f, 4.0f);
                ImGui::DragFloat2("Flow (m/s)", &w.flow.x, 0.05f, -5.0f, 5.0f);
                ImGui::SliderFloat("Turbidity", &w.turbidity, 0.0f, 1.0f);
                ImGui::ColorEdit3("Absorption", &w.absorption.x);
                ImGui::Text("Level now %.2f m (rain rise)", env.WaterLevel(static_cast<int>(i)));
                if (ImGui::Button("Remove")) { env.RemoveWater(static_cast<int>(i)); audioChanged = true; ImGui::TreePop(); ImGui::PopID(); break; }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }
    if (ImGui::CollapsingHeader("Vegetation")) {
        const auto& layers = env.VegetationLayers();
        std::string names;
        for (const auto& l : layers) { names += l.name; names.push_back('\0'); }
        names.push_back('\0');
        ImGui::Combo("Layer", &p.vegLayer, names.c_str());
        ImGui::SliderFloat("Area size (m)", &p.vegSize, 2.0f, 200.0f);
        ImGui::SliderFloat("Density scale", &p.vegDensity, 0.1f, 5.0f);
        if (ImGui::Button("Plant area at target") && p.vegLayer < static_cast<int>(layers.size())) {
            VegetationArea a;
            a.layer = layers[static_cast<size_t>(p.vegLayer)].name;
            a.min = glm::vec2(at.x, at.z) - p.vegSize * 0.5f;
            a.max = glm::vec2(at.x, at.z) + p.vegSize * 0.5f;
            a.densityScale = p.vegDensity;
            a.anySurface = true;
            env.AddVegetationArea(a);
        }
        ListWithRemove(cfg.vegetationAreas, [](const VegetationArea& a) { return std::format("{} ({:.0f},{:.0f})-({:.0f},{:.0f}) x{:.1f}", a.layer, a.min.x, a.min.y, a.max.x, a.max.y, a.densityScale); }, changed);
        for (size_t i = 0; i < cfg.vegetationLayers.size(); ++i) ImGui::ColorEdit3(cfg.vegetationLayers[i].name.c_str(), &cfg.vegetationLayers[i].color.x);
    }
    if (ImGui::CollapsingHeader("Sounds and acoustics")) {
        AudioEngine& audio = engine.GetAudio();
        float master = 1.0f;
        for (int b = 0; b < static_cast<int>(AudioBus::Count); ++b) {
            float v = audio.BusVolume(static_cast<AudioBus>(b));
            if (ImGui::SliderFloat(AudioBusName(static_cast<AudioBus>(b)), &v, 0.0f, 2.0f)) audio.SetBusVolume(static_cast<AudioBus>(b), v);
        }
        (void)master;
        ImGui::Combo("Sound", &p.soundIndex, kSounds, IM_ARRAYSIZE(kSounds));
        ImGui::SliderFloat("Volume", &p.soundVolume, 0.0f, 2.0f);
        ImGui::SliderFloat("Range (m)", &p.soundRange, 5.0f, 200.0f);
        if (ImGui::Button("Place sound at target")) {
            cfg.sounds.push_back({std::format("Sound {}", ++p.counter), kSounds[p.soundIndex], at, {0, 0, 0}, p.soundVolume, 2.0f, p.soundRange, false, "Ambience", ""});
            audioChanged = true;
        }
        ListWithRemove(cfg.sounds, [](const AudioEmitterConfig& s) { return std::format("{}: {}", s.name, s.file); }, audioChanged);
        ImGui::Separator();
        ImGui::Combo("Reverb", &p.reverbIndex, kReverbNames, IM_ARRAYSIZE(kReverbNames));
        ImGui::DragFloat3("Zone size", &p.zoneSize.x, 0.2f, 1.0f, 200.0f);
        if (ImGui::Button("Add acoustic zone at target")) {
            cfg.acousticZones.push_back({std::format("Zone {}", ++p.counter), at - p.zoneSize * glm::vec3(0.5f, 0.0f, 0.5f),
                                         at + p.zoneSize * glm::vec3(0.5f, 1.0f, 0.5f), kReverbNames[p.reverbIndex], 1.5f, 1, true});
            audioChanged = true;
        }
        ListWithRemove(cfg.acousticZones, [](const AcousticZoneConfig& z) { return std::format("{} ({})", z.name, z.preset); }, audioChanged);
        EnvironmentAudio& ea = engine.GetEnvironmentAudio();
        ImGui::SliderFloat("Rain", &ea.rainGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Wind", &ea.windGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Ambience", &ea.ambienceGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Thunder", &ea.thunderGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Footsteps", &ea.footstepGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Vehicles", &ea.vehicleGain, 0.0f, 2.0f);
    }
    if (ImGui::CollapsingHeader("Volumes and particles")) {
        if (ImGui::Button("Fog volume at target")) cfg.fogVolumes.push_back({std::format("Fog {}", ++p.counter), at - glm::vec3(8, 0, 8), at + glm::vec3(8, 3, 8), 0.04f, 2.0f, {0.85f, 0.88f, 0.92f}});
        ImGui::SameLine();
        if (ImGui::Button("Snow volume at target")) cfg.weatherVolumes.push_back({std::format("Snow {}", ++p.counter), at - glm::vec3(30, 50, 30), at + glm::vec3(30, 100, 30), 15.0f, WeatherPreset(WeatherType::Snow)});
        for (FogVolume& f : cfg.fogVolumes) ImGui::SliderFloat(std::format("{} density", f.name).c_str(), &f.density, 0.0f, 0.3f);
        ListWithRemove(cfg.fogVolumes, [](const FogVolume& f) { return f.name; }, changed);
        ListWithRemove(cfg.weatherVolumes, [](const WeatherVolume& w) { return w.name; }, changed);
        ImGui::Combo("Particle kind", &p.particleKind, kParticleNames, IM_ARRAYSIZE(kParticleNames));
        ImGui::SliderFloat("Rate (/s)", &p.particleRate, 1.0f, 500.0f);
        if (ImGui::Button("Particle emitter at target")) {
            ParticleEmitterDesc d;
            d.name = std::format("{} {}", kParticleNames[p.particleKind], ++p.counter);
            d.kind = static_cast<ParticleKind>(p.particleKind);
            d.position = at;
            d.rate = p.particleRate;
            d.gravity = d.kind == ParticleKind::Sparks || d.kind == ParticleKind::Splash ? 1.0f : d.kind == ParticleKind::Smoke ? -0.04f : 0.0f;
            d.emissive = d.kind == ParticleKind::Sparks;
            d.collide = d.kind == ParticleKind::Sparks || d.kind == ParticleKind::Splash;
            if (d.kind == ParticleKind::Sparks) { d.velocity = {0, 3, 0}; d.velocityJitter = 2.5f; d.size = 0.05f; d.lifetime = 1.5f; d.color = {1.0f, 0.6f, 0.2f, 1.0f}; }
            cfg.particles.push_back(d);
        }
        ListWithRemove(cfg.particles, [](const ParticleEmitterDesc& d) { return std::format("{} ({:.0f}/s)", d.name, d.rate); }, changed);
    }
    if (ImGui::CollapsingHeader("Surface materials")) {
        for (size_t i = 0; i < env.Materials().size(); ++i) {
            SurfaceMaterial m = env.Materials()[i];
            ImGui::PushID(static_cast<int>(i) + 5000);
            if (ImGui::TreeNode(m.name.c_str())) {
                bool edit = false;
                edit |= ImGui::SliderFloat("Porosity", &m.porosity, 0.0f, 1.0f);
                edit |= ImGui::SliderFloat("Film (mm)", &m.filmCapacity, 0.0f, 3.0f);
                edit |= ImGui::SliderFloat("Puddles (mm)", &m.puddleCapacity, 0.0f, 20.0f);
                edit |= ImGui::SliderFloat("Grip wet", &m.frictionWet, 0.05f, 1.5f);
                edit |= ImGui::SliderFloat("Grip snow", &m.frictionSnow, 0.05f, 1.5f);
                edit |= ImGui::SliderFloat("Grip ice", &m.frictionIce, 0.02f, 1.0f);
                edit |= ImGui::SliderFloat("Sound transmission", &m.soundTransmission, 0.0f, 1.0f);
                edit |= ImGui::SliderFloat("Absorption (high)", &m.soundAbsorptionHigh, 0.0f, 1.0f);
                if (edit) {
                    auto it = std::find_if(cfg.materials.begin(), cfg.materials.end(), [&](const SurfaceMaterial& x) { return x.name == m.name; });
                    if (it != cfg.materials.end()) *it = m;
                    else cfg.materials.push_back(m);
                    changed = true;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }
    if (ImGui::CollapsingHeader("Debug and statistics", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("Surface field / volumes", &engine.drawEnvironmentDebug);
        ImGui::SameLine();
        ImGui::Checkbox("Audio emitters / zones", &engine.drawAudioDebug);
        const EnvironmentStats es = env.Stats();
        const AudioStats as = engine.GetAudio().Stats();
        const EnvironmentRenderStats& rs = engine.GetRenderer().EnvironmentStats();
        ImGui::Text("Field: %zu chunks (%zu active, %zu dormant), %zu cells updated, %.3f ms update, %.3f ms sampling", es.chunks, es.activeChunks,
                    es.dormantChunks, es.cellsUpdated, es.updateMs, es.sampleMs);
        ImGui::Text("Wet %.2f, puddles %.1f mm, snow %.1f mm, visibility %.0f m", st.averageWetness, st.averagePuddle, st.averageSnow, st.visibility);
        ImGui::Text("Vegetation: %zu instances; drawn grass %u, bushes %u, trees %u (%u draws)", es.vegetationInstances, rs.grassInstances, rs.bushInstances,
                    rs.treeInstances, rs.vegetationDraws);
        ImGui::Text("Particles: %u slots, %u precipitation, %u spawned (%s)", rs.particles, rs.precipitation, rs.emitterSpawns, rs.gpuParticles ? "GPU" : "off");
        ImGui::Text("Audio: %u emitters, %u real, %u virtual, zone '%s', mix %.3f ms / %.1f ms (peak %.2f), late %llu", as.emitters, as.realVoices,
                    as.virtualVoices, as.zone.c_str(), as.mixMs, as.periodMs, as.mixPeakMs, static_cast<unsigned long long>(as.lateCallbacks));
    }
    if (ImGui::CollapsingHeader("Save / load")) {
        ImGui::InputText("File (assets)", p.file, sizeof(p.file));
        const std::filesystem::path path = engine.AssetDirectory() / p.file;
        if (ImGui::Button("Save")) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            const auto u8 = path.u8string();
            p.status = SaveEnvironmentConfig(std::string(u8.begin(), u8.end()), cfg) ? "saved " + path.string() : "could not save " + path.string();
        }
        ImGui::SameLine();
        if (ImGui::Button("Load")) p.status = engine.LoadEnvironment(path) ? "loaded " + path.string() : "could not load " + path.string();
        ImGui::SameLine();
        if (ImGui::Button("Copy state")) ImGui::SetClipboardText(env.SaveState().c_str());
        if (!p.status.empty()) ImGui::TextWrapped("%s", p.status.c_str());
    }
    if (changed) env.ConfigChanged();
    if (changed || audioChanged) engine.GetEnvironmentAudio().ConfigChanged();
    ImGui::End();
}

} // namespace mage
