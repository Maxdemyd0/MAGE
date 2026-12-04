// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - the actions behind the Environment panel, without any UI. Every button, slider and list of the
// panel calls one of these, so they can be tested headlessly (tests/EnvironmentTests.cpp): inputs are
// validated (index ranges, NaN / infinity, sizes), values are clamped to the ranges the sliders offer,
// and each action reports what happened. 'notify' (optional) is called after an action changed the
// configuration, with 'audio' set when sounds / zones / water (acoustics) changed.

#include "environment/Environment.h"

#include <functional>
#include <string>

namespace mage {

struct ActionResult {
    bool ok = false;
    std::string message;   // what happened, or why the input was refused
    int index = -1;        // index of the created item (where applicable)
    explicit operator bool() const { return ok; }
};

inline constexpr int kPanelWeatherCount = 8, kPanelQualityCount = 4, kPanelParticleCount = 7, kPanelReverbCount = 8, kPanelSoundCount = 9;

struct MAGE_API PanelChoices {
    static const char* const* Weather();
    static const char* const* Quality();
    static const char* const* Particles();
    static const char* const* Reverb();
    static const char* const* Sounds();
};

class MAGE_API EnvironmentActions {
public:
    explicit EnvironmentActions(EnvironmentSystem& env, std::function<void(bool audio)> notify = {}) : m_env(env), m_notify(std::move(notify)) {}

    // ---- Time
    ActionResult SetTimeOfDay(double hours);              // wraps into 0..24
    ActionResult SetTimeScale(float gameSecondsPerSecond);// clamped to 0..3600
    ActionResult SetPaused(bool paused);
    ActionResult SetDayOfYear(int day);                   // 1..365
    ActionResult SetLatitude(float degrees);              // clamped to +-66
    ActionResult SetMeanTemperature(float celsius);       // clamped to -25..40
    // ---- Weather
    ActionResult ApplyWeatherPreset(int presetIndex, float transitionGameSeconds);
    ActionResult SetAutomaticWeather(bool enabled);
    ActionResult ApplyCustomWeather(const WeatherState& state, float transitionGameSeconds); // each field clamped
    ActionResult TriggerLightning(const glm::vec3& position);
    // ---- Atmosphere and quality
    ActionResult SetHaze(float v);                        // 0.1..6
    ActionResult SetSunIntensity(float v);                // 0..3
    ActionResult SetNightBrightness(float v);             // 0..4
    ActionResult SetQuality(int qualityIndex);
    ActionResult SetAutomaticGrass(bool enabled);
    // ---- Water
    ActionResult AddLake(const glm::vec3& at, const glm::vec3& size /* x, depth, z */);
    ActionResult RemoveWater(int index);
    ActionResult EditWater(int index, float surfaceHeight, float waveScale, const glm::vec2& flow, float turbidity, const glm::vec3& absorption, float ior);
    // ---- Vegetation
    ActionResult PlantArea(int layerIndex, const glm::vec3& at, float size, float densityScale);
    ActionResult RemoveVegetationArea(int index);
    ActionResult SetVegetationColor(int layerIndex, const glm::vec3& color);
    // ---- Sounds and acoustics
    ActionResult PlaceSound(int soundIndex, const glm::vec3& at, float volume, float range);
    ActionResult RemoveSound(int index);
    ActionResult AddAcousticZone(int reverbIndex, const glm::vec3& at, const glm::vec3& size);
    ActionResult RemoveAcousticZone(int index);
    // ---- Volumes and particles
    ActionResult AddFogVolume(const glm::vec3& at);
    ActionResult SetFogDensity(int index, float density); // 0..0.3
    ActionResult RemoveFogVolume(int index);
    ActionResult AddSnowVolume(const glm::vec3& at);
    ActionResult RemoveWeatherVolume(int index);
    ActionResult AddParticleEmitter(int kindIndex, const glm::vec3& at, float rate);
    ActionResult RemoveParticleEmitter(int index);
    // ---- Surface materials
    ActionResult EditSurfaceMaterial(const SurfaceMaterial& edited);  // by name; every value clamped to [0, 1.5]
    // ---- Persistence
    ActionResult Save(const std::string& path);
    ActionResult Load(const std::string& path);           // keeps what loaded sectors contributed ("sector:" items)

    int NextCounter() { return ++m_counter; }

private:
    ActionResult Done(const std::string& message, bool audio, int index = -1);
    static ActionResult Refuse(const std::string& why) { return {false, why, -1}; }
    EnvironmentSystem& m_env;
    std::function<void(bool)> m_notify;
    int m_counter = 0;
};

} // namespace mage
