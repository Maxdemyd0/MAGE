// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "tools/EnvironmentPanel.h"
#include "tools/EnvironmentActions.h"
#include "audio/AudioEngine.h"
#include "core/Engine.h"
#include "environment/EnvironmentAudio.h"
#include "renderer/Renderer.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <memory>
#include <string>

namespace mage {

namespace {

const char* const* kWeatherNames = PanelChoices::Weather();
const char* const* kQualityNames = PanelChoices::Quality();
const char* const* kParticleNames = PanelChoices::Particles();
const char* const* kReverbNames = PanelChoices::Reverb();
const char* const* kSounds = PanelChoices::Sounds();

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
};
PanelState& State() {
    static PanelState s;
    return s;
}

// A list with a "remove" button per row; returns the index to remove (-1 = none).
template <class T, class Name>
int ListWithRemove(const std::vector<T>& items, Name name) {
    int remove = -1;
    for (size_t i = 0; i < items.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", name(items[i]).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("remove")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    return remove;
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
    // Every control below calls an action of the testable layer (tools/EnvironmentActions); the panel only draws.
    static std::unique_ptr<EnvironmentActions> actions;
    static Engine* actionsEngine = nullptr;
    if (!actions || actionsEngine != &engine) {
        actionsEngine = &engine;
        actions = std::make_unique<EnvironmentActions>(env, [&engine](bool audio) { if (audio) engine.GetEnvironmentAudio().ConfigChanged(); });
    }
    EnvironmentActions& act = *actions;
    auto report = [&](const ActionResult& r) { if (!r.ok || !r.message.empty()) p.status = r.message; };

    if (ImGui::CollapsingHeader("Time", ImGuiTreeNodeFlags_DefaultOpen)) {
        float hours = static_cast<float>(st.timeOfDay);
        if (ImGui::SliderFloat("Time of day (h)", &hours, 0.0f, 23.99f, "%.2f")) report(act.SetTimeOfDay(hours));
        float scale = cfg.clock.timeScale;
        if (ImGui::SliderFloat("Speed (game s / s)", &scale, 0.0f, 3600.0f, "%.0f", ImGuiSliderFlags_Logarithmic)) report(act.SetTimeScale(scale));
        bool paused = cfg.clock.paused;
        if (ImGui::Checkbox("Paused", &paused)) report(act.SetPaused(paused));
        int day = st.dayOfYear;
        if (ImGui::SliderInt("Day of year", &day, 1, 365)) report(act.SetDayOfYear(day));
        float lat = cfg.climate.latitude;
        if (ImGui::SliderFloat("Latitude", &lat, -66.0f, 66.0f, "%.1f")) report(act.SetLatitude(lat));
        float temp = cfg.climate.meanTemperature;
        if (ImGui::SliderFloat("Mean temperature (C)", &temp, -25.0f, 40.0f, "%.1f")) report(act.SetMeanTemperature(temp));
        ImGui::Text("Sun %+.1f deg, moon phase %.2f, air %.1f C, humidity %.0f %%", st.sunElevation, st.moonPhase, st.airTemperature, st.humidity * 100.0f);
    }
    if (ImGui::CollapsingHeader("Weather", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Combo("Preset", &p.weather, kWeatherNames, kPanelWeatherCount);
        ImGui::SliderFloat("Transition (game s)", &p.transition, 0.0f, 3600.0f, "%.0f");
        if (ImGui::Button("Apply preset")) report(act.ApplyWeatherPreset(p.weather, p.transition));
        ImGui::SameLine();
        bool autoWeather = cfg.autoWeather;
        if (ImGui::Checkbox("Automatic weather", &autoWeather)) report(act.SetAutomaticWeather(autoWeather));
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
            if ((edit && p.customLive) || ImGui::Button("Apply custom")) report(act.ApplyCustomWeather(p.custom, p.customLive ? 0.0f : p.transition));
            ImGui::TreePop();
        }
        if (ImGui::Button("Lightning strike")) report(act.TriggerLightning(at + glm::vec3(500.0f, 0.0f, 700.0f)));
    }
    if (ImGui::CollapsingHeader("Atmosphere and quality")) {
        float haze = cfg.haze, sun = cfg.sunIntensity, night = cfg.nightBrightness;
        if (ImGui::SliderFloat("Haze", &haze, 0.1f, 6.0f)) report(act.SetHaze(haze));
        if (ImGui::SliderFloat("Sun intensity", &sun, 0.0f, 3.0f)) report(act.SetSunIntensity(sun));
        if (ImGui::SliderFloat("Night brightness", &night, 0.0f, 4.0f)) report(act.SetNightBrightness(night));
        int q = static_cast<int>(cfg.quality);
        if (ImGui::Combo("Quality", &q, kQualityNames, kPanelQualityCount)) report(act.SetQuality(q));
        bool grass = cfg.autoGrass;
        if (ImGui::Checkbox("Automatic grass", &grass)) report(act.SetAutomaticGrass(grass));
    }
    if (ImGui::CollapsingHeader("Water")) {
        ImGui::DragFloat3("New size (x, depth, z)", &p.waterSize.x, 0.2f, 1.0f, 500.0f);
        if (ImGui::Button("Add lake at target")) report(act.AddLake(at, p.waterSize));
        for (size_t i = 0; i < cfg.water.size(); ++i) {
            WaterBodyDesc w = cfg.water[i];
            ImGui::PushID(static_cast<int>(i) + 1000);
            if (ImGui::TreeNode(w.name.c_str())) {
                bool edit = false;
                edit |= ImGui::DragFloat("Surface height", &w.surfaceHeight, 0.02f);
                edit |= ImGui::SliderFloat("Wave scale", &w.waveScale, 0.0f, 4.0f);
                edit |= ImGui::DragFloat2("Flow (m/s)", &w.flow.x, 0.05f, -5.0f, 5.0f);
                edit |= ImGui::SliderFloat("Turbidity", &w.turbidity, 0.0f, 1.0f);
                edit |= ImGui::ColorEdit3("Absorption", &w.absorption.x);
                edit |= ImGui::SliderFloat("Refractive index", &w.ior, 1.0f, 2.5f);
                if (edit) report(act.EditWater(static_cast<int>(i), w.surfaceHeight, w.waveScale, w.flow, w.turbidity, w.absorption, w.ior));
                ImGui::Text("Level now %.2f m (rain rise)", env.WaterLevel(static_cast<int>(i)));
                if (ImGui::Button("Remove")) { report(act.RemoveWater(static_cast<int>(i))); ImGui::TreePop(); ImGui::PopID(); break; }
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
        if (ImGui::Button("Plant area at target")) report(act.PlantArea(p.vegLayer, at, p.vegSize, p.vegDensity));
        const int rm = ListWithRemove(cfg.vegetationAreas, [](const VegetationArea& a) { return std::format("{} ({:.0f},{:.0f})-({:.0f},{:.0f}) x{:.1f}", a.layer, a.min.x, a.min.y, a.max.x, a.max.y, a.densityScale); });
        if (rm >= 0) report(act.RemoveVegetationArea(rm));
        for (size_t i = 0; i < cfg.vegetationLayers.size(); ++i) {
            glm::vec3 c = cfg.vegetationLayers[i].color;
            if (ImGui::ColorEdit3(cfg.vegetationLayers[i].name.c_str(), &c.x)) report(act.SetVegetationColor(static_cast<int>(i), c));
        }
    }
    if (ImGui::CollapsingHeader("Sounds and acoustics")) {
        AudioEngine& audio = engine.GetAudio();
        for (int b = 0; b < static_cast<int>(AudioBus::Count); ++b) {
            float v = audio.BusVolume(static_cast<AudioBus>(b));
            if (ImGui::SliderFloat(AudioBusName(static_cast<AudioBus>(b)), &v, 0.0f, 2.0f)) audio.SetBusVolume(static_cast<AudioBus>(b), v);
        }
        ImGui::Combo("Sound", &p.soundIndex, kSounds, kPanelSoundCount);
        ImGui::SliderFloat("Volume", &p.soundVolume, 0.0f, 2.0f);
        ImGui::SliderFloat("Range (m)", &p.soundRange, 5.0f, 200.0f);
        if (ImGui::Button("Place sound at target")) report(act.PlaceSound(p.soundIndex, at, p.soundVolume, p.soundRange));
        const int rs = ListWithRemove(cfg.sounds, [](const AudioEmitterConfig& s) { return std::format("{}: {}", s.name, s.file); });
        if (rs >= 0) report(act.RemoveSound(rs));
        ImGui::Separator();
        ImGui::Combo("Reverb", &p.reverbIndex, kReverbNames, kPanelReverbCount);
        ImGui::DragFloat3("Zone size", &p.zoneSize.x, 0.2f, 1.0f, 200.0f);
        if (ImGui::Button("Add acoustic zone at target")) report(act.AddAcousticZone(p.reverbIndex, at, p.zoneSize));
        const int rz = ListWithRemove(cfg.acousticZones, [](const AcousticZoneConfig& z) { return std::format("{} ({})", z.name, z.preset); });
        if (rz >= 0) report(act.RemoveAcousticZone(rz));
        EnvironmentAudio& ea = engine.GetEnvironmentAudio();
        ImGui::SliderFloat("Rain", &ea.rainGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Wind", &ea.windGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Ambience", &ea.ambienceGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Thunder", &ea.thunderGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Footsteps", &ea.footstepGain, 0.0f, 2.0f);
        ImGui::SliderFloat("Vehicles", &ea.vehicleGain, 0.0f, 2.0f);
    }
    if (ImGui::CollapsingHeader("Volumes and particles")) {
        if (ImGui::Button("Fog volume at target")) report(act.AddFogVolume(at));
        ImGui::SameLine();
        if (ImGui::Button("Snow volume at target")) report(act.AddSnowVolume(at));
        for (size_t i = 0; i < cfg.fogVolumes.size(); ++i) {
            float d = cfg.fogVolumes[i].density;
            if (ImGui::SliderFloat(std::format("{} density", cfg.fogVolumes[i].name).c_str(), &d, 0.0f, 0.3f)) report(act.SetFogDensity(static_cast<int>(i), d));
        }
        const int rf = ListWithRemove(cfg.fogVolumes, [](const FogVolume& f) { return f.name; });
        if (rf >= 0) report(act.RemoveFogVolume(rf));
        const int rw = ListWithRemove(cfg.weatherVolumes, [](const WeatherVolume& w) { return w.name; });
        if (rw >= 0) report(act.RemoveWeatherVolume(rw));
        ImGui::Combo("Particle kind", &p.particleKind, kParticleNames, kPanelParticleCount);
        ImGui::SliderFloat("Rate (/s)", &p.particleRate, 1.0f, 500.0f);
        if (ImGui::Button("Particle emitter at target")) report(act.AddParticleEmitter(p.particleKind, at, p.particleRate));
        const int rp = ListWithRemove(cfg.particles, [](const ParticleEmitterDesc& d) { return std::format("{} ({:.0f}/s)", d.name, d.rate); });
        if (rp >= 0) report(act.RemoveParticleEmitter(rp));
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
                if (edit) report(act.EditSurfaceMaterial(m));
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
        const auto u8 = path.u8string();
        const std::string pathText(u8.begin(), u8.end());
        if (ImGui::Button("Save")) report(act.Save(pathText));
        ImGui::SameLine();
        if (ImGui::Button("Load")) {
            report(act.Load(pathText));
            engine.GetAudio().maxRealVoices = static_cast<uint32_t>(env.Quality().audioVoices);
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy state")) ImGui::SetClipboardText(env.SaveState().c_str());
    }
    if (!p.status.empty()) ImGui::TextWrapped("%s", p.status.c_str());
    ImGui::End();
}

} // namespace mage
