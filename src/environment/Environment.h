// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - environmental simulation ("3.5D": the 3D world plus state that evolves over time).
//
//   world clock (time of day, date, latitude) -> sun + moon, stars, temperature
//   weather (presets blended over time + local weather volumes) -> clouds, precipitation, wind, fog, lightning
//   regional surface field (2 m cells in 32 m chunks around the focus, persistent everywhere visited):
//       sky exposure + material from the static collision, then per cell: surface water (film + puddles),
//       snow (water equivalent), surface temperature  <- rain, snowfall, melt, evaporation (sun, wind, humidity)
//   water bodies (lakes, rivers, ocean): Gerstner waves, level fed by rain, buoyancy queries
//   consumers: renderer (sky, fog, wet / snowy materials, water, vegetation, particles), audio
//   (rain, wind, thunder, ambience, footsteps, tires), physics (tire and character grip).
//
// Simulation level of detail: chunks near the focus update often, far ones rarely, chunks out of range
// go dormant and catch up from a recorded weather history when they come back. Everything advances
// in game time (clock speed x real time) independently of the frame rate.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace mage {

class PhysicsWorld;
class JobSystem;
struct EnvRenderSettings;

// ============================================================================ Surface materials
using SurfaceId = uint8_t;
inline constexpr SurfaceId kNoSurface = 0xFF;
inline constexpr uint64_t kVegetationBodyTag = 1ull << 62; // userData flag of tree trunk bodies

struct SurfaceMaterial {
    std::string name = "concrete";
    float porosity = 0.5f;          // how much darker it gets when wet (0 metal / glass .. 1 soil)
    float filmCapacity = 0.6f;      // mm of water held as a film before puddles form
    float puddleCapacity = 6.0f;    // mm of standing water in low spots
    float frictionDry = 1.0f, frictionWet = 0.78f, frictionSnow = 0.38f, frictionIce = 0.12f; // tire / shoe grip scale
    float soundAbsorptionLow = 0.02f, soundAbsorptionHigh = 0.05f; // 0..1 per reflection
    float soundTransmission = 0.06f; // gain through one wall of it
    float albedo = 0.3f;            // solar heating
    float snowRetention = 1.0f;     // 0 = snow never settles (water, heated surfaces)
    float infiltration = 0.0f;      // mm/h of standing water soaking into the ground
    std::string footsteps = "concrete"; // footstep sound set (mage://footstep/<set>/<n>)
    bool vegetation = false;        // automatic grass grows on it
};
MAGE_API std::vector<SurfaceMaterial> DefaultSurfaceMaterials();

// ============================================================================ Weather
enum class WeatherType : uint8_t { Clear, PartlyCloudy, Overcast, Rain, HeavyRain, Thunderstorm, Snow, Fog, Count };
MAGE_API const char* WeatherName(WeatherType type);
MAGE_API WeatherType WeatherFromName(const std::string& name); // Clear when unknown

struct WeatherState {
    float cloudCover = 0.1f;        // 0..1
    float cloudDarkness = 0.0f;     // 0..1 storm clouds
    float precipitation = 0.0f;     // mm/h
    float fog = 0.0f;               // extra extinction 1/km (visibility = 3.912 / extinction)
    float windSpeed = 2.0f;         // m/s
    float gustiness = 0.2f;         // 0..1
    float windDirectionDeg = 220.0f; // where the wind comes FROM (0 north, 90 east)
    float lightningRate = 0.0f;     // strikes per game minute
    float temperatureOffset = 0.0f; // degC added to the climate
    float humidity = 0.55f;         // 0..1
};
MAGE_API WeatherState WeatherPreset(WeatherType type);
MAGE_API WeatherState LerpWeather(const WeatherState& a, const WeatherState& b, float t);

struct WeatherVolume {               // a region with its own weather (fog bank, mountain snow)
    std::string name;
    glm::vec3 min{0.0f}, max{0.0f};
    float blend = 20.0f;            // metres of transition at the edges
    WeatherState weather;
};

struct FogVolume {
    std::string name;
    glm::vec3 min{0.0f}, max{0.0f};
    float density = 0.03f;          // extinction 1/m
    float edgeFade = 3.0f;
    glm::vec3 color{0.85f, 0.88f, 0.92f};
};

// ============================================================================ Clock and climate
struct ClimateSettings {
    float latitude = 40.0f;         // degrees north
    int dayOfYear = 172;            // 1..365 (172 = June 21)
    float meanTemperature = 16.0f;  // degC, daily mean
    float diurnalRange = 9.0f;      // degC peak-to-peak on a clear day
    float altitude = 50.0f;         // m (lapse rate applies above it)
};

struct ClockSettings {
    double timeOfDay = 9.0;         // hours, 0..24
    float timeScale = 30.0f;        // game seconds per real second
    bool paused = false;
};

// ============================================================================ Water
enum class WaterType : uint8_t { Lake, River, Ocean };

struct WaterBodyDesc {
    std::string name = "Water";
    WaterType type = WaterType::Lake;
    glm::vec2 min{-10.0f}, max{10.0f};  // XZ footprint
    float surfaceHeight = 0.0f;     // at rest
    float bottomHeight = -3.0f;     // for depth queries when no geometry is hit
    glm::vec2 flow{0.0f};           // m/s (rivers)
    float waveScale = 1.0f;         // multiplies the wind waves
    glm::vec3 absorption{0.45f, 0.09f, 0.06f}; // 1/m (clear water: red goes first)
    glm::vec3 scatterColor{0.02f, 0.09f, 0.11f};
    float turbidity = 0.2f;         // 0..1
    float ior = 1.333f;             // index of refraction (path tracer refraction / total internal reflection)
    float catchment = 6.0f;         // level rise per unit of rain (runoff from the surroundings)
    float maxRise = 0.4f;           // m above surfaceHeight
    float evaporationScale = 1.0f;
    float buoyancy = 1.0f;          // fluid density / 1000 kg/m^3 (salt water ~1.025)
    float linearDrag = 0.6f, angularDrag = 0.2f;
};

struct WaterWave { glm::vec2 direction; float amplitude, wavelength, steepness, speed; };
struct WaterSample {
    bool inside = false;            // inside a water body's footprint
    int body = -1;
    float surfaceHeight = 0.0f;     // waves included
    float depth = 0.0f;             // surface - point (positive below the surface)
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec2 flow{0.0f};
};
// Gerstner waves (shared with the water shader): height and normal at a point.
MAGE_API float GerstnerHeight(const std::vector<WaterWave>& waves, const glm::vec2& xz, float time, glm::vec3* normal);
MAGE_API std::vector<WaterWave> WindWaves(const glm::vec2& windVelocity, float scale, WaterType type);

// ============================================================================ Vegetation
enum class VegetationKind : uint8_t { Grass, Bush, Tree };

struct VegetationLayer {
    std::string name = "grass";
    VegetationKind kind = VegetationKind::Grass;
    float density = 4.0f;           // instances per m^2 (grass clumps) / per 100 m^2 (bushes, trees)
    float minScale = 0.8f, maxScale = 1.25f;
    glm::vec3 color{0.30f, 0.45f, 0.16f};
    float maxDistance = 70.0f;      // drawn up to (LOD fades before)
    bool collision = false;         // trees: trunk cylinder
    bool automatic = false;         // placed on every surface with SurfaceMaterial::vegetation
    uint32_t seed = 1;
};

struct VegetationArea {              // scatter a layer over a rectangle (only on matching surfaces)
    std::string layer;
    glm::vec2 min{0.0f}, max{0.0f};
    float densityScale = 1.0f;
    bool anySurface = false;        // ignore the surface's vegetation flag
};

struct VegetationInstance {
    glm::vec3 position;
    float scale;
    float rotation;                 // radians around Y
    float tint;                     // -1..1 colour variation
    uint16_t layer;
};

// ============================================================================ Particles
enum class ParticleKind : uint8_t { Dust, Smoke, Mist, Sparks, Splash, Steam, Custom };

struct ParticleEmitterDesc {
    std::string name = "Emitter";
    ParticleKind kind = ParticleKind::Smoke;
    glm::vec3 position{0.0f};
    glm::vec3 areaHalfExtents{0.2f};
    float rate = 20.0f;             // particles per second
    float lifetime = 4.0f;          // seconds
    glm::vec3 velocity{0.0f, 1.0f, 0.0f};
    float velocityJitter = 0.4f;
    float size = 0.4f, sizeGrowth = 0.6f; // m, m/s
    glm::vec4 color{0.6f, 0.6f, 0.6f, 0.5f};
    float gravity = 0.0f;           // multiples of g (sparks 1, smoke -0.05)
    float windInfluence = 1.0f;
    float drag = 0.5f;
    bool collide = false;
    bool emissive = false;          // sparks glow
    bool enabled = true;
    bool weatherScaled = false;     // rate follows rain / wind (mist, dust)
};

// ============================================================================ Configuration (serialized)
enum class EnvironmentQuality : uint8_t { Low, Medium, High, Ultra };
MAGE_API const char* QualityName(EnvironmentQuality q);

struct QualitySettings {
    float fieldRadius = 160.0f;     // m of active surface simulation
    float nearRadius = 64.0f;       // m of high-frequency updates
    float nearInterval = 0.1f, farInterval = 0.5f; // real seconds between updates
    float grassDensityScale = 1.0f, grassDistance = 70.0f;
    float treeDistance = 400.0f;
    int maxParticles = 65536;
    int volumetricSteps = 32;
    float renderScale = 1.0f;       // volumetric / particle buffer scale
    bool screenSpaceReflections = true;
    int audioVoices = 48;
};
MAGE_API QualitySettings QualityPreset(EnvironmentQuality q);

struct AudioEmitterConfig {          // placed sound (ambience, radio, fountain)
    std::string name;
    std::string file;
    glm::vec3 position{0.0f};
    glm::vec3 areaHalfExtents{0.0f};
    float volume = 1.0f, minDistance = 2.0f, maxDistance = 60.0f;
    bool outdoor = false;
    std::string bus = "Ambience";
    std::string timeOfDay;          // "", "day" or "night": only then
};

struct AcousticZoneConfig {
    std::string name;
    glm::vec3 min{0.0f}, max{0.0f};
    std::string preset = "room";    // reverb preset (or "auto": measured from the surrounding materials)
    float fade = 1.5f;
    int priority = 1;
    bool indoor = true;
};

struct EnvironmentConfig {
    ClimateSettings climate;
    ClockSettings clock;
    WeatherType weather = WeatherType::Clear;
    bool autoWeather = false;       // pick new weather by itself
    float autoWeatherMinutes = 45.0f; // game minutes between changes
    float transitionMinutes = 20.0f; // game minutes of blending between weathers
    float haze = 1.0f;              // aerosol multiplier (atmosphere)
    float sunIntensity = 1.0f;
    float nightBrightness = 1.0f;
    float cellSize = 2.0f;          // m, surface field resolution
    EnvironmentQuality quality = EnvironmentQuality::High;
    bool autoGrass = true;
    std::vector<SurfaceMaterial> materials;       // added to / overriding the defaults by name
    std::vector<WeatherVolume> weatherVolumes;
    std::vector<FogVolume> fogVolumes;
    std::vector<WaterBodyDesc> water;
    std::vector<VegetationLayer> vegetationLayers; // added to / overriding the defaults by name
    std::vector<VegetationArea> vegetationAreas;
    std::vector<ParticleEmitterDesc> particles;
    std::vector<AudioEmitterConfig> sounds;
    std::vector<AcousticZoneConfig> acousticZones;
};

MAGE_API bool ParseEnvironmentConfig(const std::string& json, EnvironmentConfig& out, std::string* error = nullptr);
MAGE_API std::string EnvironmentConfigToJson(const EnvironmentConfig& config);
MAGE_API bool LoadEnvironmentConfig(const std::string& path, EnvironmentConfig& out, std::string* error = nullptr);
MAGE_API bool SaveEnvironmentConfig(const std::string& path, const EnvironmentConfig& config);

// ============================================================================ Runtime state
struct SurfaceSample {
    bool valid = false;             // the field covers this point
    SurfaceId material = kNoSurface;
    float topHeight = 0.0f;         // highest static surface in the cell
    bool exposed = true;            // open to the sky at this height (not under a roof)
    float water = 0.0f;             // mm (film + puddle)
    float wetness = 0.0f;           // 0..1 film saturation
    float puddle = 0.0f;            // mm of standing water
    float snow = 0.0f;              // mm water equivalent (x10 ~ snow depth)
    float temperature = 15.0f;      // surface degC
    float friction = 1.0f;          // grip scale for this material in this state
};

struct LightningStrike {
    glm::vec3 position{0.0f};
    float distance = 0.0f;          // from the focus
    double gameTime = 0.0;
    float intensity = 1.0f;
};

struct EnvironmentState {
    double gameSeconds = 0.0;       // since Init
    double timeOfDay = 9.0;
    int dayOfYear = 172;
    glm::vec3 sunDirection{0.0f, 1.0f, 0.0f};  // towards the sun (+X east, +Y up, +Z north)
    glm::vec3 moonDirection{0.0f, -1.0f, 0.0f};
    float sunElevation = 45.0f;     // degrees
    float moonPhase = 0.5f;         // 0 new .. 0.5 full .. 1
    float moonIllumination = 1.0f;
    float starVisibility = 0.0f;
    WeatherState weather;           // at the focus (volumes blended in)
    WeatherType currentWeather = WeatherType::Clear, targetWeather = WeatherType::Clear;
    float transition = 1.0f;        // 0..1 towards targetWeather
    float airTemperature = 16.0f;   // degC
    float humidity = 0.5f;
    glm::vec3 wind{0.0f};           // m/s including gusts (blowing towards)
    float visibility = 20000.0f;    // m
    float rain = 0.0f, snow = 0.0f; // 0..1 visual intensities
    float sunIrradiance = 0.0f;     // W/m^2 on a horizontal surface (direct, after clouds)
    glm::vec3 sunColor{1.0f};       // transmittance through the atmosphere
    float lightningFlash = 0.0f;    // 0..1, decays in real time
    glm::vec3 lastStrike{0.0f};
    uint64_t strikes = 0;
    float averageWetness = 0.0f, averageSnow = 0.0f, averagePuddle = 0.0f; // around the focus
};

struct EnvironmentStats {
    size_t chunks = 0, activeChunks = 0, dormantChunks = 0, pendingSamples = 0;
    size_t cellsUpdated = 0;        // last update
    double updateMs = 0.0, sampleMs = 0.0;
    uint64_t catchUps = 0, evictions = 0;
    size_t vegetationInstances = 0, vegetationChunks = 0;
    size_t historyEntries = 0;
};

// Owner of a static collision body -> its surface material (the engine maps entities to materials).
using SurfaceLookup = std::function<SurfaceId(uint64_t userData)>;

class MAGE_API EnvironmentSystem {
public:
    EnvironmentSystem();
    ~EnvironmentSystem();
    EnvironmentSystem(const EnvironmentSystem&) = delete;
    EnvironmentSystem& operator=(const EnvironmentSystem&) = delete;

    // physics may be null (no surface field: global wetness only).
    bool Init(PhysicsWorld* physics, const EnvironmentConfig& config = {}, int workerThreads = -1);
    void Shutdown();
    bool Ready() const;

    void SetSurfaceLookup(SurfaceLookup lookup);
    // Advances everything by realDt (game time = realDt x time scale). Call once per frame.
    void Update(float realDt, const glm::vec3& focus);
    // Jumps the simulation forward (tests, "wait 2 hours"): runs the field in large steps.
    void AdvanceGameTime(double gameSeconds, const glm::vec3& focus);

    // Clock.
    void SetTimeOfDay(double hours);
    void SetTimeScale(float gameSecondsPerSecond);
    void SetDayOfYear(int day);
    void SetPaused(bool paused);

    // Weather.
    void SetWeather(WeatherType type, float transitionGameSeconds = -1.0f); // < 0: config transition
    void SetWeatherState(const WeatherState& state, float transitionGameSeconds);
    void SetAutoWeather(bool enabled);
    void TriggerLightning(const glm::vec3& position);
    std::vector<LightningStrike> TakeStrikes(); // since the last call (audio schedules thunder)

    // Volumes and bodies (editor / sectors). Handles are indices into the config lists.
    int AddWeatherVolume(const WeatherVolume& v);
    int AddFogVolume(const FogVolume& v);
    int AddWater(const WaterBodyDesc& w);
    void RemoveWater(int index);
    void AddVegetationArea(const VegetationArea& a);
    void RemoveVegetationAreasIn(const glm::vec2& min, const glm::vec2& max);
    EnvironmentConfig& Config();               // edit, then call ConfigChanged()
    const EnvironmentConfig& Config() const;
    void ConfigChanged();
    void ApplyConfig(const EnvironmentConfig& config); // replaces everything except the field state
    void SetQuality(EnvironmentQuality q);
    const QualitySettings& Quality() const;

    // Materials.
    SurfaceId FindMaterial(const std::string& name) const;     // kNoSurface if unknown
    const SurfaceMaterial& Material(SurfaceId id) const;        // default material for kNoSurface
    const std::vector<SurfaceMaterial>& Materials() const;
    float Friction(SurfaceId material, float wetness, float puddle, float snow, float temperature) const;

    // Queries.
    const EnvironmentState& State() const;
    SurfaceSample SampleSurface(const glm::vec3& point) const;
    WaterSample SampleWater(const glm::vec3& point) const;
    WeatherState WeatherAt(const glm::vec3& point) const;
    float FogDensityAt(const glm::vec3& point) const;          // 1/m including fog volumes
    float WaterLevel(int body) const;                          // current rest level (rain raised)
    const std::vector<WaterWave>& Waves(int body) const;
    float GameTime() const;                                    // game seconds (wraps every 10 days)
    float WaveTime() const;                                    // simulation seconds (real time, not scaled by the clock)

    // Vegetation instances near a point (from the field's surfaces + configured areas).
    void CollectVegetation(const glm::vec3& center, float radius, std::vector<VegetationInstance>& out) const;
    const std::vector<VegetationLayer>& VegetationLayers() const;
    // Trees need collision: the engine creates bodies for instances returned here (and removes them).
    struct TreeBody { uint64_t key; glm::vec3 position; float radius, height; };
    void TakeTreeBodyChanges(std::vector<TreeBody>& added, std::vector<uint64_t>& removed);

    // Renderer input (sky, fog, surface field texture, water, precipitation).
    void FillRenderSettings(EnvRenderSettings& out) const;

    // Persistence: clock, weather and the whole surface field (every visited chunk).
    std::string SaveState() const;
    bool LoadState(const std::string& json);

    EnvironmentStats Stats() const;
    // Debug: cells around a point as (centre, wetness, puddle, snow).
    void DebugCells(const glm::vec3& center, float radius, std::vector<glm::vec4>& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

// Sun direction for a date / time / latitude (+X east, +Y up, +Z north).
MAGE_API glm::vec3 SunDirection(double timeOfDayHours, int dayOfYear, float latitudeDeg);
// Direct sun colour through the atmosphere (relative, 1 = top of atmosphere) for an elevation.
MAGE_API glm::vec3 SunTransmittance(float elevationDeg, float haze);
MAGE_API float SaturationVaporPressure(float celsius); // kPa

} // namespace mage
