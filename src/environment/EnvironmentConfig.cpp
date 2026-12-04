// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Environment presets, defaults and JSON serialization.
#include "environment/Environment.h"
#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace mage {

using json = nlohmann::json;

// ============================================================================ Materials
std::vector<SurfaceMaterial> DefaultSurfaceMaterials() {
    auto make = [](const char* name, float porosity, float film, float puddle, float wet, float snow, float ice, float absLow,
                   float absHigh, float transmission, float albedo, float retention, float infiltration, const char* steps, bool veg) {
        SurfaceMaterial m;
        m.name = name;
        m.porosity = porosity;
        m.filmCapacity = film;
        m.puddleCapacity = puddle;
        m.frictionWet = wet;
        m.frictionSnow = snow;
        m.frictionIce = ice;
        m.soundAbsorptionLow = absLow;
        m.soundAbsorptionHigh = absHigh;
        m.soundTransmission = transmission;
        m.albedo = albedo;
        m.snowRetention = retention;
        m.infiltration = infiltration;
        m.footsteps = steps;
        m.vegetation = veg;
        return m;
    };
    //            name        poros film  puddle wet   snow  ice   absL  absH  trans alb  snow  infil steps       veg
    return {make("concrete", 0.50f, 0.6f, 5.0f, 0.80f, 0.40f, 0.12f, 0.01f, 0.03f, 0.04f, 0.35f, 1.0f, 0.1f, "concrete", false),
            make("asphalt",  0.60f, 0.5f, 7.0f, 0.75f, 0.35f, 0.10f, 0.02f, 0.05f, 0.04f, 0.10f, 1.0f, 0.0f, "asphalt", false),
            make("brick",    0.65f, 0.8f, 3.0f, 0.80f, 0.40f, 0.12f, 0.02f, 0.05f, 0.05f, 0.30f, 1.0f, 0.2f, "concrete", false),
            make("wood",     0.45f, 0.5f, 1.5f, 0.70f, 0.35f, 0.15f, 0.10f, 0.12f, 0.18f, 0.35f, 1.0f, 0.3f, "wood", false),
            make("metal",    0.00f, 0.3f, 1.0f, 0.65f, 0.30f, 0.08f, 0.01f, 0.02f, 0.10f, 0.50f, 0.8f, 0.0f, "metal", false),
            make("glass",    0.00f, 0.2f, 0.5f, 0.60f, 0.30f, 0.08f, 0.04f, 0.03f, 0.35f, 0.08f, 0.6f, 0.0f, "glass", false),
            make("grass",    0.35f, 1.2f, 2.0f, 0.72f, 0.45f, 0.20f, 0.25f, 0.60f, 0.90f, 0.22f, 1.0f, 8.0f, "grass", true),
            make("dirt",     0.85f, 1.5f, 12.0f, 0.55f, 0.40f, 0.20f, 0.15f, 0.40f, 0.30f, 0.25f, 1.0f, 3.0f, "dirt", true),
            make("gravel",   0.55f, 1.0f, 3.0f, 0.85f, 0.45f, 0.25f, 0.20f, 0.45f, 0.50f, 0.30f, 1.0f, 12.0f, "gravel", false),
            make("water",    0.00f, 0.0f, 0.0f, 0.50f, 0.50f, 0.10f, 0.01f, 0.01f, 0.20f, 0.06f, 0.0f, 0.0f, "water", false),
            make("fabric",   0.90f, 2.0f, 0.0f, 0.90f, 0.60f, 0.30f, 0.30f, 0.70f, 0.40f, 0.40f, 1.0f, 20.0f, "carpet", false),
            make("foliage",  0.30f, 0.8f, 0.0f, 0.75f, 0.45f, 0.20f, 0.20f, 0.50f, 0.85f, 0.20f, 0.8f, 30.0f, "grass", false)};
}

// ============================================================================ Weather
const char* WeatherName(WeatherType t) {
    static const char* names[] = {"clear", "partly_cloudy", "overcast", "rain", "heavy_rain", "thunderstorm", "snow", "fog"};
    const auto i = static_cast<size_t>(t);
    return i < std::size(names) ? names[i] : "clear";
}

WeatherType WeatherFromName(const std::string& name) {
    for (int i = 0; i < static_cast<int>(WeatherType::Count); ++i)
        if (name == WeatherName(static_cast<WeatherType>(i))) return static_cast<WeatherType>(i);
    return WeatherType::Clear;
}

WeatherState WeatherPreset(WeatherType t) {
    WeatherState w;
    switch (t) {
        case WeatherType::Clear: w = {0.05f, 0.0f, 0.0f, 0.0f, 2.5f, 0.2f, 220.0f, 0.0f, 0.0f, 0.45f}; break;
        case WeatherType::PartlyCloudy: w = {0.45f, 0.05f, 0.0f, 0.0f, 4.0f, 0.3f, 230.0f, 0.0f, -0.5f, 0.55f}; break;
        case WeatherType::Overcast: w = {0.95f, 0.25f, 0.0f, 0.3f, 5.0f, 0.3f, 240.0f, 0.0f, -2.0f, 0.75f}; break;
        case WeatherType::Rain: w = {1.0f, 0.45f, 4.0f, 0.8f, 6.0f, 0.4f, 240.0f, 0.0f, -3.5f, 0.92f}; break;
        case WeatherType::HeavyRain: w = {1.0f, 0.65f, 15.0f, 2.0f, 9.0f, 0.5f, 250.0f, 0.0f, -4.5f, 0.97f}; break;
        case WeatherType::Thunderstorm: w = {1.0f, 0.85f, 25.0f, 2.5f, 13.0f, 0.75f, 260.0f, 3.0f, -5.0f, 0.97f}; break;
        case WeatherType::Snow: w = {1.0f, 0.3f, 2.5f, 1.2f, 4.0f, 0.3f, 10.0f, 0.0f, -18.0f, 0.88f}; break;
        case WeatherType::Fog: w = {0.7f, 0.1f, 0.0f, 12.0f, 0.8f, 0.05f, 200.0f, 0.0f, -2.5f, 0.99f}; break;
        default: break;
    }
    return w;
}

WeatherState LerpWeather(const WeatherState& a, const WeatherState& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto l = [t](float x, float y) { return x + (y - x) * t; };
    WeatherState r;
    r.cloudCover = l(a.cloudCover, b.cloudCover);
    r.cloudDarkness = l(a.cloudDarkness, b.cloudDarkness);
    r.precipitation = l(a.precipitation, b.precipitation);
    r.fog = l(a.fog, b.fog);
    r.windSpeed = l(a.windSpeed, b.windSpeed);
    r.gustiness = l(a.gustiness, b.gustiness);
    // Shortest way around the compass.
    const float d = std::remainder(b.windDirectionDeg - a.windDirectionDeg, 360.0f);
    r.windDirectionDeg = std::fmod(a.windDirectionDeg + d * t + 360.0f, 360.0f);
    r.lightningRate = l(a.lightningRate, b.lightningRate);
    r.temperatureOffset = l(a.temperatureOffset, b.temperatureOffset);
    r.humidity = l(a.humidity, b.humidity);
    return r;
}

const char* QualityName(EnvironmentQuality q) {
    static const char* names[] = {"low", "medium", "high", "ultra"};
    return names[std::min<size_t>(static_cast<size_t>(q), 3)];
}

QualitySettings QualityPreset(EnvironmentQuality q) {
    QualitySettings s;
    switch (q) {
        case EnvironmentQuality::Low:
            s.fieldRadius = 96; s.nearRadius = 40; s.nearInterval = 0.25f; s.farInterval = 1.0f;
            s.grassDensityScale = 0.35f; s.grassDistance = 35; s.treeDistance = 200; s.maxParticles = 8192;
            s.volumetricSteps = 12; s.renderScale = 0.5f; s.screenSpaceReflections = false; s.audioVoices = 24;
            break;
        case EnvironmentQuality::Medium:
            s.fieldRadius = 128; s.nearRadius = 52; s.nearInterval = 0.15f; s.farInterval = 0.75f;
            s.grassDensityScale = 0.6f; s.grassDistance = 50; s.treeDistance = 300; s.maxParticles = 24576;
            s.volumetricSteps = 20; s.renderScale = 0.5f; s.screenSpaceReflections = true; s.audioVoices = 32;
            break;
        case EnvironmentQuality::High: break;
        case EnvironmentQuality::Ultra:
            s.fieldRadius = 224; s.nearRadius = 96; s.nearInterval = 0.05f; s.farInterval = 0.3f;
            s.grassDensityScale = 1.5f; s.grassDistance = 110; s.treeDistance = 600; s.maxParticles = 131072;
            s.volumetricSteps = 48; s.renderScale = 1.0f; s.audioVoices = 64;
            break;
    }
    return s;
}

// ============================================================================ JSON
namespace {

json Vec(const glm::vec2& v) { return json::array({v.x, v.y}); }
json Vec(const glm::vec3& v) { return json::array({v.x, v.y, v.z}); }
json Vec(const glm::vec4& v) { return json::array({v.x, v.y, v.z, v.w}); }
template <class T> void Get(const json& j, const char* key, T& out) {
    if (auto it = j.find(key); it != j.end() && !it->is_null()) out = it->get<T>();
}
void GetVec(const json& j, const char* key, glm::vec2& v) { if (auto it = j.find(key); it != j.end() && it->is_array() && it->size() >= 2) v = {(*it)[0].get<float>(), (*it)[1].get<float>()}; }
void GetVec(const json& j, const char* key, glm::vec3& v) { if (auto it = j.find(key); it != j.end() && it->is_array() && it->size() >= 3) v = {(*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>()}; }
void GetVec(const json& j, const char* key, glm::vec4& v) { if (auto it = j.find(key); it != j.end() && it->is_array() && it->size() >= 4) v = {(*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>(), (*it)[3].get<float>()}; }

json WeatherJson(const WeatherState& w) {
    return {{"cloudCover", w.cloudCover}, {"cloudDarkness", w.cloudDarkness}, {"precipitation", w.precipitation}, {"fog", w.fog},
            {"windSpeed", w.windSpeed}, {"gustiness", w.gustiness}, {"windDirection", w.windDirectionDeg},
            {"lightningRate", w.lightningRate}, {"temperatureOffset", w.temperatureOffset}, {"humidity", w.humidity}};
}
WeatherState WeatherFromJson(const json& j) {
    WeatherState w;
    if (j.is_string()) return WeatherPreset(WeatherFromName(j.get<std::string>()));
    if (auto it = j.find("preset"); it != j.end()) w = WeatherPreset(WeatherFromName(it->get<std::string>()));
    Get(j, "cloudCover", w.cloudCover); Get(j, "cloudDarkness", w.cloudDarkness); Get(j, "precipitation", w.precipitation);
    Get(j, "fog", w.fog); Get(j, "windSpeed", w.windSpeed); Get(j, "gustiness", w.gustiness); Get(j, "windDirection", w.windDirectionDeg);
    Get(j, "lightningRate", w.lightningRate); Get(j, "temperatureOffset", w.temperatureOffset); Get(j, "humidity", w.humidity);
    return w;
}

const char* WaterTypeName(WaterType t) { return t == WaterType::River ? "river" : t == WaterType::Ocean ? "ocean" : "lake"; }
WaterType WaterTypeFromName(const std::string& s) { return s == "river" ? WaterType::River : s == "ocean" ? WaterType::Ocean : WaterType::Lake; }
const char* VegKindName(VegetationKind k) { return k == VegetationKind::Tree ? "tree" : k == VegetationKind::Bush ? "bush" : "grass"; }
VegetationKind VegKindFromName(const std::string& s) { return s == "tree" ? VegetationKind::Tree : s == "bush" ? VegetationKind::Bush : VegetationKind::Grass; }
const char* ParticleKindName(ParticleKind k) {
    static const char* n[] = {"dust", "smoke", "mist", "sparks", "splash", "steam", "custom"};
    return n[std::min<size_t>(static_cast<size_t>(k), 6)];
}
ParticleKind ParticleKindFromName(const std::string& s) {
    for (int i = 0; i < 7; ++i) if (s == ParticleKindName(static_cast<ParticleKind>(i))) return static_cast<ParticleKind>(i);
    return ParticleKind::Custom;
}

} // namespace

std::string EnvironmentConfigToJson(const EnvironmentConfig& c) {
    json j;
    j["climate"] = {{"latitude", c.climate.latitude}, {"dayOfYear", c.climate.dayOfYear}, {"meanTemperature", c.climate.meanTemperature},
                    {"diurnalRange", c.climate.diurnalRange}, {"altitude", c.climate.altitude}};
    j["clock"] = {{"timeOfDay", c.clock.timeOfDay}, {"timeScale", c.clock.timeScale}, {"paused", c.clock.paused}};
    j["weather"] = WeatherName(c.weather);
    j["autoWeather"] = c.autoWeather;
    j["autoWeatherMinutes"] = c.autoWeatherMinutes;
    j["transitionMinutes"] = c.transitionMinutes;
    j["haze"] = c.haze;
    j["sunIntensity"] = c.sunIntensity;
    j["nightBrightness"] = c.nightBrightness;
    j["cellSize"] = c.cellSize;
    j["quality"] = QualityName(c.quality);
    j["autoGrass"] = c.autoGrass;
    for (const SurfaceMaterial& m : c.materials)
        j["materials"].push_back({{"name", m.name}, {"porosity", m.porosity}, {"filmCapacity", m.filmCapacity}, {"puddleCapacity", m.puddleCapacity},
                                  {"frictionDry", m.frictionDry}, {"frictionWet", m.frictionWet}, {"frictionSnow", m.frictionSnow}, {"frictionIce", m.frictionIce},
                                  {"absorptionLow", m.soundAbsorptionLow}, {"absorptionHigh", m.soundAbsorptionHigh}, {"transmission", m.soundTransmission},
                                  {"albedo", m.albedo}, {"snowRetention", m.snowRetention}, {"infiltration", m.infiltration}, {"footsteps", m.footsteps},
                                  {"vegetation", m.vegetation}});
    for (const WeatherVolume& v : c.weatherVolumes)
        j["weatherVolumes"].push_back({{"name", v.name}, {"min", Vec(v.min)}, {"max", Vec(v.max)}, {"blend", v.blend}, {"weather", WeatherJson(v.weather)}});
    for (const FogVolume& v : c.fogVolumes)
        j["fogVolumes"].push_back({{"name", v.name}, {"min", Vec(v.min)}, {"max", Vec(v.max)}, {"density", v.density}, {"edgeFade", v.edgeFade}, {"color", Vec(v.color)}});
    for (const WaterBodyDesc& w : c.water)
        j["water"].push_back({{"name", w.name}, {"type", WaterTypeName(w.type)}, {"min", Vec(w.min)}, {"max", Vec(w.max)}, {"surfaceHeight", w.surfaceHeight},
                              {"bottomHeight", w.bottomHeight}, {"flow", Vec(w.flow)}, {"waveScale", w.waveScale}, {"absorption", Vec(w.absorption)},
                              {"scatter", Vec(w.scatterColor)}, {"turbidity", w.turbidity}, {"ior", w.ior}, {"catchment", w.catchment}, {"maxRise", w.maxRise},
                              {"evaporationScale", w.evaporationScale}, {"buoyancy", w.buoyancy}, {"linearDrag", w.linearDrag}, {"angularDrag", w.angularDrag}});
    for (const VegetationLayer& l : c.vegetationLayers)
        j["vegetationLayers"].push_back({{"name", l.name}, {"kind", VegKindName(l.kind)}, {"density", l.density}, {"minScale", l.minScale}, {"maxScale", l.maxScale},
                                         {"color", Vec(l.color)}, {"maxDistance", l.maxDistance}, {"collision", l.collision}, {"automatic", l.automatic}, {"seed", l.seed}});
    for (const VegetationArea& a : c.vegetationAreas)
        j["vegetationAreas"].push_back({{"layer", a.layer}, {"min", Vec(a.min)}, {"max", Vec(a.max)}, {"densityScale", a.densityScale}, {"anySurface", a.anySurface}});
    for (const ParticleEmitterDesc& p : c.particles)
        j["particles"].push_back({{"name", p.name}, {"kind", ParticleKindName(p.kind)}, {"position", Vec(p.position)}, {"area", Vec(p.areaHalfExtents)},
                                  {"rate", p.rate}, {"lifetime", p.lifetime}, {"velocity", Vec(p.velocity)}, {"jitter", p.velocityJitter}, {"size", p.size},
                                  {"sizeGrowth", p.sizeGrowth}, {"color", Vec(p.color)}, {"gravity", p.gravity}, {"wind", p.windInfluence}, {"drag", p.drag},
                                  {"collide", p.collide}, {"emissive", p.emissive}, {"enabled", p.enabled}, {"weatherScaled", p.weatherScaled}});
    for (const AudioEmitterConfig& s : c.sounds)
        j["sounds"].push_back({{"name", s.name}, {"file", s.file}, {"position", Vec(s.position)}, {"area", Vec(s.areaHalfExtents)}, {"volume", s.volume},
                               {"minDistance", s.minDistance}, {"maxDistance", s.maxDistance}, {"outdoor", s.outdoor}, {"bus", s.bus}, {"timeOfDay", s.timeOfDay}});
    for (const AcousticZoneConfig& z : c.acousticZones)
        j["acousticZones"].push_back({{"name", z.name}, {"min", Vec(z.min)}, {"max", Vec(z.max)}, {"preset", z.preset}, {"fade", z.fade},
                                      {"priority", z.priority}, {"indoor", z.indoor}});
    return j.dump(2);
}

bool ParseEnvironmentConfig(const std::string& text, EnvironmentConfig& c, std::string* error) {
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    if (!j.is_object()) { if (error) *error = "environment config must be a JSON object"; return false; }
    try {
        if (auto it = j.find("climate"); it != j.end()) {
            Get(*it, "latitude", c.climate.latitude); Get(*it, "dayOfYear", c.climate.dayOfYear);
            Get(*it, "meanTemperature", c.climate.meanTemperature); Get(*it, "diurnalRange", c.climate.diurnalRange); Get(*it, "altitude", c.climate.altitude);
        }
        if (auto it = j.find("clock"); it != j.end()) {
            Get(*it, "timeOfDay", c.clock.timeOfDay); Get(*it, "timeScale", c.clock.timeScale); Get(*it, "paused", c.clock.paused);
        }
        if (auto it = j.find("weather"); it != j.end() && it->is_string()) c.weather = WeatherFromName(it->get<std::string>());
        Get(j, "autoWeather", c.autoWeather); Get(j, "autoWeatherMinutes", c.autoWeatherMinutes); Get(j, "transitionMinutes", c.transitionMinutes);
        Get(j, "haze", c.haze); Get(j, "sunIntensity", c.sunIntensity); Get(j, "nightBrightness", c.nightBrightness); Get(j, "cellSize", c.cellSize);
        Get(j, "autoGrass", c.autoGrass);
        if (auto it = j.find("quality"); it != j.end() && it->is_string()) {
            const std::string q = it->get<std::string>();
            c.quality = q == "low" ? EnvironmentQuality::Low : q == "medium" ? EnvironmentQuality::Medium : q == "ultra" ? EnvironmentQuality::Ultra : EnvironmentQuality::High;
        }
        for (const json& m : j.value("materials", json::array())) {
            SurfaceMaterial s;
            const std::string name = m.value("name", std::string());
            for (const SurfaceMaterial& d : DefaultSurfaceMaterials()) if (d.name == name) s = d; // start from the default of that name
            s.name = name;
            Get(m, "porosity", s.porosity); Get(m, "filmCapacity", s.filmCapacity); Get(m, "puddleCapacity", s.puddleCapacity);
            Get(m, "frictionDry", s.frictionDry); Get(m, "frictionWet", s.frictionWet); Get(m, "frictionSnow", s.frictionSnow); Get(m, "frictionIce", s.frictionIce);
            Get(m, "absorptionLow", s.soundAbsorptionLow); Get(m, "absorptionHigh", s.soundAbsorptionHigh); Get(m, "transmission", s.soundTransmission);
            Get(m, "albedo", s.albedo); Get(m, "snowRetention", s.snowRetention); Get(m, "infiltration", s.infiltration); Get(m, "footsteps", s.footsteps);
            Get(m, "vegetation", s.vegetation);
            c.materials.push_back(s);
        }
        for (const json& v : j.value("weatherVolumes", json::array())) {
            WeatherVolume w;
            Get(v, "name", w.name); GetVec(v, "min", w.min); GetVec(v, "max", w.max); Get(v, "blend", w.blend);
            if (auto it = v.find("weather"); it != v.end()) w.weather = WeatherFromJson(*it);
            c.weatherVolumes.push_back(w);
        }
        for (const json& v : j.value("fogVolumes", json::array())) {
            FogVolume f;
            Get(v, "name", f.name); GetVec(v, "min", f.min); GetVec(v, "max", f.max); Get(v, "density", f.density); Get(v, "edgeFade", f.edgeFade); GetVec(v, "color", f.color);
            c.fogVolumes.push_back(f);
        }
        for (const json& v : j.value("water", json::array())) {
            WaterBodyDesc w;
            Get(v, "name", w.name);
            if (auto it = v.find("type"); it != v.end()) w.type = WaterTypeFromName(it->get<std::string>());
            GetVec(v, "min", w.min); GetVec(v, "max", w.max); Get(v, "surfaceHeight", w.surfaceHeight); Get(v, "bottomHeight", w.bottomHeight);
            GetVec(v, "flow", w.flow); Get(v, "waveScale", w.waveScale); GetVec(v, "absorption", w.absorption); GetVec(v, "scatter", w.scatterColor);
            Get(v, "turbidity", w.turbidity); Get(v, "ior", w.ior); Get(v, "catchment", w.catchment); Get(v, "maxRise", w.maxRise); Get(v, "evaporationScale", w.evaporationScale);
            Get(v, "buoyancy", w.buoyancy); Get(v, "linearDrag", w.linearDrag); Get(v, "angularDrag", w.angularDrag);
            c.water.push_back(w);
        }
        for (const json& v : j.value("vegetationLayers", json::array())) {
            VegetationLayer l;
            Get(v, "name", l.name);
            if (auto it = v.find("kind"); it != v.end()) l.kind = VegKindFromName(it->get<std::string>());
            Get(v, "density", l.density); Get(v, "minScale", l.minScale); Get(v, "maxScale", l.maxScale); GetVec(v, "color", l.color);
            Get(v, "maxDistance", l.maxDistance); Get(v, "collision", l.collision); Get(v, "automatic", l.automatic); Get(v, "seed", l.seed);
            c.vegetationLayers.push_back(l);
        }
        for (const json& v : j.value("vegetationAreas", json::array())) {
            VegetationArea a;
            Get(v, "layer", a.layer); GetVec(v, "min", a.min); GetVec(v, "max", a.max); Get(v, "densityScale", a.densityScale); Get(v, "anySurface", a.anySurface);
            c.vegetationAreas.push_back(a);
        }
        for (const json& v : j.value("particles", json::array())) {
            ParticleEmitterDesc p;
            Get(v, "name", p.name);
            if (auto it = v.find("kind"); it != v.end()) p.kind = ParticleKindFromName(it->get<std::string>());
            GetVec(v, "position", p.position); GetVec(v, "area", p.areaHalfExtents); Get(v, "rate", p.rate); Get(v, "lifetime", p.lifetime);
            GetVec(v, "velocity", p.velocity); Get(v, "jitter", p.velocityJitter); Get(v, "size", p.size); Get(v, "sizeGrowth", p.sizeGrowth);
            GetVec(v, "color", p.color); Get(v, "gravity", p.gravity); Get(v, "wind", p.windInfluence); Get(v, "drag", p.drag);
            Get(v, "collide", p.collide); Get(v, "emissive", p.emissive); Get(v, "enabled", p.enabled); Get(v, "weatherScaled", p.weatherScaled);
            c.particles.push_back(p);
        }
        for (const json& v : j.value("sounds", json::array())) {
            AudioEmitterConfig s;
            Get(v, "name", s.name); Get(v, "file", s.file); GetVec(v, "position", s.position); GetVec(v, "area", s.areaHalfExtents);
            Get(v, "volume", s.volume); Get(v, "minDistance", s.minDistance); Get(v, "maxDistance", s.maxDistance); Get(v, "outdoor", s.outdoor);
            Get(v, "bus", s.bus); Get(v, "timeOfDay", s.timeOfDay);
            c.sounds.push_back(s);
        }
        for (const json& v : j.value("acousticZones", json::array())) {
            AcousticZoneConfig z;
            Get(v, "name", z.name); GetVec(v, "min", z.min); GetVec(v, "max", z.max); Get(v, "preset", z.preset); Get(v, "fade", z.fade);
            Get(v, "priority", z.priority); Get(v, "indoor", z.indoor);
            c.acousticZones.push_back(z);
        }
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    c.clock.timeOfDay = std::fmod(std::fmod(c.clock.timeOfDay, 24.0) + 24.0, 24.0);
    c.climate.dayOfYear = std::clamp(c.climate.dayOfYear, 1, 365);
    c.cellSize = std::clamp(c.cellSize, 0.5f, 8.0f);
    return true;
}

bool LoadEnvironmentConfig(const std::string& path, EnvironmentConfig& out, std::string* error) {
    std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!f) { if (error) *error = "cannot open " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    EnvironmentConfig c;
    if (!ParseEnvironmentConfig(ss.str(), c, error)) return false;
    out = std::move(c);
    return true;
}

bool SaveEnvironmentConfig(const std::string& path, const EnvironmentConfig& config) {
    std::ofstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!f) return false;
    f << EnvironmentConfigToJson(config);
    return static_cast<bool>(f);
}

} // namespace mage
