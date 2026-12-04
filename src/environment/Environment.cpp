// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "environment/Environment.h"
#include "core/JobSystem.h"
#include "core/Log.h"
#include "physics/PhysicsWorld.h"
#include "renderer/EnvironmentRender.h"

#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <thread>
#include <unordered_map>

namespace mage {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kChunkCells = 16;
constexpr int kCellsPerChunk = kChunkCells * kChunkCells;
constexpr int kFieldTexture = 128;          // cells across the render texture
constexpr double kHistoryStep = 300.0;      // game seconds between weather history samples
constexpr double kHistoryLength = 7.0 * 86400.0;
constexpr uint64_t kVegetationTag = kVegetationBodyTag;

float Smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

uint32_t Hash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
uint32_t Hash3(int a, int b, uint32_t c) { return Hash(static_cast<uint32_t>(a) * 73856093u ^ Hash(static_cast<uint32_t>(b) * 19349663u ^ Hash(c))); }
float Hash01(int a, int b, uint32_t c) { return static_cast<float>(Hash3(a, b, c) & 0xFFFFFF) / 16777216.0f; }

// Smooth value noise (puddle low spots).
float ValueNoise(float x, float z, uint32_t seed) {
    const int xi = static_cast<int>(std::floor(x)), zi = static_cast<int>(std::floor(z));
    const float fx = x - xi, fz = z - zi;
    const float sx = fx * fx * (3 - 2 * fx), sz = fz * fz * (3 - 2 * fz);
    const float a = Hash01(xi, zi, seed), b = Hash01(xi + 1, zi, seed), c = Hash01(xi, zi + 1, seed), d = Hash01(xi + 1, zi + 1, seed);
    return (a + (b - a) * sx) + ((c + (d - c) * sx) - (a + (b - a) * sx)) * sz;
}

int64_t ChunkKey(int cx, int cz) { return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz); }

struct CellTop { float height = -1e4f; SurfaceId material = kNoSurface; uint8_t valid = 0; uint8_t water = 0; };
struct CellState { float water = 0.0f, snow = 0.0f, temp = 15.0f; };
struct Forcing { float precip = 0, snowFraction = 0, airTemp = 15, humidity = 0.5f, wind = 2, sun = 0; };
struct HistorySample { double t; Forcing f; };

struct Chunk {
    int cx = 0, cz = 0;
    bool sampled = false, needsSample = true, active = false;
    std::array<CellTop, kCellsPerChunk> top{};
    std::array<CellState, kCellsPerChunk> cell{};
    std::array<float, kCellsPerChunk> potential{};
    double lastUpdate = 0.0;      // game seconds
    double nextUpdate = 0.0;      // real seconds
    double lastActive = 0.0;      // game seconds
    std::vector<VegetationInstance> vegetation;
    std::vector<EnvironmentSystem::TreeBody> trees;
    bool treesLive = false;
    float distance = 0.0f;
    Forcing forcing;
};

// Surface water / snow / temperature of one cell over dt game seconds (sub-stepped by the caller).
void StepCell(CellState& s, const SurfaceMaterial& m, const Forcing& f, float dt, float potential) {
    // Surface temperature relaxes towards air temperature plus solar heating (30 min time constant).
    const float evapCool = s.water > 0.05f ? 1.5f : 0.0f;
    const float teq = f.airTemp + f.sun / 1000.0f * (1.0f - m.albedo) * 14.0f - evapCool - f.wind * 0.15f;
    s.temp += (teq - s.temp) * (1.0f - std::exp(-dt / 1800.0f));

    const float rain = f.precip * (1.0f - f.snowFraction) / 3600.0f;  // mm/s
    const float snowfall = f.precip * f.snowFraction / 3600.0f;
    s.water += rain * dt;
    if (s.temp <= 0.5f) s.snow += snowfall * dt * m.snowRetention;
    else s.water += snowfall * dt;

    if (s.snow > 0.0f) {
        // Melt: absorbed sunlight (snow albedo 0.8) / latent heat + degree-day term + warm rain.
        const float sunMelt = f.sun * 0.2f / 334000.0f;
        const float degree = 5.8e-5f * std::max(s.temp, 0.0f) + 5.8e-5f * std::max(f.airTemp, 0.0f) * 0.5f;
        const float rainMelt = rain * std::max(f.airTemp, 0.0f) * 0.0125f;
        const float melt = std::min(s.snow, (sunMelt * (s.temp > -1.0f ? 1.0f : 0.0f) + degree + rainMelt) * dt);
        s.snow -= melt;
        s.water += melt;
        if (m.snowRetention <= 0.0f) { s.water += s.snow; s.snow = 0.0f; }
    }

    if (s.water > 0.0f) {
        // Evaporation (Penman-style): vapour pressure deficit x wind + radiation.
        const float deficit = std::max(0.0f, SaturationVaporPressure(s.temp) - f.humidity * SaturationVaporPressure(f.airTemp));
        const float e = (0.25f * deficit * (1.0f + 0.5f * f.wind)) / 3600.0f + f.sun * 0.5f / 2.45e6f * (1.0f - std::min(f.precip, 1.0f));
        s.water -= std::min(s.water, e * dt * (s.snow > 1.0f ? 0.2f : 1.0f));
        // Soaking in, and run-off of everything above what the surface can hold.
        s.water -= std::min(s.water, m.infiltration / 3600.0f * dt);
        const float capacity = m.filmCapacity + m.puddleCapacity * potential;
        if (s.water > capacity) s.water -= (s.water - capacity) * (1.0f - std::exp(-dt / 90.0f));
    }
    s.water = std::max(s.water, 0.0f);
    s.snow = std::max(s.snow, 0.0f);
}

} // namespace

// ============================================================================ Free functions
float SaturationVaporPressure(float t) { return 0.6108f * std::exp(17.27f * t / (t + 237.3f)); }

glm::vec3 SunDirection(double hours, int day, float latitudeDeg) {
    const float decl = glm::radians(23.44f) * std::sin(2.0f * kPi * (284.0f + static_cast<float>(day)) / 365.0f);
    const float lat = glm::radians(latitudeDeg);
    const float h = glm::radians(15.0f * static_cast<float>(hours - 12.0)); // hour angle
    const float sinEl = std::sin(lat) * std::sin(decl) + std::cos(lat) * std::cos(decl) * std::cos(h);
    const float el = std::asin(std::clamp(sinEl, -1.0f, 1.0f));
    // Azimuth from north, clockwise (east = 90).
    const float cosAz = (std::sin(decl) - std::sin(el) * std::sin(lat)) / std::max(std::cos(el) * std::cos(lat), 1e-5f);
    float az = std::acos(std::clamp(cosAz, -1.0f, 1.0f));
    if (std::sin(h) > 0.0f) az = 2.0f * kPi - az; // afternoon: west
    return glm::normalize(glm::vec3(std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az)));
}

glm::vec3 SunTransmittance(float elevationDeg, float haze) {
    if (elevationDeg < -2.0f) return glm::vec3(0.0f);
    const float z = 90.0f - std::max(elevationDeg, -1.5f);
    // Kasten-Young air mass; Rayleigh optical depth per channel (680 / 550 / 440 nm) + aerosols.
    const float airMass = 1.0f / (std::cos(glm::radians(std::min(z, 90.0f))) + 0.50572f * std::pow(std::max(96.07995f - z, 0.1f), -1.6364f));
    const glm::vec3 rayleigh(0.042f, 0.100f, 0.249f);
    const glm::vec3 aerosol = 0.1f * haze * glm::vec3(std::pow(0.68f, -1.3f), std::pow(0.55f, -1.3f), std::pow(0.44f, -1.3f)) * 0.55f;
    const glm::vec3 t = glm::exp(-airMass * (rayleigh + aerosol));
    return t * Smoothstep(-2.0f, 0.5f, elevationDeg);
}

float GerstnerHeight(const std::vector<WaterWave>& waves, const glm::vec2& xz, float time, glm::vec3* normal) {
    // Height field form of the Gerstner sum (the horizontal displacement only sharpens crests visually,
    // so physics uses the vertical part, which is exact at the wave's own coordinates).
    float h = 0.0f;
    glm::vec2 grad(0.0f);
    for (const WaterWave& w : waves) {
        const float k = 2.0f * kPi / std::max(w.wavelength, 0.01f);
        const float phase = k * glm::dot(w.direction, xz) - w.speed * k * time;
        h += w.amplitude * std::sin(phase);
        grad += w.amplitude * k * std::cos(phase) * w.direction;
    }
    if (normal) *normal = glm::normalize(glm::vec3(-grad.x, 1.0f, -grad.y));
    return h;
}

std::vector<WaterWave> WindWaves(const glm::vec2& wind, float scale, WaterType type) {
    std::vector<WaterWave> out;
    const float speed = glm::length(wind);
    const glm::vec2 dir = speed > 0.01f ? wind / speed : glm::vec2(1, 0);
    // Fetch-limited for lakes / rivers, fully developed for the ocean.
    const float base = (type == WaterType::Ocean ? 0.021f * speed * speed / 9.81f : 0.004f * speed * speed + 0.015f) * scale;
    const float lengths[4] = {type == WaterType::Ocean ? 40.0f : 7.0f, 3.1f, 1.7f, 0.9f};
    const float angles[4] = {0.0f, 0.55f, -0.7f, 1.3f};
    for (int i = 0; i < 4; ++i) {
        const float a = angles[i];
        const glm::vec2 d(dir.x * std::cos(a) - dir.y * std::sin(a), dir.x * std::sin(a) + dir.y * std::cos(a));
        const float len = lengths[i] * (type == WaterType::Ocean ? 1.0f + speed * 0.05f : 1.0f);
        const float amp = std::min(base * len / lengths[0] * (i == 0 ? 1.0f : 0.6f), len * 0.06f);
        out.push_back({d, amp, len, 0.6f, std::sqrt(9.81f * len / (2.0f * kPi))});
    }
    return out;
}

// ============================================================================ Impl
struct EnvironmentSystem::Impl {
    PhysicsWorld* physics = nullptr;
    int staticConsumer = -1;
    SurfaceLookup lookup;
    std::unique_ptr<JobSystem> jobs;
    bool ready = false;

    EnvironmentConfig config;
    QualitySettings quality;
    std::vector<SurfaceMaterial> materials;
    std::vector<VegetationLayer> layers;
    SurfaceId defaultMaterial = 0, waterMaterial = 0;

    EnvironmentState state;
    WeatherState from, to;
    double transitionStart = 0.0, transitionDuration = 1.0;
    double nextAutoWeather = 0.0, nextStrike = -1.0;
    uint32_t rng = 0x9E3779B9u;
    std::vector<LightningStrike> strikes;
    double realTime = 0.0;
    glm::vec3 focus{0.0f};
    bool haveFocus = false;

    std::vector<float> waterRise;                    // per body, m above surfaceHeight
    std::vector<std::vector<WaterWave>> waves;
    std::deque<HistorySample> history;
    double lastHistory = -1e9;
    CellState reference;                             // an exposed asphalt cell (global wetness)

    std::unordered_map<int64_t, std::unique_ptr<Chunk>> chunks;
    std::vector<uint16_t> fieldTexture;
    glm::vec2 fieldOrigin{0.0f};
    uint64_t fieldVersion = 0;
    double nextFieldBuild = 0.0;
    uint64_t vegetationVersion = 0;
    std::vector<VegetationInstance> vegetationCache;
    glm::vec3 vegetationCenter{1e9f};
    std::vector<TreeBody> treesAdded;
    std::vector<uint64_t> treesRemoved;
    std::vector<std::pair<glm::vec3, glm::vec3>> treeBoxes; // ignore their static-change events
    EnvironmentStats stats;

    float Rand() { rng = Hash(rng + 0x632BE5ABu); return static_cast<float>(rng & 0xFFFFFF) / 16777216.0f; }
    float Cell() const { return config.cellSize; }
    float ChunkSize() const { return config.cellSize * kChunkCells; }
    const SurfaceMaterial& Mat(SurfaceId id) const { return id < materials.size() ? materials[id] : materials[defaultMaterial]; }

    void RebuildTables() {
        materials = DefaultSurfaceMaterials();
        for (const SurfaceMaterial& m : config.materials) {
            auto it = std::find_if(materials.begin(), materials.end(), [&](const SurfaceMaterial& x) { return x.name == m.name; });
            if (it != materials.end()) *it = m;
            else if (materials.size() < 250) materials.push_back(m);
        }
        defaultMaterial = 0;
        for (size_t i = 0; i < materials.size(); ++i) if (materials[i].name == "water") waterMaterial = static_cast<SurfaceId>(i);
        layers.clear();
        VegetationLayer grass;
        grass.name = "grass"; grass.kind = VegetationKind::Grass; grass.density = 3.0f; grass.automatic = true;
        grass.color = {0.28f, 0.44f, 0.14f}; grass.maxDistance = 70.0f; grass.minScale = 0.7f; grass.maxScale = 1.3f;
        VegetationLayer bush;
        bush.name = "bush"; bush.kind = VegetationKind::Bush; bush.density = 3.0f; bush.color = {0.20f, 0.36f, 0.12f};
        bush.maxDistance = 220.0f; bush.minScale = 0.7f; bush.maxScale = 1.4f; bush.seed = 2;
        VegetationLayer tree;
        tree.name = "tree"; tree.kind = VegetationKind::Tree; tree.density = 1.2f; tree.color = {0.18f, 0.34f, 0.12f};
        tree.maxDistance = 600.0f; tree.minScale = 0.8f; tree.maxScale = 1.3f; tree.collision = true; tree.seed = 3;
        layers = {grass, bush, tree};
        for (const VegetationLayer& l : config.vegetationLayers) {
            auto it = std::find_if(layers.begin(), layers.end(), [&](const VegetationLayer& x) { return x.name == l.name; });
            if (it != layers.end()) *it = l;
            else layers.push_back(l);
        }
        if (!config.autoGrass) for (auto& l : layers) if (l.kind == VegetationKind::Grass) l.automatic = false;
        quality = QualityPreset(config.quality);
        waterRise.resize(config.water.size(), 0.0f);
        waves.resize(config.water.size());
    }

    WeatherState BaseWeather() const {
        const float t = static_cast<float>(std::clamp((state.gameSeconds - transitionStart) / std::max(transitionDuration, 1e-3), 0.0, 1.0));
        return LerpWeather(from, to, t * t * (3.0f - 2.0f * t));
    }

    WeatherState WeatherAt(const WeatherState& base, const glm::vec3& p) const {
        WeatherState w = base;
        for (const WeatherVolume& v : config.weatherVolumes) {
            const glm::vec3 inside = glm::min(p - v.min, v.max - p);
            const float depth = std::min(inside.x, inside.z); // vertical extent ignored: weather columns
            if (depth <= 0.0f) continue;
            w = LerpWeather(w, v.weather, v.blend > 0.0f ? std::clamp(depth / v.blend, 0.0f, 1.0f) : 1.0f);
        }
        return w;
    }

    float AirTemperature(const WeatherState& w, double hours) const {
        const float cloudDamp = 1.0f - 0.6f * w.cloudCover;
        const float diurnal = 0.5f * config.climate.diurnalRange * cloudDamp * std::cos(2.0f * kPi * static_cast<float>(hours - 15.0) / 24.0f);
        const float rainCool = 2.0f * std::min(w.precipitation / 5.0f, 1.0f);
        return config.climate.meanTemperature + diurnal + w.temperatureOffset - rainCool - 0.0065f * std::max(config.climate.altitude - 50.0f, 0.0f);
    }

    float SunIrradiance(float elevationDeg, float cloudCover) const {
        if (elevationDeg <= 0.0f) return 0.0f;
        const glm::vec3 t = SunTransmittance(elevationDeg, config.haze);
        const float avg = (t.r + t.g + t.b) / 3.0f;
        return 1361.0f * avg * std::sin(glm::radians(elevationDeg)) * (1.0f - 0.75f * std::pow(cloudCover, 3.4f)) * config.sunIntensity;
    }

    Forcing ForcingFor(const WeatherState& w) const {
        Forcing f;
        f.precip = w.precipitation;
        f.airTemp = AirTemperature(w, state.timeOfDay);
        f.snowFraction = std::clamp((1.5f - f.airTemp) / 2.0f, 0.0f, 1.0f);
        f.humidity = std::clamp(w.humidity + (w.precipitation > 0.1f ? 0.05f : 0.0f), 0.0f, 1.0f);
        f.wind = w.windSpeed;
        f.sun = SunIrradiance(state.sunElevation, w.cloudCover);
        return f;
    }

    // ---- Surface field --------------------------------------------------------------------------
    void SampleChunk(Chunk& c) {
        const float cell = Cell();
        const glm::vec2 origin(static_cast<float>(c.cx) * ChunkSize(), static_cast<float>(c.cz) * ChunkSize());
        const float top = std::max(focus.y, 0.0f) + 400.0f;
        for (int z = 0; z < kChunkCells; ++z)
            for (int x = 0; x < kChunkCells; ++x) {
                const int i = z * kChunkCells + x;
                const glm::vec2 p = origin + (glm::vec2(x, z) + 0.5f) * cell;
                CellTop t;
                glm::vec3 from(p.x, top, p.y);
                for (int hop = 0; hop < 4; ++hop) { // skip tree trunks
                    RaycastHit hit;
                    if (!physics->Raycast(from, glm::vec3(0, -1, 0), 1200.0f, hit)) break;
                    if (hit.userData & kVegetationTag) { from = hit.point - glm::vec3(0, 0.05f, 0); continue; }
                    t.height = hit.point.y;
                    t.valid = 1;
                    t.material = lookup ? lookup(hit.userData) : kNoSurface;
                    if (t.material == kNoSurface || t.material >= materials.size()) t.material = defaultMaterial;
                    break;
                }
                for (size_t b = 0; b < config.water.size(); ++b) {
                    const WaterBodyDesc& w = config.water[b];
                    if (p.x >= w.min.x && p.x <= w.max.x && p.y >= w.min.y && p.y <= w.max.y && t.height < w.surfaceHeight + w.maxRise) {
                        t.water = 1;
                        t.material = waterMaterial;
                    }
                }
                c.top[i] = t;
                c.potential[i] = std::clamp((ValueNoise(p.x / 5.0f, p.y / 5.0f, 911u) - 0.42f) / 0.58f, 0.0f, 1.0f);
            }
        c.sampled = true;
        c.needsSample = false;
        GenerateVegetation(c);
    }

    // A trunk added and removed again before the engine took the changes cancels out; otherwise the
    // engine (which applies removals before additions) would keep an orphaned body.
    void QueueRemoval(uint64_t key) {
        auto it = std::find_if(treesAdded.begin(), treesAdded.end(), [key](const TreeBody& t) { return t.key == key; });
        if (it != treesAdded.end()) treesAdded.erase(it);
        else treesRemoved.push_back(key);
    }

    void GenerateVegetation(Chunk& c) {
        // Remove the previous trunks.
        if (c.treesLive) for (const TreeBody& t : c.trees) QueueRemoval(t.key);
        c.vegetation.clear();
        c.trees.clear();
        c.treesLive = false;
        const float cell = Cell();
        const glm::vec2 origin(static_cast<float>(c.cx) * ChunkSize(), static_cast<float>(c.cz) * ChunkSize());
        auto scatter = [&](uint16_t layerIndex, float perCell, bool anySurface) {
            const VegetationLayer& L = layers[layerIndex];
            for (int i = 0; i < kCellsPerChunk; ++i) {
                const CellTop& t = c.top[i];
                if (!t.valid || t.water || (!anySurface && !Mat(t.material).vegetation)) continue;
                const int gx = c.cx * kChunkCells + i % kChunkCells, gz = c.cz * kChunkCells + i / kChunkCells;
                const float expected = perCell;
                int n = static_cast<int>(expected);
                if (Hash01(gx, gz, L.seed * 977u + 1u) < expected - static_cast<float>(n)) ++n;
                for (int k = 0; k < n && k < 64; ++k) {
                    const uint32_t s = L.seed * 7919u + static_cast<uint32_t>(k) * 104729u;
                    VegetationInstance v;
                    const glm::vec2 p = origin + glm::vec2(i % kChunkCells + Hash01(gx, gz, s + 11u), i / kChunkCells + Hash01(gx, gz, s + 23u)) * cell;
                    v.position = glm::vec3(p.x, t.height, p.y);
                    v.scale = L.minScale + (L.maxScale - L.minScale) * Hash01(gx, gz, s + 37u);
                    v.rotation = Hash01(gx, gz, s + 41u) * 2.0f * kPi;
                    v.tint = Hash01(gx, gz, s + 53u) * 2.0f - 1.0f;
                    v.layer = layerIndex;
                    c.vegetation.push_back(v);
                    if (L.kind == VegetationKind::Tree && L.collision) {
                        const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(ChunkKey(c.cx, c.cz) * 2654435761ull)) << 20) ^ (c.vegetation.size() & 0xFFFFF);
                        c.trees.push_back({key, v.position, 0.22f * v.scale, 4.5f * v.scale});
                    }
                }
            }
        };
        const float cellArea = cell * cell;
        for (uint16_t li = 0; li < layers.size(); ++li) {
            const VegetationLayer& L = layers[li];
            if (!L.automatic) continue;
            const float d = L.kind == VegetationKind::Grass ? L.density * quality.grassDensityScale : L.density / 100.0f;
            scatter(li, d * cellArea, false);
        }
        for (const VegetationArea& a : config.vegetationAreas) {
            const glm::vec2 cmin = origin, cmax = origin + glm::vec2(ChunkSize());
            if (a.max.x < cmin.x || a.min.x > cmax.x || a.max.y < cmin.y || a.min.y > cmax.y) continue;
            auto it = std::find_if(layers.begin(), layers.end(), [&](const VegetationLayer& l) { return l.name == a.layer; });
            if (it == layers.end()) continue;
            const uint16_t li = static_cast<uint16_t>(it - layers.begin());
            const float d = (it->kind == VegetationKind::Grass ? it->density * quality.grassDensityScale : it->density / 100.0f) * a.densityScale;
            const size_t before = c.vegetation.size();
            scatter(li, d * cellArea, a.anySurface);
            // Keep only what falls inside the area.
            auto inside = [&](const VegetationInstance& v) { return v.position.x >= a.min.x && v.position.x <= a.max.x && v.position.z >= a.min.y && v.position.z <= a.max.y; };
            c.vegetation.erase(std::remove_if(c.vegetation.begin() + static_cast<std::ptrdiff_t>(before), c.vegetation.end(), [&](const VegetationInstance& v) { return !inside(v); }), c.vegetation.end());
            c.trees.erase(std::remove_if(c.trees.begin(), c.trees.end(), [&](const TreeBody& t) {
                return t.position.x < a.min.x - 0.01f || t.position.x > a.max.x + 0.01f || t.position.z < a.min.y - 0.01f || t.position.z > a.max.y + 0.01f;
            }), c.trees.end());
        }
        ++vegetationVersion;
    }

    void SetTreesLive(Chunk& c, bool live) {
        if (c.treesLive == live) return;
        for (const TreeBody& t : c.trees) {
            if (live) treesAdded.push_back(t);
            else QueueRemoval(t.key);
        }
        c.treesLive = live;
    }

    void StepChunk(Chunk& c, double now) {
        double dt = now - c.lastUpdate;
        if (dt <= 0.0) return;
        auto run = [&](const Forcing& f, double seconds) {
            while (seconds > 1e-6) {
                const float step = static_cast<float>(std::min(seconds, 60.0));
                for (int i = 0; i < kCellsPerChunk; ++i) {
                    const CellTop& t = c.top[i];
                    if (!t.valid || t.water) continue;
                    StepCell(c.cell[i], Mat(t.material), f, step, c.potential[i]);
                }
                seconds -= step;
            }
        };
        if (dt > 900.0 && !history.empty()) {
            // Catch up from the recorded weather (dormant chunk coming back into range).
            double t = c.lastUpdate;
            for (const HistorySample& h : history) {
                const double end = std::min(h.t + kHistoryStep, now);
                if (end <= t) continue;
                run(h.f, end - t);
                t = end;
            }
            if (t < now) run(c.forcing, now - t);
        } else {
            run(c.forcing, dt);
        }
        c.lastUpdate = now;
    }

    bool Neutral(const Chunk& c) const {
        for (const CellState& s : c.cell) if (s.water > 0.01f || s.snow > 0.01f) return false;
        return true;
    }

    void UpdateField(float realDt) {
        const auto t0 = std::chrono::steady_clock::now();
        const float cs = ChunkSize();
        // Static geometry changes: resample the chunks they touch.
        if (physics && staticConsumer >= 0) {
            for (const StaticChange& ch : physics->TakeStaticChanges(staticConsumer)) {
                bool tree = false;
                for (const auto& [mn, mx] : treeBoxes)
                    if (glm::all(glm::lessThan(glm::abs(mn - ch.min), glm::vec3(0.05f))) && glm::all(glm::lessThan(glm::abs(mx - ch.max), glm::vec3(0.05f)))) { tree = true; break; }
                if (tree) continue;
                const int x0 = static_cast<int>(std::floor(ch.min.x / cs)), x1 = static_cast<int>(std::floor(ch.max.x / cs));
                const int z0 = static_cast<int>(std::floor(ch.min.z / cs)), z1 = static_cast<int>(std::floor(ch.max.z / cs));
                if ((x1 - x0) * (z1 - z0) > 4096) { for (auto& [k, c] : chunks) c->needsSample = true; continue; }
                for (int z = z0; z <= z1; ++z)
                    for (int x = x0; x <= x1; ++x)
                        if (auto it = chunks.find(ChunkKey(x, z)); it != chunks.end()) it->second->needsSample = true;
            }
            treeBoxes.clear();
        }
        // Activate chunks in range, retire the rest.
        const int r = static_cast<int>(std::ceil(quality.fieldRadius / cs));
        const int fx = static_cast<int>(std::floor(focus.x / cs)), fz = static_cast<int>(std::floor(focus.z / cs));
        for (int z = fz - r; z <= fz + r; ++z)
            for (int x = fx - r; x <= fx + r; ++x) {
                const glm::vec2 center((x + 0.5f) * cs, (z + 0.5f) * cs);
                const float d = glm::distance(center, glm::vec2(focus.x, focus.z));
                if (d > quality.fieldRadius + cs * 0.7f) continue;
                auto& slot = chunks[ChunkKey(x, z)];
                if (!slot) {
                    slot = std::make_unique<Chunk>();
                    slot->cx = x;
                    slot->cz = z;
                    slot->lastUpdate = state.gameSeconds;
                    for (CellState& s : slot->cell) { s = reference; s.temp = reference.temp; s.water = std::min(reference.water, 0.6f); }
                }
                Chunk& c = *slot;
                if (!c.active) { c.active = true; ++stats.catchUps; }
                c.distance = d;
                c.lastActive = state.gameSeconds;
            }
        size_t active = 0, dormant = 0, pending = 0;
        std::vector<Chunk*> toSample;
        for (auto it = chunks.begin(); it != chunks.end();) {
            Chunk& c = *it->second;
            const glm::vec2 center((c.cx + 0.5f) * cs, (c.cz + 0.5f) * cs);
            c.distance = glm::distance(center, glm::vec2(focus.x, focus.z));
            if (c.active && c.distance > quality.fieldRadius + cs * 1.5f) { c.active = false; SetTreesLive(c, false); }
            if (!c.active && state.gameSeconds - c.lastActive > 2.0 * 86400.0 && Neutral(c)) { // forget dry, far chunks
                SetTreesLive(c, false);
                it = chunks.erase(it);
                ++stats.evictions;
                continue;
            }
            if (c.active) { ++active; if (c.needsSample) { toSample.push_back(&c); ++pending; } }
            else ++dormant;
            ++it;
        }
        // Sample the nearest chunks first, a few per frame.
        std::sort(toSample.begin(), toSample.end(), [](const Chunk* a, const Chunk* b) { return a->distance < b->distance; });
        const auto s0 = std::chrono::steady_clock::now();
        const size_t budget = haveFocus ? 3 : toSample.size();
        for (size_t i = 0; i < toSample.size() && i < budget; ++i) { SampleChunk(*toSample[i]); --pending; }
        stats.sampleMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
        for (auto& [k, c] : chunks) if (c->active && c->sampled && c->distance < quality.treeDistance) SetTreesLive(*c, true);

        // Due chunks: near ones often, far ones rarely (simulation LOD), in parallel.
        std::vector<Chunk*> due;
        const WeatherState base = BaseWeather();
        for (auto& [k, c] : chunks) {
            if (!c->active || !c->sampled || realTime < c->nextUpdate) continue;
            const glm::vec3 center((c->cx + 0.5f) * cs, focus.y, (c->cz + 0.5f) * cs);
            c->forcing = ForcingFor(WeatherAt(base, center));
            c->nextUpdate = realTime + (c->distance < quality.nearRadius ? quality.nearInterval : quality.farInterval);
            due.push_back(c.get());
        }
        const double now = state.gameSeconds;
        auto work = [&](size_t b, size_t e) { for (size_t i = b; i < e; ++i) StepChunk(*due[i], now); };
        if (jobs) jobs->ParallelFor(due.size(), 4, work);
        else work(0, due.size());
        stats.cellsUpdated = due.size() * kCellsPerChunk;
        stats.chunks = chunks.size();
        stats.activeChunks = active;
        stats.dormantChunks = dormant;
        stats.pendingSamples = pending;
        (void)realDt;

        if (realTime >= nextFieldBuild) { BuildFieldTexture(); nextFieldBuild = realTime + 0.1; }
        stats.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    const Chunk* ChunkAt(float x, float z, int& index) const {
        const float cs = ChunkSize();
        const int cx = static_cast<int>(std::floor(x / cs)), cz = static_cast<int>(std::floor(z / cs));
        auto it = chunks.find(ChunkKey(cx, cz));
        if (it == chunks.end() || !it->second->sampled) return nullptr;
        const int ix = std::clamp(static_cast<int>(std::floor((x - cx * cs) / Cell())), 0, kChunkCells - 1);
        const int iz = std::clamp(static_cast<int>(std::floor((z - cz * cs) / Cell())), 0, kChunkCells - 1);
        index = iz * kChunkCells + ix;
        return it->second.get();
    }

    void BuildFieldTexture() {
        const float cell = Cell();
        const int N = kFieldTexture;
        fieldTexture.assign(static_cast<size_t>(N) * N * 4, 0);
        fieldOrigin = glm::vec2(std::floor(focus.x / cell) * cell, std::floor(focus.z / cell) * cell) - glm::vec2(N * 0.5f * cell);
        const uint16_t globalWet = glm::packHalf1x16(std::min(reference.water / 0.5f, 1.0f));
        const uint16_t globalSnow = glm::packHalf1x16(reference.snow);
        const uint16_t noTop = glm::packHalf1x16(-60000.0f);
        double wsum = 0, psum = 0, ssum = 0;
        int count = 0;
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                uint16_t* px = &fieldTexture[(static_cast<size_t>(z) * N + x) * 4];
                const float wx = fieldOrigin.x + (x + 0.5f) * cell, wz = fieldOrigin.y + (z + 0.5f) * cell;
                int i = 0;
                const Chunk* c = ChunkAt(wx, wz, i);
                if (!c || !c->top[i].valid) { px[0] = globalWet; px[1] = 0; px[2] = globalSnow; px[3] = noTop; continue; }
                const SurfaceMaterial& m = Mat(c->top[i].material);
                const CellState& s = c->cell[i];
                const float wet = c->top[i].water ? 1.0f : std::min(s.water / std::max(m.filmCapacity, 0.05f), 1.0f);
                const float puddle = c->top[i].water ? 0.0f : std::max(s.water - m.filmCapacity, 0.0f);
                px[0] = glm::packHalf1x16(wet);
                px[1] = glm::packHalf1x16(puddle);
                px[2] = glm::packHalf1x16(s.snow);
                px[3] = glm::packHalf1x16(c->top[i].height);
                if (std::abs(wx - focus.x) < 30.0f && std::abs(wz - focus.z) < 30.0f && !c->top[i].water) {
                    wsum += wet; psum += puddle; ssum += s.snow; ++count;
                }
            }
        if (count) {
            state.averageWetness = static_cast<float>(wsum / count);
            state.averagePuddle = static_cast<float>(psum / count);
            state.averageSnow = static_cast<float>(ssum / count);
        }
        ++fieldVersion;
    }
};

// ============================================================================ Lifetime
EnvironmentSystem::EnvironmentSystem() : m(std::make_unique<Impl>()) {}
EnvironmentSystem::~EnvironmentSystem() { Shutdown(); }

bool EnvironmentSystem::Init(PhysicsWorld* physics, const EnvironmentConfig& config, int workerThreads) {
    m->physics = physics;
    m->config = config;
    m->RebuildTables();
    if (physics) m->staticConsumer = physics->AddStaticChangeConsumer();
    if (workerThreads < 0) workerThreads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 4); // physics owns most cores
    if (workerThreads != 0) m->jobs = std::make_unique<JobSystem>(workerThreads);
    m->state = EnvironmentState{};
    m->state.timeOfDay = config.clock.timeOfDay;
    m->state.dayOfYear = config.climate.dayOfYear;
    m->from = m->to = WeatherPreset(config.weather);
    m->state.currentWeather = m->state.targetWeather = config.weather;
    m->transitionStart = 0.0;
    m->transitionDuration = 1.0;
    m->nextAutoWeather = config.autoWeatherMinutes * 60.0;
    m->reference.temp = m->AirTemperature(m->from, config.clock.timeOfDay);
    m->ready = true;
    Update(0.0f, glm::vec3(0.0f));
    Log::Info("Environment: {:.1f} h, day {}, {} weather, {} quality, {} m field cells, {} workers", config.clock.timeOfDay, config.climate.dayOfYear,
              WeatherName(config.weather), QualityName(config.quality), config.cellSize, m->jobs ? m->jobs->Workers() : 0);
    return true;
}

void EnvironmentSystem::Shutdown() {
    if (!m->ready) return;
    m->jobs.reset();
    m->chunks.clear();
    m->ready = false;
}

bool EnvironmentSystem::Ready() const { return m->ready; }
void EnvironmentSystem::SetSurfaceLookup(SurfaceLookup lookup) { m->lookup = std::move(lookup); }

// ============================================================================ Update
void EnvironmentSystem::Update(float realDt, const glm::vec3& focus) {
    if (!m->ready) return;
    Impl& s = *m;
    EnvironmentState& st = s.state;
    s.realTime += realDt;
    s.focus = focus;
    const double gameDt = s.config.clock.paused ? 0.0 : static_cast<double>(realDt) * s.config.clock.timeScale;
    st.gameSeconds += gameDt;
    st.timeOfDay += gameDt / 3600.0;
    while (st.timeOfDay >= 24.0) { st.timeOfDay -= 24.0; st.dayOfYear = st.dayOfYear % 365 + 1; }
    s.config.clock.timeOfDay = st.timeOfDay;
    s.config.climate.dayOfYear = st.dayOfYear;

    // Weather.
    if (s.config.autoWeather && st.gameSeconds >= s.nextAutoWeather) {
        static const WeatherType next[] = {WeatherType::Clear, WeatherType::PartlyCloudy, WeatherType::Overcast, WeatherType::Rain,
                                           WeatherType::PartlyCloudy, WeatherType::HeavyRain, WeatherType::Thunderstorm, WeatherType::Fog};
        WeatherType pick = next[static_cast<size_t>(s.Rand() * 8.0f) % 8];
        if (pick == st.targetWeather) pick = WeatherType::Clear;
        SetWeather(pick);
        s.nextAutoWeather = st.gameSeconds + s.config.autoWeatherMinutes * 60.0 * (0.6 + 0.8 * s.Rand());
    }
    const WeatherState base = s.BaseWeather();
    st.transition = static_cast<float>(std::clamp((st.gameSeconds - s.transitionStart) / std::max(s.transitionDuration, 1e-3), 0.0, 1.0));
    if (st.transition >= 1.0f) st.currentWeather = st.targetWeather;
    st.weather = s.WeatherAt(base, focus);
    const WeatherState& w = st.weather;

    // Sky.
    st.sunDirection = SunDirection(st.timeOfDay, st.dayOfYear, s.config.climate.latitude);
    st.sunElevation = glm::degrees(std::asin(std::clamp(st.sunDirection.y, -1.0f, 1.0f)));
    const double days = static_cast<double>(st.dayOfYear) + st.timeOfDay / 24.0;
    st.moonPhase = static_cast<float>(std::fmod(days / 29.530588 + 0.35, 1.0)); // arbitrary epoch
    st.moonIllumination = 0.5f * (1.0f - std::cos(2.0f * kPi * st.moonPhase));
    // The moon trails the sun by its phase (full moon rises at sunset), slightly offset in declination.
    st.moonDirection = SunDirection(std::fmod(st.timeOfDay - st.moonPhase * 24.0 + 48.0, 24.0), (st.dayOfYear + 182) % 365 + 1, s.config.climate.latitude);
    st.starVisibility = Smoothstep(-4.0f, -14.0f, st.sunElevation) * (1.0f - w.cloudCover);
    st.sunColor = SunTransmittance(st.sunElevation, s.config.haze * (1.0f + w.fog * 0.2f));

    // Atmosphere.
    st.airTemperature = s.AirTemperature(w, st.timeOfDay);
    st.humidity = std::clamp(w.humidity, 0.0f, 1.0f);
    const float dir = glm::radians(w.windDirectionDeg);
    const glm::vec3 towards = -glm::vec3(std::sin(dir), 0.0f, std::cos(dir));
    const float rt = static_cast<float>(s.realTime);
    const float gust = 1.0f + w.gustiness * (0.6f * std::sin(rt * 0.73f) * std::sin(rt * 0.31f + 1.3f) + 0.4f * std::sin(rt * 1.9f + 0.4f));
    st.wind = towards * std::max(w.windSpeed * gust, 0.0f);
    const float snowFrac = std::clamp((1.5f - st.airTemperature) / 2.0f, 0.0f, 1.0f);
    const float extinction = 0.02f + w.fog + w.precipitation * (0.04f + 0.25f * snowFrac) + 0.03f * s.config.haze;
    st.visibility = std::clamp(3912.0f / extinction, 30.0f, 60000.0f);
    st.rain = std::clamp(w.precipitation * (1.0f - snowFrac) / 20.0f, 0.0f, 1.0f);
    if (w.precipitation > 0.05f) st.rain = std::max(st.rain, 0.12f * (1.0f - snowFrac));
    st.snow = std::clamp(w.precipitation * snowFrac / 4.0f, 0.0f, 1.0f);
    st.sunIrradiance = s.SunIrradiance(st.sunElevation, w.cloudCover);

    // Lightning (Poisson process in game time, flash decays in real time).
    if (w.lightningRate > 0.001f && gameDt > 0.0) {
        // Poisson process with a rate that may change every frame: strikes in this step ~ Poisson(rate x dt).
        const double expected = static_cast<double>(w.lightningRate) * gameDt / 60.0;
        int count = 0;
        for (double l = std::exp(-std::min(expected, 30.0)), p = s.Rand(); p > l && count < 8; p *= s.Rand()) ++count;
        for (int i = 0; i < count; ++i) {
            const float angle = s.Rand() * 2.0f * kPi, dist = 250.0f + 2800.0f * s.Rand() * s.Rand();
            TriggerLightning(focus + glm::vec3(std::cos(angle) * dist, 0.0f, std::sin(angle) * dist));
        }
    }
    st.lightningFlash *= std::exp(-realDt * 7.0f);

    // Weather history (catch-up of dormant chunks).
    const Forcing global = s.ForcingFor(w);
    if (st.gameSeconds - s.lastHistory >= kHistoryStep) {
        s.history.push_back({st.gameSeconds, global});
        s.lastHistory = st.gameSeconds;
        while (!s.history.empty() && st.gameSeconds - s.history.front().t > kHistoryLength) s.history.pop_front();
    }
    // Reference cell (wetness outside the field).
    for (double left = gameDt; left > 1e-6;) {
        const float step = static_cast<float>(std::min(left, 60.0));
        StepCell(s.reference, s.materials[1 < s.materials.size() ? 1 : 0], global, step, 0.5f);
        left -= step;
    }

    // Water bodies: rain raises them, evaporation lowers them; waves follow the wind.
    s.waterRise.resize(s.config.water.size(), 0.0f);
    s.waves.resize(s.config.water.size());
    for (size_t i = 0; i < s.config.water.size(); ++i) {
        const WaterBodyDesc& b = s.config.water[i];
        const float rain = global.precip * (1.0f - global.snowFraction) / 3600.0f / 1000.0f; // m/s
        const float deficit = std::max(0.0f, SaturationVaporPressure(global.airTemp) * (1.0f - global.humidity));
        const float evap = (0.25f * deficit * (1.0f + 0.5f * global.wind) / 3600.0f + global.sun * 0.5f / 2.45e6f) / 1000.0f * b.evaporationScale * 4.0f;
        s.waterRise[i] = std::clamp(s.waterRise[i] + static_cast<float>((rain * b.catchment - evap) * gameDt), 0.0f, b.maxRise);
        const glm::vec2 wind2(st.wind.x, st.wind.z);
        s.waves[i] = WindWaves(wind2 + b.flow * 2.0f, b.waveScale, b.type);
    }

    if (s.physics) {
        s.UpdateField(realDt);
        s.haveFocus = true;
    } else if (s.realTime >= s.nextFieldBuild) {
        s.BuildFieldTexture();
        s.nextFieldBuild = s.realTime + 0.1;
    }
    s.stats.historyEntries = s.history.size();
}

void EnvironmentSystem::AdvanceGameTime(double gameSeconds, const glm::vec3& focus) {
    if (!m->ready || gameSeconds <= 0.0) return;
    const float scale = m->config.clock.timeScale;
    const bool paused = m->config.clock.paused;
    m->config.clock.paused = false;
    m->config.clock.timeScale = 1.0f;
    // One-minute steps keep the weather / sun history detailed; every chunk is due each step.
    for (double left = gameSeconds; left > 1e-6;) {
        const double step = std::min(left, 60.0);
        for (auto& [k, c] : m->chunks) c->nextUpdate = 0.0;
        m->nextFieldBuild = 0.0;
        Update(static_cast<float>(step), focus);
        m->realTime -= step; // game time jump, not real time
        left -= step;
    }
    m->config.clock.timeScale = scale;
    m->config.clock.paused = paused;
}

// ============================================================================ Controls
void EnvironmentSystem::SetTimeOfDay(double hours) {
    m->state.timeOfDay = std::fmod(std::fmod(hours, 24.0) + 24.0, 24.0);
    m->config.clock.timeOfDay = m->state.timeOfDay;
}
void EnvironmentSystem::SetTimeScale(float s) { m->config.clock.timeScale = std::max(s, 0.0f); }
void EnvironmentSystem::SetDayOfYear(int d) { m->state.dayOfYear = m->config.climate.dayOfYear = std::clamp(d, 1, 365); }
void EnvironmentSystem::SetPaused(bool p) { m->config.clock.paused = p; }

void EnvironmentSystem::SetWeather(WeatherType type, float seconds) {
    SetWeatherState(WeatherPreset(type), seconds < 0.0f ? m->config.transitionMinutes * 60.0f : seconds);
    m->state.targetWeather = type;
    m->config.weather = type;
    if (seconds == 0.0f) m->state.currentWeather = type;
}

void EnvironmentSystem::SetWeatherState(const WeatherState& w, float seconds) {
    m->from = m->BaseWeather();
    m->to = w;
    m->transitionStart = m->state.gameSeconds;
    m->transitionDuration = std::max(static_cast<double>(seconds), 1e-3);
    if (seconds <= 0.0f) m->from = w;
}

void EnvironmentSystem::SetAutoWeather(bool enabled) {
    m->config.autoWeather = enabled;
    m->nextAutoWeather = m->state.gameSeconds + m->config.autoWeatherMinutes * 60.0;
}

void EnvironmentSystem::TriggerLightning(const glm::vec3& p) {
    LightningStrike strike;
    strike.position = p;
    strike.distance = glm::distance(glm::vec2(p.x, p.z), glm::vec2(m->focus.x, m->focus.z));
    strike.gameTime = m->state.gameSeconds;
    strike.intensity = 0.6f + 0.4f * m->Rand();
    m->strikes.push_back(strike);
    if (m->strikes.size() > 64) m->strikes.erase(m->strikes.begin());
    m->state.lightningFlash = std::max(m->state.lightningFlash, strike.intensity * std::clamp(1.4f - strike.distance / 3000.0f, 0.3f, 1.0f));
    m->state.lastStrike = p;
    ++m->state.strikes;
}

std::vector<LightningStrike> EnvironmentSystem::TakeStrikes() { return std::exchange(m->strikes, {}); }

int EnvironmentSystem::AddWeatherVolume(const WeatherVolume& v) { m->config.weatherVolumes.push_back(v); return static_cast<int>(m->config.weatherVolumes.size() - 1); }
int EnvironmentSystem::AddFogVolume(const FogVolume& v) { m->config.fogVolumes.push_back(v); return static_cast<int>(m->config.fogVolumes.size() - 1); }
int EnvironmentSystem::AddWater(const WaterBodyDesc& w) {
    m->config.water.push_back(w);
    m->waterRise.push_back(0.0f);
    m->waves.emplace_back();
    for (auto& [k, c] : m->chunks) c->needsSample = true;
    return static_cast<int>(m->config.water.size() - 1);
}
void EnvironmentSystem::RemoveWater(int i) {
    if (i < 0 || i >= static_cast<int>(m->config.water.size())) return;
    m->config.water.erase(m->config.water.begin() + i);
    m->waterRise.erase(m->waterRise.begin() + i);
    m->waves.erase(m->waves.begin() + i);
    for (auto& [k, c] : m->chunks) c->needsSample = true;
}
void EnvironmentSystem::AddVegetationArea(const VegetationArea& a) {
    m->config.vegetationAreas.push_back(a);
    const float cs = m->ChunkSize();
    for (auto& [k, c] : m->chunks) {
        const glm::vec2 mn(c->cx * cs, c->cz * cs), mx = mn + glm::vec2(cs);
        if (c->sampled && !(a.max.x < mn.x || a.min.x > mx.x || a.max.y < mn.y || a.min.y > mx.y)) {
            const bool live = c->treesLive;
            m->GenerateVegetation(*c);
            if (live) m->SetTreesLive(*c, true);
        }
    }
}
void EnvironmentSystem::RemoveVegetationAreasIn(const glm::vec2& mn, const glm::vec2& mx) {
    auto& areas = m->config.vegetationAreas;
    areas.erase(std::remove_if(areas.begin(), areas.end(), [&](const VegetationArea& a) {
        return a.min.x >= mn.x && a.max.x <= mx.x && a.min.y >= mn.y && a.max.y <= mx.y;
    }), areas.end());
    ConfigChanged();
}

EnvironmentConfig& EnvironmentSystem::Config() { return m->config; }
const EnvironmentConfig& EnvironmentSystem::Config() const { return m->config; }

void EnvironmentSystem::ConfigChanged() {
    const float oldCell = m->config.cellSize;
    m->RebuildTables();
    for (auto& [k, c] : m->chunks) {
        if (c->sampled) {
            const bool live = c->treesLive;
            m->GenerateVegetation(*c);
            if (live) m->SetTreesLive(*c, true);
        }
        c->needsSample = true;
    }
    (void)oldCell;
}

void EnvironmentSystem::ApplyConfig(const EnvironmentConfig& config) {
    const bool cellChanged = config.cellSize != m->config.cellSize;
    m->config = config;
    if (cellChanged) {
        for (auto& [k, c] : m->chunks) m->SetTreesLive(*c, false);
        m->chunks.clear();
    }
    m->state.timeOfDay = config.clock.timeOfDay;
    m->state.dayOfYear = config.climate.dayOfYear;
    SetWeather(config.weather, 0.0f);
    m->nextAutoWeather = m->state.gameSeconds + config.autoWeatherMinutes * 60.0;
    ConfigChanged();
}

void EnvironmentSystem::SetQuality(EnvironmentQuality q) {
    m->config.quality = q;
    m->quality = QualityPreset(q);
    for (auto& [k, c] : m->chunks) if (c->sampled) { const bool live = c->treesLive; m->GenerateVegetation(*c); if (live) m->SetTreesLive(*c, true); }
}
const QualitySettings& EnvironmentSystem::Quality() const { return m->quality; }

// ============================================================================ Materials
SurfaceId EnvironmentSystem::FindMaterial(const std::string& name) const {
    for (size_t i = 0; i < m->materials.size(); ++i) if (m->materials[i].name == name) return static_cast<SurfaceId>(i);
    return kNoSurface;
}
const SurfaceMaterial& EnvironmentSystem::Material(SurfaceId id) const { return m->Mat(id); }
const std::vector<SurfaceMaterial>& EnvironmentSystem::Materials() const { return m->materials; }

float EnvironmentSystem::Friction(SurfaceId id, float wetness, float puddle, float snow, float temperature) const {
    const SurfaceMaterial& mat = m->Mat(id);
    float f = mat.frictionDry + (mat.frictionWet - mat.frictionDry) * std::clamp(wetness, 0.0f, 1.0f);
    if (puddle > 2.0f) f = std::min(f, mat.frictionWet * (1.0f - 0.25f * std::clamp((puddle - 2.0f) / 6.0f, 0.0f, 1.0f))); // aquaplaning
    if (snow > 0.5f) f += (mat.frictionSnow - f) * std::clamp(snow / 8.0f, 0.0f, 1.0f);
    if (temperature < 0.0f && wetness > 0.3f) f = std::min(f, mat.frictionIce + (f - mat.frictionIce) * std::clamp(1.0f - wetness, 0.0f, 1.0f));
    return std::max(f, 0.02f);
}

// ============================================================================ Queries
const EnvironmentState& EnvironmentSystem::State() const { return m->state; }
float EnvironmentSystem::GameTime() const { return static_cast<float>(std::fmod(m->state.gameSeconds, 86400.0 * 10.0)); }
float EnvironmentSystem::WaveTime() const { return static_cast<float>(std::fmod(m->realTime, 86400.0)); }

SurfaceSample EnvironmentSystem::SampleSurface(const glm::vec3& p) const {
    SurfaceSample out;
    int i = 0;
    const Chunk* c = m->ChunkAt(p.x, p.z, i);
    if (!c || !c->top[i].valid) {
        out.wetness = std::min(m->reference.water / 0.5f, 1.0f);
        out.snow = m->reference.snow;
        out.water = m->reference.water;
        out.temperature = m->reference.temp;
        out.material = kNoSurface;
        out.friction = Friction(1, out.wetness, 0.0f, out.snow, out.temperature);
        return out;
    }
    const CellTop& t = c->top[i];
    const CellState& s = c->cell[i];
    const SurfaceMaterial& mat = m->Mat(t.material);
    out.valid = true;
    out.material = t.material;
    out.topHeight = t.height;
    out.exposed = p.y > t.height - 0.35f;
    out.temperature = s.temp;
    if (out.exposed && !t.water) {
        out.water = s.water;
        out.wetness = std::min(s.water / std::max(mat.filmCapacity, 0.05f), 1.0f);
        out.puddle = std::max(s.water - mat.filmCapacity, 0.0f);
        out.snow = s.snow;
    }
    out.friction = Friction(t.material, out.wetness, out.puddle, out.snow, out.temperature);
    return out;
}

WaterSample EnvironmentSystem::SampleWater(const glm::vec3& p) const {
    WaterSample out;
    for (size_t i = 0; i < m->config.water.size(); ++i) {
        const WaterBodyDesc& b = m->config.water[i];
        if (p.x < b.min.x || p.x > b.max.x || p.z < b.min.y || p.z > b.max.y) continue;
        const float level = b.surfaceHeight + (i < m->waterRise.size() ? m->waterRise[i] : 0.0f);
        glm::vec3 n;
        const float h = level + (i < m->waves.size() ? GerstnerHeight(m->waves[i], {p.x, p.z}, WaveTime(), &n) : 0.0f);
        if (i >= m->waves.size()) n = glm::vec3(0, 1, 0);
        if (p.y < b.bottomHeight - 2.0f) continue;
        out.inside = true;
        out.body = static_cast<int>(i);
        out.surfaceHeight = h;
        out.depth = h - p.y;
        out.normal = n;
        out.flow = b.flow;
        return out;
    }
    return out;
}

WeatherState EnvironmentSystem::WeatherAt(const glm::vec3& p) const { return m->WeatherAt(m->BaseWeather(), p); }

float EnvironmentSystem::FogDensityAt(const glm::vec3& p) const {
    const EnvironmentState& st = m->state;
    float d = (st.weather.fog * 0.001f) * std::exp(-std::max(p.y, 0.0f) * 0.02f);
    for (const FogVolume& v : m->config.fogVolumes) {
        const glm::vec3 inside = glm::min(p - v.min, v.max - p);
        const float depth = std::min({inside.x, inside.y, inside.z});
        if (depth > 0.0f) d += v.density * std::clamp(depth / std::max(v.edgeFade, 0.01f), 0.0f, 1.0f);
    }
    return d;
}

float EnvironmentSystem::WaterLevel(int body) const {
    if (body < 0 || body >= static_cast<int>(m->config.water.size())) return 0.0f;
    return m->config.water[static_cast<size_t>(body)].surfaceHeight + m->waterRise[static_cast<size_t>(body)];
}

const std::vector<WaterWave>& EnvironmentSystem::Waves(int body) const {
    static const std::vector<WaterWave> none;
    return body >= 0 && body < static_cast<int>(m->waves.size()) ? m->waves[static_cast<size_t>(body)] : none;
}

void EnvironmentSystem::CollectVegetation(const glm::vec3& center, float radius, std::vector<VegetationInstance>& out) const {
    const float r2 = radius * radius;
    for (auto& [k, c] : m->chunks) {
        if (!c->sampled) continue;
        const float cs = m->ChunkSize();
        const glm::vec2 mn(c->cx * cs, c->cz * cs);
        const glm::vec2 closest = glm::clamp(glm::vec2(center.x, center.z), mn, mn + glm::vec2(cs));
        if (glm::dot(closest - glm::vec2(center.x, center.z), closest - glm::vec2(center.x, center.z)) > r2) continue;
        for (const VegetationInstance& v : c->vegetation) {
            const float dx = v.position.x - center.x, dz = v.position.z - center.z;
            if (dx * dx + dz * dz <= r2) out.push_back(v);
        }
    }
}

const std::vector<VegetationLayer>& EnvironmentSystem::VegetationLayers() const { return m->layers; }

void EnvironmentSystem::TakeTreeBodyChanges(std::vector<TreeBody>& added, std::vector<uint64_t>& removed) {
    // A key both removed and re-added in the same batch is a respawn: report the removal first.
    removed = std::exchange(m->treesRemoved, {});
    added = std::exchange(m->treesAdded, {});
    for (const TreeBody& t : added)
        m->treeBoxes.push_back({t.position - glm::vec3(t.radius, 0.0f, t.radius), t.position + glm::vec3(t.radius, t.height, t.radius)});
}

// ============================================================================ Render settings
void EnvironmentSystem::FillRenderSettings(EnvRenderSettings& o) const {
    const EnvironmentState& st = m->state;
    const EnvironmentConfig& cfg = m->config;
    const WeatherState& w = st.weather;
    o.enabled = true;
    o.gameTime = GameTime();
    o.realTime = static_cast<float>(m->realTime);
    o.sunDirection = st.sunDirection;
    o.moonDirection = st.moonDirection;
    o.sunElevation = st.sunElevation;
    o.sunColor = st.sunColor;
    const float day = Smoothstep(-6.0f, 8.0f, st.sunElevation);
    const float cloudBlock = 1.0f - 0.85f * std::pow(w.cloudCover, 2.0f) - 0.1f * w.cloudDarkness;
    o.sunStrength = Smoothstep(-1.5f, 2.0f, st.sunElevation) * std::max(cloudBlock, 0.04f) * cfg.sunIntensity;
    const float moonUp = Smoothstep(-2.0f, 6.0f, glm::degrees(std::asin(std::clamp(st.moonDirection.y, -1.0f, 1.0f))));
    o.moonStrength = moonUp * st.moonIllumination * (1.0f - 0.9f * w.cloudCover) * (1.0f - day) * cfg.nightBrightness;
    o.moonPhase = st.moonPhase;
    o.starVisibility = st.starVisibility;
    o.cloudCover = w.cloudCover;
    o.cloudDarkness = w.cloudDarkness;
    o.cloudOffset = glm::vec2(st.wind.x, st.wind.z) * static_cast<float>(std::fmod(m->state.gameSeconds, 1e5)) * 0.5f;
    o.haze = cfg.haze;
    o.nightBrightness = cfg.nightBrightness;

    // Raster sky / ambient (analytic: daylight blue, twilight, night, overcast grey).
    const float twilight = Smoothstep(-8.0f, 0.0f, st.sunElevation) * (1.0f - Smoothstep(2.0f, 14.0f, st.sunElevation));
    const glm::vec3 dayZenith(0.16f, 0.34f, 0.70f), dayHorizon(0.68f, 0.78f, 0.90f);
    const glm::vec3 nightZenith = glm::vec3(0.006f, 0.009f, 0.02f) * (0.4f + 0.6f * st.moonIllumination) * cfg.nightBrightness;
    const glm::vec3 nightHorizon = glm::vec3(0.012f, 0.016f, 0.03f) * (0.4f + 0.6f * st.moonIllumination) * cfg.nightBrightness;
    glm::vec3 zenith = glm::mix(nightZenith, dayZenith, day), horizon = glm::mix(nightHorizon, dayHorizon, day);
    horizon = glm::mix(horizon, glm::vec3(0.95f, 0.52f, 0.28f) * (0.25f + 0.75f * day), twilight * 0.8f);
    zenith = glm::mix(zenith, glm::vec3(0.18f, 0.22f, 0.42f) * (0.3f + 0.7f * day), twilight * 0.4f);
    const float overcast = std::pow(w.cloudCover, 1.5f);
    const glm::vec3 grey = glm::vec3(0.50f, 0.53f, 0.57f) * (1.0f - 0.65f * w.cloudDarkness) * (0.03f + 0.97f * day);
    o.skyZenith = glm::mix(zenith, grey * 0.85f, overcast);
    o.skyHorizon = glm::mix(horizon, grey, overcast);
    o.groundColor = glm::vec3(0.30f, 0.28f, 0.26f) * (0.05f + 0.95f * day);
    o.ambient = 0.65f * (0.06f + 0.94f * day) * (1.0f - 0.35f * w.cloudDarkness) + 0.06f * o.moonStrength;
    const float luminance = o.ambient + 3.4f * o.sunStrength * std::max(st.sunDirection.y, 0.0f) * 0.25f + o.moonStrength * 0.05f;
    o.exposure = std::clamp(1.4f / (luminance + 0.1f), 0.6f, 12.0f);

    // Fog: weather fog + rain haze, exponential height falloff.
    const float extinction = 3.912f / std::max(st.visibility, 1.0f);
    o.fogDensity = extinction;
    o.fogHeightFalloff = w.fog > 1.0f ? 0.035f : 0.012f;
    o.fogBaseHeight = 0.0f;
    o.fogColor = glm::mix(glm::vec3(0.55f, 0.62f, 0.72f), glm::vec3(0.78f, 0.80f, 0.83f), overcast) * (0.03f + 0.97f * day) + o.moonStrength * glm::vec3(0.02f, 0.025f, 0.04f);
    o.volumetricStrength = (1.0f - 0.6f * w.cloudCover) * (0.4f + 0.6f * std::min(w.fog / 2.0f + w.precipitation / 10.0f + 0.3f, 1.0f));
    o.fogVolumes.clear();
    for (const FogVolume& v : cfg.fogVolumes) o.fogVolumes.push_back({v.min, v.max, v.density, v.edgeFade, v.color});

    o.rain = st.rain;
    o.snow = st.snow;
    o.wind = st.wind;
    o.lightning = st.lightningFlash;
    o.lightningPosition = st.lastStrike;

    o.field = m->fieldTexture.empty() ? nullptr : m->fieldTexture.data();
    o.fieldSize = m->fieldTexture.empty() ? 0 : kFieldTexture;
    o.fieldOrigin = m->fieldOrigin;
    o.fieldCell = cfg.cellSize;
    o.fieldVersion = m->fieldVersion;
    o.globalWetness = std::min(m->reference.water / 0.5f, 1.0f);
    o.globalSnow = m->reference.snow;

    o.water.clear();
    for (size_t i = 0; i < cfg.water.size(); ++i) {
        const WaterBodyDesc& b = cfg.water[i];
        EnvWaterBody body;
        body.min = b.min;
        body.max = b.max;
        body.level = WaterLevel(static_cast<int>(i));
        body.bottom = b.bottomHeight;
        body.absorption = b.absorption;
        body.scatter = b.scatterColor;
        body.turbidity = b.turbidity;
        body.ior = b.ior;
        body.flow = b.flow;
        body.waves = i < m->waves.size() ? m->waves[i] : std::vector<WaterWave>{};
        o.water.push_back(std::move(body));
    }
    o.vegetationLayers = m->layers;
    o.vegetationVersion = m->vegetationVersion;
    o.emitters = cfg.particles;
    o.quality = m->quality;
}

// ============================================================================ Persistence
std::string EnvironmentSystem::SaveState() const {
    using nlohmann::json;
    json j;
    const EnvironmentState& st = m->state;
    j["gameSeconds"] = st.gameSeconds;
    j["timeOfDay"] = st.timeOfDay;
    j["dayOfYear"] = st.dayOfYear;
    j["targetWeather"] = WeatherName(st.targetWeather);
    j["weather"] = {m->to.cloudCover, m->to.cloudDarkness, m->to.precipitation, m->to.fog, m->to.windSpeed, m->to.gustiness,
                    m->to.windDirectionDeg, m->to.lightningRate, m->to.temperatureOffset, m->to.humidity};
    j["waterRise"] = m->waterRise;
    j["reference"] = {m->reference.water, m->reference.snow, m->reference.temp};
    json chunks = json::array();
    for (const auto& [k, c] : m->chunks) {
        if (m->Neutral(*c)) continue;
        std::vector<float> cells;
        cells.reserve(kCellsPerChunk * 3);
        for (const CellState& s : c->cell) { cells.push_back(s.water); cells.push_back(s.snow); cells.push_back(s.temp); }
        chunks.push_back({{"x", c->cx}, {"z", c->cz}, {"t", c->lastUpdate}, {"cells", cells}});
    }
    j["chunks"] = chunks;
    return j.dump();
}

bool EnvironmentSystem::LoadState(const std::string& text) {
    using nlohmann::json;
    try {
        const json j = json::parse(text);
        EnvironmentState& st = m->state;
        st.gameSeconds = j.at("gameSeconds").get<double>();
        st.timeOfDay = j.at("timeOfDay").get<double>();
        st.dayOfYear = j.at("dayOfYear").get<int>();
        st.targetWeather = st.currentWeather = WeatherFromName(j.at("targetWeather").get<std::string>());
        const auto w = j.at("weather").get<std::vector<float>>();
        if (w.size() == 10) m->to = WeatherState{w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]};
        m->from = m->to;
        m->transitionStart = st.gameSeconds;
        m->transitionDuration = 1.0;
        m->waterRise = j.at("waterRise").get<std::vector<float>>();
        m->waterRise.resize(m->config.water.size(), 0.0f);
        const auto ref = j.at("reference").get<std::vector<float>>();
        if (ref.size() == 3) m->reference = {ref[0], ref[1], ref[2]};
        m->config.clock.timeOfDay = st.timeOfDay;
        m->config.climate.dayOfYear = st.dayOfYear;
        for (const json& c : j.at("chunks")) {
            const int cx = c.at("x").get<int>(), cz = c.at("z").get<int>();
            auto& slot = m->chunks[ChunkKey(cx, cz)];
            if (!slot) { slot = std::make_unique<Chunk>(); slot->cx = cx; slot->cz = cz; }
            const auto cells = c.at("cells").get<std::vector<float>>();
            for (int i = 0; i < kCellsPerChunk && i * 3 + 2 < static_cast<int>(cells.size()); ++i)
                slot->cell[i] = {cells[i * 3], cells[i * 3 + 1], cells[i * 3 + 2]};
            slot->lastUpdate = c.at("t").get<double>();
            slot->lastActive = st.gameSeconds;
        }
        m->history.clear();
        m->lastHistory = -1e9;
        return true;
    } catch (const std::exception& e) {
        Log::Error("Environment state: {}", e.what());
        return false;
    }
}

EnvironmentStats EnvironmentSystem::Stats() const {
    EnvironmentStats s = m->stats;
    size_t veg = 0, vchunks = 0;
    for (auto& [k, c] : m->chunks) if (!c->vegetation.empty()) { veg += c->vegetation.size(); ++vchunks; }
    s.vegetationInstances = veg;
    s.vegetationChunks = vchunks;
    return s;
}

void EnvironmentSystem::DebugCells(const glm::vec3& center, float radius, std::vector<glm::vec4>& out) const {
    const float cell = m->Cell();
    for (float z = center.z - radius; z <= center.z + radius; z += cell)
        for (float x = center.x - radius; x <= center.x + radius; x += cell) {
            int i = 0;
            const Chunk* c = m->ChunkAt(x, z, i);
            if (!c || !c->top[i].valid || c->top[i].water) continue;
            const SurfaceMaterial& mat = m->Mat(c->top[i].material);
            const CellState& s = c->cell[i];
            out.emplace_back(std::floor(x / cell) * cell + cell * 0.5f, c->top[i].height, std::floor(z / cell) * cell + cell * 0.5f,
                             std::min(s.water / std::max(mat.filmCapacity, 0.05f), 1.0f) + 10.0f * std::floor(std::min(s.snow, 99.0f)));
        }
}

} // namespace mage
