// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Headless environment tests: clock and sun, weather transitions, the surface field (rain, puddles,
// evaporation, snow, melt, shelter), persistence, serialization, water and buoyancy, vegetation.
#include "environment/Environment.h"
#include "environment/WaterPhysics.h"
#include "physics/PhysicsWorld.h"
#include "renderer/EnvironmentRender.h"
#include "tools/EnvironmentActions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>

using namespace mage;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, tol) do { ++g_checks; const double _a = (a), _b = (b); if (std::fabs(_a - _b) > (tol)) { ++g_failed; std::printf("FAILED %s:%d  %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, _a, _b, (double)(tol)); } } while (0)

float Elevation(const glm::vec3& d) { return glm::degrees(std::asin(d.y)); }

void TestSunAndClock() {
    CHECK_NEAR(Elevation(SunDirection(12.0, 80, 0.0f)), 90.0, 2.5);          // equinox, equator, noon
    CHECK_NEAR(Elevation(SunDirection(12.0, 172, 40.0f)), 73.4, 1.0);        // June solstice, 40 N
    CHECK_NEAR(Elevation(SunDirection(12.0, 355, 40.0f)), 26.6, 1.0);        // December solstice
    CHECK_NEAR(Elevation(SunDirection(6.0, 80, 0.0f)), 0.0, 2.0);            // sunrise
    CHECK(SunDirection(9.0, 172, 40.0f).x > 0.3f);                           // morning: east
    CHECK(SunDirection(15.0, 172, 40.0f).x < -0.3f);                         // afternoon: west
    CHECK(SunDirection(12.0, 172, 40.0f).z < 0.0f);                          // noon: south of 40 N
    CHECK(Elevation(SunDirection(0.0, 172, 40.0f)) < -20.0f);                // midnight
    const glm::vec3 noon = SunTransmittance(70.0f, 1.0f), dusk = SunTransmittance(2.0f, 1.0f);
    CHECK(noon.r > 0.8f && noon.b > 0.6f);
    CHECK(dusk.b < dusk.r * 0.5f);                                           // sunsets are red
    CHECK(SunTransmittance(-5.0f, 1.0f) == glm::vec3(0.0f));
    CHECK_NEAR(SaturationVaporPressure(20.0f), 2.338, 0.01);

    EnvironmentConfig cfg;
    cfg.clock.timeOfDay = 23.5;
    cfg.clock.timeScale = 60.0f;
    EnvironmentSystem env;
    CHECK(env.Init(nullptr, cfg, 0));
    env.Update(30.0f, {});                                                   // 30 min game
    CHECK_NEAR(env.State().timeOfDay, 0.0, 1e-6);
    CHECK(env.State().dayOfYear == 173);
    // Frame-rate independence: 100 small steps == 1 big step.
    EnvironmentSystem a, b;
    a.Init(nullptr, cfg, 0);
    b.Init(nullptr, cfg, 0);
    for (int i = 0; i < 100; ++i) a.Update(0.01f, {});
    b.Update(1.0f, {});
    CHECK_NEAR(a.State().timeOfDay, b.State().timeOfDay, 1e-6);
    a.SetPaused(true);
    const double t = a.State().timeOfDay;
    a.Update(5.0f, {});
    CHECK(a.State().timeOfDay == t);
    a.SetTimeOfDay(26.0);
    CHECK_NEAR(a.State().timeOfDay, 2.0, 1e-9);

    // Day and night in the render settings.
    EnvRenderSettings day, night;
    a.SetPaused(false);
    a.SetTimeOfDay(13.0);
    a.Update(0.0f, {});
    a.FillRenderSettings(day);
    a.SetTimeOfDay(1.0);
    a.Update(0.0f, {});
    a.FillRenderSettings(night);
    CHECK(day.sunStrength > 0.8f && night.sunStrength == 0.0f);
    CHECK(night.exposure > day.exposure * 3.0f);
    CHECK(night.starVisibility > 0.8f && day.starVisibility == 0.0f);
    CHECK(night.skyZenith.b < day.skyZenith.b * 0.2f);
}

void TestWeather() {
    EnvironmentConfig cfg;
    cfg.clock.timeScale = 1.0f;
    EnvironmentSystem env;
    env.Init(nullptr, cfg, 0);
    CHECK(env.State().weather.precipitation == 0.0f);
    env.SetWeather(WeatherType::Rain, 600.0f);
    float last = 0.0f;
    bool monotonic = true;
    for (int i = 0; i < 120; ++i) {
        env.Update(5.0f, {});
        const float p = env.State().weather.precipitation;
        if (p < last - 1e-5f) monotonic = false;
        last = p;
        if (i == 59) CHECK(p > 0.5f && p < 3.5f); // half way
    }
    CHECK(monotonic);
    CHECK_NEAR(env.State().weather.precipitation, WeatherPreset(WeatherType::Rain).precipitation, 1e-3);
    CHECK(env.State().currentWeather == WeatherType::Rain);
    CHECK(env.State().rain > 0.1f);
    CHECK(env.State().visibility < 5000.0f && env.State().visibility > 1000.0f); // moderate rain: a few km
    // Rapid changes never jump: interrupting a transition starts from where it was.
    env.SetWeather(WeatherType::Clear, 100.0f);
    env.Update(50.0f, {});
    const float mid = env.State().weather.cloudCover;
    env.SetWeather(WeatherType::Fog, 100.0f);
    env.Update(0.001f, {});
    CHECK_NEAR(env.State().weather.cloudCover, mid, 0.01);
    // Weather volumes.
    WeatherVolume fog;
    fog.min = {100, -50, 100};
    fog.max = {200, 50, 200};
    fog.blend = 10.0f;
    fog.weather = WeatherPreset(WeatherType::Fog);
    env.AddWeatherVolume(fog);
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.Update(0.01f, {});
    CHECK(env.WeatherAt({150, 0, 150}).fog > 10.0f);
    CHECK(env.WeatherAt({0, 0, 0}).fog < 0.5f);
    CHECK(env.WeatherAt({105, 0, 150}).fog > 2.0f && env.WeatherAt({105, 0, 150}).fog < 10.0f);
    FogVolume local;
    local.min = {-5, 0, -5};
    local.max = {5, 4, 5};
    local.density = 0.05f;
    local.edgeFade = 1.0f;
    env.AddFogVolume(local);
    CHECK(env.FogDensityAt({0, 2, 0}) > 0.04f);
    CHECK(env.FogDensityAt({20, 2, 0}) < 0.01f);
    // Lightning in a thunderstorm.
    env.SetWeather(WeatherType::Thunderstorm, 0.0f);
    for (int i = 0; i < 600; ++i) env.Update(1.0f, {});
    const auto strikes = env.TakeStrikes();
    CHECK(strikes.size() >= 10 && strikes.size() <= 64);
    CHECK(env.State().strikes >= 10);
    CHECK(strikes.empty() || (strikes[0].distance > 200.0f && strikes[0].distance < 3100.0f));
    env.TriggerLightning({100, 0, 0});
    CHECK(env.State().lightningFlash > 0.3f);
    env.Update(2.0f, {});
    CHECK(env.State().lightningFlash < 0.01f);
}

struct World {
    PhysicsWorld physics;
    SurfaceId asphalt = 0, grass = 0, metal = 0;
    World() {
        physics.Init(4096, 1);
        Box({0, -0.5f, 0}, {300, 0.5f, 300}, 1);         // asphalt ground
        Box({40, 0.02f, 0}, {10, 0.02f, 10}, 2);        // grass patch at x 30..50
        Box({-30, 3.0f, 0}, {6, 0.15f, 6}, 3);          // metal roof at x -36..-24, 3 m up
    }
    void Box(const glm::vec3& p, const glm::vec3& h, uint64_t user) {
        BodyDesc d;
        d.position = p;
        d.halfExtents = h;
        d.userData = user;
        physics.CreateBody(d);
    }
    void Bind(EnvironmentSystem& env) {
        asphalt = env.FindMaterial("asphalt");
        grass = env.FindMaterial("grass");
        metal = env.FindMaterial("metal");
        env.SetSurfaceLookup([this](uint64_t u) { return u == 1 ? asphalt : u == 2 ? grass : u == 3 ? metal : kNoSurface; });
    }
};

void TestSurfaceField() {
    World w;
    EnvironmentConfig cfg;
    cfg.clock.timeOfDay = 12.0;
    cfg.clock.timeScale = 1.0f;
    cfg.quality = EnvironmentQuality::Low;
    EnvironmentSystem env;
    env.Init(&w.physics, cfg, 2);
    w.Bind(env);
    env.ConfigChanged(); // resample with the lookup
    for (int i = 0; i < 60; ++i) env.Update(0.02f, {}); // a few chunks are sampled per frame
    SurfaceSample s = env.SampleSurface({0, 0, 0});
    CHECK(s.valid && s.material == w.asphalt);
    CHECK_NEAR(s.topHeight, 0.0, 0.01);
    CHECK(s.wetness == 0.0f && s.friction == 1.0f);
    CHECK(env.SampleSurface({40, 0.05f, 0}).material == w.grass);
    const SurfaceSample under = env.SampleSurface({-30, 0.0f, 0});
    CHECK(under.material == w.metal && under.topHeight > 3.0f && !under.exposed);

    // An hour of rain: wet roads, puddles in low spots, dry under the roof, wet roof.
    env.SetWeather(WeatherType::Rain, 0.0f);
    env.AdvanceGameTime(3600.0, {});
    s = env.SampleSurface({0, 0, 0});
    CHECK(s.wetness > 0.99f);
    CHECK(s.friction < 0.85f);
    float maxPuddle = 0.0f;
    for (float x = -20; x <= 20; x += 2) for (float z = -20; z <= 20; z += 2) maxPuddle = std::max(maxPuddle, env.SampleSurface({x, 0, z}).puddle);
    CHECK(maxPuddle > 2.0f);
    CHECK(env.SampleSurface({-30, 0.0f, 0}).wetness == 0.0f);   // sheltered floor
    CHECK(env.SampleSurface({-30, 3.2f, 0}).wetness > 0.9f);    // the roof itself
    CHECK(env.SampleSurface({40, 0.05f, 0}).puddle < maxPuddle); // grass soaks it up
    CHECK(env.State().averageWetness > 0.5f);
    const EnvironmentStats st = env.Stats();
    CHECK(st.activeChunks > 10 && st.cellsUpdated > 0);

    // Persistence: save, wipe by moving far away and back, the state survives.
    const std::string saved = env.SaveState();
    CHECK(saved.size() > 100);

    // Clear, sunny afternoon: everything dries within hours.
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.AdvanceGameTime(1800.0, {});
    const float wetAfterHalfHour = env.SampleSurface({0, 0, 0}).water;
    env.AdvanceGameTime(6.0 * 3600.0, {});
    s = env.SampleSurface({0, 0, 0});
    CHECK(s.water < wetAfterHalfHour);
    CHECK(s.wetness < 0.3f);
    float puddleLeft = 0.0f;
    for (float x = -20; x <= 20; x += 2) for (float z = -20; z <= 20; z += 2) puddleLeft = std::max(puddleLeft, env.SampleSurface({x, 0, z}).puddle);
    CHECK(puddleLeft < maxPuddle * 0.5f);
    CHECK(s.temperature > env.State().airTemperature);          // sun-heated asphalt

    // Restore the wet state from the save.
    CHECK(env.LoadState(saved));
    env.Update(0.001f, {});
    CHECK(env.SampleSurface({0, 0, 0}).wetness > 0.99f);

    // Dormant chunks catch up: leave, it rains while away, come back.
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.AdvanceGameTime(8.0 * 3600.0, {});
    CHECK(env.SampleSurface({0, 0, 0}).wetness < 0.3f);
    const glm::vec3 far(5000, 0, 0);
    env.AdvanceGameTime(600.0, far);
    CHECK(env.Stats().dormantChunks > 0);
    env.SetWeather(WeatherType::HeavyRain, 0.0f);
    env.AdvanceGameTime(2.0 * 3600.0, far);
    env.Update(0.1f, {});                                      // back: catch-up runs on reactivation
    CHECK(env.SampleSurface({0, 0, 0}).wetness > 0.99f);
    CHECK(env.Stats().catchUps > 0);
}

void TestSnow() {
    World w;
    EnvironmentConfig cfg;
    cfg.clock.timeOfDay = 8.0;
    cfg.clock.timeScale = 1.0f;
    cfg.climate.meanTemperature = -6.0f;
    cfg.quality = EnvironmentQuality::Low;
    EnvironmentSystem env;
    env.Init(&w.physics, cfg, 0);
    w.Bind(env);
    env.ConfigChanged();
    env.SetWeather(WeatherType::Snow, 0.0f);
    env.AdvanceGameTime(3.0 * 3600.0, {});
    CHECK(env.State().airTemperature < 0.0f);
    CHECK(env.State().snow > 0.3f && env.State().rain < 0.05f);
    const float snow = env.SampleSurface({0, 0, 0}).snow;
    CHECK(snow > 3.0f);
    CHECK(env.SampleSurface({0, 0, 0}).friction < 0.6f);
    CHECK(env.SampleSurface({-30, 0, 0}).snow == 0.0f);        // under the roof
    // Thaw.
    env.Config().climate.meanTemperature = 12.0f;
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.SetTimeOfDay(10.0);
    env.AdvanceGameTime(6.0 * 3600.0, {});
    CHECK(env.SampleSurface({0, 0, 0}).snow < snow * 0.5f);
}

void TestFriction() {
    EnvironmentSystem env;
    env.Init(nullptr, {}, 0);
    const SurfaceId asphalt = env.FindMaterial("asphalt");
    CHECK(asphalt != kNoSurface);
    CHECK(env.FindMaterial("unobtainium") == kNoSurface);
    const float dry = env.Friction(asphalt, 0, 0, 0, 15), wet = env.Friction(asphalt, 1, 0, 0, 15);
    const float puddle = env.Friction(asphalt, 1, 8, 0, 15), snow = env.Friction(asphalt, 0, 0, 10, -2), ice = env.Friction(asphalt, 1, 0, 0, -3);
    CHECK(dry == 1.0f);
    CHECK(wet < dry && puddle < wet && snow < wet && ice < snow);
}

void TestSerialization() {
    EnvironmentConfig c;
    c.clock.timeOfDay = 17.25;
    c.clock.timeScale = 120.0f;
    c.climate.latitude = -33.9f;
    c.weather = WeatherType::Thunderstorm;
    c.quality = EnvironmentQuality::Ultra;
    c.autoWeather = true;
    SurfaceMaterial m;
    m.name = "cobblestone";
    m.frictionWet = 0.6f;
    m.footsteps = "gravel";
    c.materials.push_back(m);
    WaterBodyDesc wb;
    wb.name = "Pond";
    wb.type = WaterType::River;
    wb.min = {-5, -6};
    wb.max = {7, 8};
    wb.flow = {0.5f, 0};
    c.water.push_back(wb);
    c.fogVolumes.push_back({"mist", {0, 0, 0}, {4, 3, 4}, 0.02f, 1.0f, {1, 1, 1}});
    c.weatherVolumes.push_back({"hill", {0, 0, 0}, {50, 100, 50}, 15.0f, WeatherPreset(WeatherType::Snow)});
    c.vegetationAreas.push_back({"tree", {0, 0}, {20, 20}, 0.5f, true});
    ParticleEmitterDesc p;
    p.name = "chimney";
    p.kind = ParticleKind::Smoke;
    p.position = {1, 2, 3};
    c.particles.push_back(p);
    c.sounds.push_back({"radio", "mage://radio_loop", {1, 1, 1}, {0, 0, 0}, 0.8f, 1.0f, 30.0f, false, "Effects", "night"});
    c.acousticZones.push_back({"hall", {0, 0, 0}, {10, 5, 10}, "hall", 2.0f, 3, true});
    const std::string text = EnvironmentConfigToJson(c);
    EnvironmentConfig r;
    std::string error;
    CHECK(ParseEnvironmentConfig(text, r, &error));
    CHECK_NEAR(r.clock.timeOfDay, 17.25, 1e-9);
    CHECK(r.clock.timeScale == 120.0f && r.climate.latitude == -33.9f);
    CHECK(r.weather == WeatherType::Thunderstorm && r.quality == EnvironmentQuality::Ultra && r.autoWeather);
    CHECK(r.materials.size() == 1 && r.materials[0].name == "cobblestone" && r.materials[0].frictionWet == 0.6f && r.materials[0].footsteps == "gravel");
    CHECK(r.water.size() == 1 && r.water[0].type == WaterType::River && r.water[0].max == glm::vec2(7, 8) && r.water[0].flow.x == 0.5f);
    CHECK(r.fogVolumes.size() == 1 && r.fogVolumes[0].density == 0.02f);
    CHECK(r.weatherVolumes.size() == 1 && r.weatherVolumes[0].weather.precipitation == WeatherPreset(WeatherType::Snow).precipitation);
    CHECK(r.vegetationAreas.size() == 1 && r.vegetationAreas[0].anySurface);
    CHECK(r.particles.size() == 1 && r.particles[0].position == glm::vec3(1, 2, 3) && r.particles[0].kind == ParticleKind::Smoke);
    CHECK(r.sounds.size() == 1 && r.sounds[0].timeOfDay == "night" && r.sounds[0].bus == "Effects");
    CHECK(r.acousticZones.size() == 1 && r.acousticZones[0].priority == 3);
    CHECK(EnvironmentConfigToJson(r) == text);                 // stable round trip
    CHECK(!ParseEnvironmentConfig("{ not json", r, &error) && !error.empty());
    // Minimal config with a preset weather volume by name.
    EnvironmentConfig small;
    CHECK(ParseEnvironmentConfig(R"({"weather":"snow","weatherVolumes":[{"min":[0,0,0],"max":[1,1,1],"weather":"fog"}]})", small, &error));
    CHECK(small.weather == WeatherType::Snow && small.weatherVolumes[0].weather.fog == WeatherPreset(WeatherType::Fog).fog);
}

void TestWater() {
    // Waves: bounded by the amplitude sum, normals tilt with slope.
    const auto waves = WindWaves({8, 0}, 1.0f, WaterType::Lake);
    CHECK(waves.size() == 4);
    float ampSum = 0;
    for (const auto& w : waves) ampSum += w.amplitude;
    float maxH = 0;
    bool tilted = false;
    for (float x = 0; x < 20; x += 0.37f) {
        glm::vec3 n;
        const float h = GerstnerHeight(waves, {x, 3.0f}, 1.5f, &n);
        maxH = std::max(maxH, std::fabs(h));
        if (n.y < 0.999f) tilted = true;
    }
    CHECK(maxH <= ampSum + 1e-4f && maxH > 0.0f && tilted);
    CHECK(WindWaves({20, 0}, 1, WaterType::Ocean)[0].amplitude > WindWaves({5, 0}, 1, WaterType::Ocean)[0].amplitude);

    PhysicsWorld physics;
    physics.Init(1024, 1);
    BodyDesc ground;
    ground.position = {0, -4.5f, 0};
    ground.halfExtents = {50, 0.5f, 50};
    physics.CreateBody(ground);
    EnvironmentConfig cfg;
    cfg.clock.timeScale = 1.0f;
    WaterBodyDesc pond;
    pond.min = {-20, -20};
    pond.max = {20, 20};
    pond.surfaceHeight = 0.0f;
    pond.bottomHeight = -4.0f;
    pond.waveScale = 0.2f;
    cfg.water.push_back(pond);
    EnvironmentSystem env;
    env.Init(&physics, cfg, 0);
    env.Update(0.01f, {});
    WaterSample s = env.SampleWater({0, -1, 0});
    CHECK(s.inside && s.depth > 0.8f && s.depth < 1.3f && s.body == 0);
    CHECK(!env.SampleWater({30, -1, 0}).inside);
    CHECK(env.SampleSurface({0, 0, 0}).material == env.FindMaterial("water"));

    // A wooden crate (half density of water) floats; a steel block sinks.
    BodyDesc crate;
    crate.motion = MotionType::Dynamic;
    crate.layer = ObjectLayer::DynamicProp;
    crate.position = {0, 3, 0};
    crate.halfExtents = {0.5f, 0.5f, 0.5f};
    crate.mass = 500.0f;
    crate.userData = 77;
    const BodyHandle floater = physics.CreateBody(crate);
    crate.position = {5, 3, 0};
    crate.mass = 7800.0f;
    crate.userData = 78;
    const BodyHandle sinker = physics.CreateBody(crate);
    WaterPhysics water;
    bool entered = false;
    for (int i = 0; i < 600; ++i) {
        env.Update(1.0f / 60.0f, {});
        water.Step(physics, env, 1.0f / 60.0f);
        physics.Step(1.0f / 60.0f);
        for (const WaterEvent& e : water.TakeEvents()) if (e.userData == 77 && e.entered) { entered = true; CHECK(e.speed > 2.0f); }
    }
    glm::vec3 p;
    glm::quat q;
    physics.GetBodyTransform(floater, p, q);
    CHECK(entered);
    CHECK(p.y > -0.45f && p.y < 0.35f);                        // floating about half submerged
    CHECK(water.InWater(77));
    physics.GetBodyTransform(sinker, p, q);
    CHECK(p.y < -3.0f);                                        // on the bottom
    // Characters: entry / exit through TrackPoint.
    water.TrackPoint(5, {0, 1.0f, 10}, 0.0f, env);
    water.TrackPoint(5, {0, -0.5f, 10}, -3.0f, env);
    water.TrackPoint(5, {0, 1.0f, 10}, 2.0f, env);
    const auto events = water.TakeEvents();
    int ins = 0, outs = 0;
    for (const auto& e : events) if (e.userData == 5) (e.entered ? ins : outs)++;
    CHECK(ins == 1 && outs == 1);

    // Rain raises the pond (bounded), dry weather lowers it again.
    env.SetWeather(WeatherType::HeavyRain, 0.0f);
    env.AdvanceGameTime(3.0 * 3600.0, {});
    const float risen = env.WaterLevel(0);
    CHECK(risen > 0.1f && risen <= pond.maxRise + 1e-4f);
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.SetTimeOfDay(10.0);
    env.AdvanceGameTime(8.0 * 3600.0, {});
    CHECK(env.WaterLevel(0) < risen);
}

void TestVegetation() {
    World w;
    EnvironmentConfig cfg;
    cfg.quality = EnvironmentQuality::Low;
    cfg.vegetationAreas.push_back({"tree", {-20, 30}, {20, 60}, 3.0f, true});
    EnvironmentSystem env;
    env.Init(&w.physics, cfg, 0);
    w.Bind(env);
    env.ConfigChanged();
    for (int i = 0; i < 40; ++i) env.Update(0.05f, {});
    std::vector<VegetationInstance> v;
    env.CollectVegetation({40, 0, 0}, 15.0f, v);
    size_t grass = 0;
    bool onPatch = true;
    for (const auto& i : v) {
        if (env.VegetationLayers()[i.layer].kind == VegetationKind::Grass) ++grass;
        if (env.VegetationLayers()[i.layer].kind == VegetationKind::Grass && (i.position.x < 29.9f || i.position.x > 50.1f)) onPatch = false;
    }
    CHECK(grass > 300);                                        // ~3 clumps/m^2 x 0.35 (low) on 400 m^2
    CHECK(onPatch);                                            // never on the asphalt
    v.clear();
    env.CollectVegetation({0, 0, 0}, 10.0f, v);
    CHECK(v.empty());
    v.clear();
    env.CollectVegetation({0, 0, 45}, 30.0f, v);
    size_t trees = 0;
    for (const auto& i : v) if (env.VegetationLayers()[i.layer].kind == VegetationKind::Tree) ++trees;
    CHECK(trees >= 6 && trees <= 80);                          // 1.2 per 100 m^2 x 3 over 1200 m^2
    std::vector<EnvironmentSystem::TreeBody> added;
    std::vector<uint64_t> removed;
    env.TakeTreeBodyChanges(added, removed);
    CHECK(added.size() >= trees);
    CHECK(env.Stats().vegetationInstances > 0);
    // Deterministic: a second system places the same instances.
    EnvironmentSystem env2;
    env2.Init(&w.physics, cfg, 0);
    w.Bind(env2);
    env2.ConfigChanged();
    for (int i = 0; i < 40; ++i) env2.Update(0.05f, {});
    std::vector<VegetationInstance> v2, v1;
    env.CollectVegetation({40, 0, 0}, 5.0f, v1);
    env2.CollectVegetation({40, 0, 0}, 5.0f, v2);
    CHECK(v1.size() == v2.size() && !v1.empty() && v1[0].position == v2[0].position);
}

// Sector streaming: the geometry under a cell goes away and comes back; the cell's water stays.
void TestSectorReload() {
    PhysicsWorld physics;
    physics.Init(4096, 1);
    BodyDesc base;
    base.position = {0, -10.5f, 0};
    base.halfExtents = {400, 0.5f, 400};
    physics.CreateBody(base);                                   // deep bedrock
    BodyDesc slab;
    slab.position = {0, -0.5f, 0};
    slab.halfExtents = {48, 0.5f, 48};
    slab.userData = 1;
    BodyHandle sector = physics.CreateBody(slab);
    EnvironmentConfig cfg;
    cfg.clock.timeScale = 1.0f;
    cfg.clock.timeOfDay = 20.0;                                 // evening: slow drying
    cfg.quality = EnvironmentQuality::Low;
    EnvironmentSystem env;
    env.Init(&physics, cfg, 0);
    const SurfaceId asphalt = env.FindMaterial("asphalt");
    env.SetSurfaceLookup([&](uint64_t u) { return u == 1 ? asphalt : kNoSurface; });
    env.ConfigChanged();
    for (int i = 0; i < 60; ++i) env.Update(0.05f, {});
    env.SetWeather(WeatherType::Rain, 0.0f);
    env.AdvanceGameTime(1800.0, {});
    const float before = env.SampleSurface({5, 0.1f, 5}).water;
    CHECK(before > 0.5f);
    physics.DestroyBody(sector);                                // unload
    env.SetWeather(WeatherType::Clear, 0.0f);
    for (int i = 0; i < 60; ++i) env.Update(0.05f, {});
    CHECK(env.SampleSurface({5, 0.1f, 5}).topHeight < -9.0f);   // only bedrock now
    sector = physics.CreateBody(slab);                          // reload
    for (int i = 0; i < 60; ++i) env.Update(0.05f, {});
    const SurfaceSample after = env.SampleSurface({5, 0.1f, 5});
    CHECK_NEAR(after.topHeight, 0.0, 0.01);
    CHECK(after.material == asphalt);
    CHECK(after.water > before * 0.8f);                         // a few minutes of evening drying only
}

// Long run: a month of accelerated time with changing weather stays finite and bounded.
void TestLongRun() {
    World w;
    EnvironmentConfig cfg;
    cfg.quality = EnvironmentQuality::Low;
    cfg.autoWeather = true;
    cfg.autoWeatherMinutes = 90.0f;
    EnvironmentSystem env;
    env.Init(&w.physics, cfg, 2);
    w.Bind(env);
    env.ConfigChanged();
    bool finite = true;
    float maxWater = 0, maxSnow = 0;
    int weatherChanges = 0;
    WeatherType last = env.State().targetWeather;
    for (int day = 0; day < 30; ++day) {
        // Alternate between two places so chunks go dormant and catch up.
        env.AdvanceGameTime(86400.0, day % 2 ? glm::vec3(3000, 0, 0) : glm::vec3(0.0f));
        const SurfaceSample s = env.SampleSurface({0, 0.1f, 0});
        finite = finite && std::isfinite(s.water) && std::isfinite(s.snow) && std::isfinite(s.temperature) && std::isfinite(env.State().airTemperature);
        maxWater = std::max(maxWater, s.water);
        maxSnow = std::max(maxSnow, s.snow);
        if (env.State().targetWeather != last) { ++weatherChanges; last = env.State().targetWeather; }
    }
    CHECK(finite);
    CHECK(maxWater < 20.0f);                                    // capacity-limited
    CHECK(env.State().dayOfYear == (172 + 30 - 1) % 365 + 1);
    CHECK(weatherChanges >= 5);
    CHECK(env.Stats().chunks < 600);                            // bounded: dry far chunks are forgotten
    CHECK(env.Stats().historyEntries <= 7 * 24 * 12 + 1);
    // Rapid changes: a new weather every frame never produces a jump.
    float prevCloud = env.State().weather.cloudCover;
    float maxJump = 0;
    for (int i = 0; i < 200; ++i) {
        env.SetWeather(static_cast<WeatherType>(i % static_cast<int>(WeatherType::Count)), 30.0f);
        env.Update(0.05f, {});
        maxJump = std::max(maxJump, std::fabs(env.State().weather.cloudCover - prevCloud));
        prevCloud = env.State().weather.cloudCover;
    }
    CHECK(maxJump < 0.2f);
}

void TestPerformance() {
    World w;
    EnvironmentConfig cfg;
    cfg.quality = EnvironmentQuality::High;
    cfg.clock.timeScale = 60.0f;
    cfg.weather = WeatherType::Rain;
    EnvironmentSystem env;
    env.Init(&w.physics, cfg, -1);
    w.Bind(env);
    env.ConfigChanged();
    for (int i = 0; i < 120; ++i) env.Update(1.0f / 60.0f, {}); // sample everything
    double total = 0, peak = 0;
    for (int i = 0; i < 300; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        env.Update(1.0f / 60.0f, glm::vec3(i * 0.5f, 0, 0));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        total += ms;
        peak = std::max(peak, ms);
    }
    const EnvironmentStats st = env.Stats();
    std::printf("  environment update: avg %.3f ms, peak %.3f ms, %zu chunks (%zu active), %zu vegetation instances\n", total / 300, peak,
                st.chunks, st.activeChunks, st.vegetationInstances);
    CHECK(total / 300 < 4.0);
}

// Every control of the Environment panel is an action of tools/EnvironmentActions: exercise each one with
// valid input, out-of-range input (clamped), invalid input (refused, nothing changed), and persistence.
void TestPanelActions() {
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    EnvironmentConfig cfg;
    EnvironmentSystem env;
    CHECK(env.Init(nullptr, cfg, 0));
    int notified = 0, audioNotified = 0;
    EnvironmentActions act(env, [&](bool audio) { ++notified; audioNotified += audio ? 1 : 0; });
    const glm::vec3 at(10.0f, 1.0f, -5.0f);

    // Time.
    CHECK(act.SetTimeOfDay(26.0) && std::fabs(env.State().timeOfDay - 2.0) < 1e-9);
    CHECK(!act.SetTimeOfDay(std::numeric_limits<double>::infinity()) && std::fabs(env.State().timeOfDay - 2.0) < 1e-9);
    CHECK(act.SetTimeScale(1e9f) && env.Config().clock.timeScale == 3600.0f);
    CHECK(act.SetTimeScale(-5.0f) && env.Config().clock.timeScale == 0.0f);
    CHECK(!act.SetTimeScale(kNaN) && env.Config().clock.timeScale == 0.0f);
    CHECK(act.SetPaused(true) && env.Config().clock.paused);
    CHECK(act.SetPaused(false) && !env.Config().clock.paused);
    CHECK(act.SetDayOfYear(1000) && env.State().dayOfYear == 365);
    CHECK(act.SetDayOfYear(-4) && env.State().dayOfYear == 1);
    CHECK(act.SetLatitude(200.0f) && env.Config().climate.latitude == 66.0f);
    CHECK(!act.SetLatitude(kNaN) && env.Config().climate.latitude == 66.0f);
    CHECK(act.SetMeanTemperature(-90.0f) && env.Config().climate.meanTemperature == -25.0f);

    // Weather.
    CHECK(act.ApplyWeatherPreset(3, 0.0f));
    env.Update(0.1f, {});
    CHECK(env.State().targetWeather == WeatherType::Rain);
    CHECK(!act.ApplyWeatherPreset(8, 0.0f) && !act.ApplyWeatherPreset(-1, 0.0f) && !act.ApplyWeatherPreset(0, kNaN));
    CHECK(env.State().targetWeather == WeatherType::Rain);
    CHECK(act.SetAutomaticWeather(true) && env.Config().autoWeather);
    CHECK(act.SetAutomaticWeather(false) && !env.Config().autoWeather);
    WeatherState w = WeatherPreset(WeatherType::Clear);
    w.cloudCover = 5.0f; w.precipitation = 1000.0f; w.windSpeed = -3.0f; w.humidity = 0.5f;
    CHECK(act.ApplyCustomWeather(w, 0.0f));
    env.Update(0.1f, {});
    CHECK(env.State().weather.cloudCover <= 1.0f && env.State().weather.precipitation <= 40.0f && env.State().weather.windSpeed >= 0.0f);
    w.fog = kNaN;
    CHECK(!act.ApplyCustomWeather(w, 0.0f));
    CHECK(act.TriggerLightning(at) && !act.TriggerLightning({kNaN, 0, 0}));

    // Atmosphere and quality.
    CHECK(act.SetHaze(100.0f) && env.Config().haze == 6.0f && act.SetHaze(0.0f) && env.Config().haze == 0.1f && !act.SetHaze(kNaN));
    CHECK(act.SetSunIntensity(9.0f) && env.Config().sunIntensity == 3.0f);
    CHECK(act.SetNightBrightness(-1.0f) && env.Config().nightBrightness == 0.0f);
    CHECK(act.SetQuality(0) && env.Config().quality == EnvironmentQuality::Low);
    CHECK(act.SetQuality(3) && env.Config().quality == EnvironmentQuality::Ultra);
    CHECK(!act.SetQuality(4) && !act.SetQuality(-1) && env.Config().quality == EnvironmentQuality::Ultra);
    CHECK(act.SetAutomaticGrass(false) && !env.Config().autoGrass);

    // Water.
    const size_t waterBefore = env.Config().water.size();
    const ActionResult lake = act.AddLake(at, {12.0f, 2.0f, 12.0f});
    CHECK(lake && env.Config().water.size() == waterBefore + 1 && audioNotified > 0);
    const WaterBodyDesc& body = env.Config().water[static_cast<size_t>(lake.index)];
    CHECK_NEAR(body.max.x - body.min.x, 12.0, 1e-4);
    CHECK_NEAR(body.surfaceHeight - body.bottomHeight, 2.0, 1e-4);
    CHECK(!act.AddLake({kNaN, 0, 0}, {1, 1, 1}) && env.Config().water.size() == waterBefore + 1);
    CHECK(act.AddLake(at, {-5.0f, 0.0f, 99999.0f}) && env.Config().water.back().max.y - env.Config().water.back().min.y <= 500.001f);
    CHECK(act.EditWater(lake.index, 3.0f, 99.0f, {50.0f, -50.0f}, 5.0f, {-1.0f, 2.0f, 3.0f}, 9.0f));
    const WaterBodyDesc& edited = env.Config().water[static_cast<size_t>(lake.index)];
    CHECK(edited.surfaceHeight == 3.0f && edited.waveScale == 4.0f && edited.flow == glm::vec2(5.0f, -5.0f) && edited.turbidity == 1.0f);
    CHECK(edited.absorption == glm::vec3(0.0f, 2.0f, 3.0f) && edited.ior == 2.5f);
    CHECK(!act.EditWater(99, 0, 0, {}, 0, {}, 1.3f) && !act.EditWater(lake.index, kNaN, 0, {}, 0, {}, 1.3f));
    CHECK(act.RemoveWater(lake.index) && env.Config().water.size() == waterBefore + 1 && !act.RemoveWater(-1) && !act.RemoveWater(1000));
    CHECK(act.RemoveWater(static_cast<int>(env.Config().water.size()) - 1) && env.Config().water.size() == waterBefore);

    // Vegetation.
    const int layers = static_cast<int>(env.VegetationLayers().size());
    CHECK(layers > 0);
    const size_t areasBefore = env.Config().vegetationAreas.size();
    CHECK(act.PlantArea(0, at, 20.0f, 1.0f) && env.Config().vegetationAreas.size() == areasBefore + 1);
    CHECK(act.PlantArea(0, at, 1e9f, 99.0f) && env.Config().vegetationAreas.back().max.x - env.Config().vegetationAreas.back().min.x <= 200.001f);
    CHECK(env.Config().vegetationAreas.back().densityScale == 5.0f);
    CHECK(!act.PlantArea(layers, at, 20.0f, 1.0f) && !act.PlantArea(-1, at, 20.0f, 1.0f) && !act.PlantArea(0, at, kNaN, 1.0f));
    CHECK(env.Config().vegetationAreas.size() == areasBefore + 2);
    CHECK(act.RemoveVegetationArea(static_cast<int>(areasBefore)) && env.Config().vegetationAreas.size() == areasBefore + 1);
    CHECK(!act.RemoveVegetationArea(1000) && act.RemoveVegetationArea(static_cast<int>(areasBefore)) && env.Config().vegetationAreas.size() == areasBefore);
    env.Config().vegetationLayers.push_back(VegetationLayer{}); // the panel edits the config's own layers
    CHECK(act.SetVegetationColor(0, {5.0f, -1.0f, 0.5f}) && env.Config().vegetationLayers[0].color == glm::vec3(1.0f, 0.0f, 0.5f));
    CHECK(!act.SetVegetationColor(1000, {0, 0, 0}) && !act.SetVegetationColor(0, {kNaN, 0, 0}));

    // Sounds and acoustic zones.
    const int audioBefore = audioNotified;
    const size_t soundsBefore = env.Config().sounds.size(), zonesBefore = env.Config().acousticZones.size();
    for (int i = 0; i < kPanelSoundCount; ++i) CHECK(act.PlaceSound(i, at, 1.0f, 40.0f));
    CHECK(env.Config().sounds.size() == soundsBefore + kPanelSoundCount && audioNotified > audioBefore);
    CHECK(!act.PlaceSound(kPanelSoundCount, at, 1.0f, 40.0f) && !act.PlaceSound(0, at, kNaN, 40.0f));
    CHECK(act.PlaceSound(0, at, 99.0f, 1e9f) && env.Config().sounds.back().volume == 2.0f && env.Config().sounds.back().maxDistance == 200.0f);
    CHECK(env.Config().sounds[soundsBefore].file == "mage://radio_loop");
    CHECK(act.RemoveSound(static_cast<int>(soundsBefore)) && !act.RemoveSound(100000));
    for (int i = 0; i < kPanelReverbCount; ++i) CHECK(act.AddAcousticZone(i, at, {8, 4, 8}) && env.Config().acousticZones.back().preset == PanelChoices::Reverb()[i]);
    CHECK(!act.AddAcousticZone(kPanelReverbCount, at, {8, 4, 8}) && !act.AddAcousticZone(0, at, {kNaN, 4, 8}));
    CHECK(env.Config().acousticZones.size() == zonesBefore + kPanelReverbCount);
    CHECK(act.RemoveAcousticZone(static_cast<int>(zonesBefore)) && !act.RemoveAcousticZone(-3));

    // Volumes and particles.
    CHECK(act.AddFogVolume(at) && act.AddSnowVolume(at) && !act.AddFogVolume({kNaN, 0, 0}) && !act.AddSnowVolume({0, kNaN, 0}));
    const int fog = static_cast<int>(env.Config().fogVolumes.size()) - 1, snow = static_cast<int>(env.Config().weatherVolumes.size()) - 1;
    CHECK(act.SetFogDensity(fog, 5.0f) && env.Config().fogVolumes[static_cast<size_t>(fog)].density == 0.3f && !act.SetFogDensity(fog, kNaN) && !act.SetFogDensity(99, 0.1f));
    CHECK(act.RemoveFogVolume(fog) && !act.RemoveFogVolume(fog) && act.RemoveWeatherVolume(snow) && !act.RemoveWeatherVolume(snow));
    for (int k = 0; k < kPanelParticleCount; ++k) CHECK(act.AddParticleEmitter(k, at, 20.0f) && static_cast<int>(env.Config().particles.back().kind) == k);
    CHECK(env.Config().particles.back().rate == 20.0f);
    CHECK(act.AddParticleEmitter(3, at, 1e9f) && env.Config().particles.back().rate == 500.0f && env.Config().particles.back().emissive);
    CHECK(!act.AddParticleEmitter(7, at, 20.0f) && !act.AddParticleEmitter(-1, at, 20.0f) && !act.AddParticleEmitter(0, at, kNaN));
    const size_t particles = env.Config().particles.size();
    CHECK(act.RemoveParticleEmitter(0) && env.Config().particles.size() == particles - 1 && !act.RemoveParticleEmitter(1000));

    // Surface materials.
    SurfaceMaterial m = env.Materials()[0];
    m.porosity = 7.0f; m.frictionWet = 0.0f; m.puddleCapacity = 500.0f;
    CHECK(act.EditSurfaceMaterial(m));
    const SurfaceMaterial& stored = env.Materials()[static_cast<size_t>(env.FindMaterial(m.name))];
    CHECK(stored.porosity == 1.0f && stored.frictionWet == 0.05f && stored.puddleCapacity == 20.0f);
    SurfaceMaterial unknown = m;
    unknown.name = "unobtainium";
    CHECK(!act.EditSurfaceMaterial(unknown));
    m.filmCapacity = kNaN;
    CHECK(!act.EditSurfaceMaterial(m));

    // Persistence: save, change, load -> the saved state returns; invalid files are refused and change nothing.
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "mage_panel_actions";
    std::filesystem::create_directories(dir);
    const std::string file = (dir / "env.json").string();
    act.SetHaze(2.5f);
    act.SetQuality(1);
    CHECK(act.Save(file) && std::filesystem::exists(file));
    act.SetHaze(1.0f);
    act.SetQuality(3);
    CHECK(act.Load(file) && std::fabs(env.Config().haze - 2.5f) < 1e-4f && env.Config().quality == EnvironmentQuality::Medium);
    const float hazeBefore = env.Config().haze;
    CHECK(!act.Load((dir / "missing.json").string()) && env.Config().haze == hazeBefore);
    { std::ofstream bad(dir / "bad.json"); bad << "{ this is not json"; }
    CHECK(!act.Load((dir / "bad.json").string()) && env.Config().haze == hazeBefore);
    { std::ofstream odd(dir / "odd.json"); odd << R"({"haze": "loud", "quality": 99, "water": 5})"; }
    const bool oddLoaded = act.Load((dir / "odd.json").string()).ok; // wrong types: either refused, or loaded with defaults - never a crash
    CHECK(oddLoaded || env.Config().haze == hazeBefore);
    CHECK(!act.Save("") && !act.Load(""));
    // Items owned by loaded sectors survive a load.
    WaterBodyDesc owned;
    owned.name = "sector:test";
    env.AddWater(owned);
    CHECK(act.Load(file));
    bool kept = false;
    for (const auto& b : env.Config().water) kept |= b.name == "sector:test";
    CHECK(kept);
    CHECK(notified > 50);
    std::filesystem::remove_all(dir);
    std::printf("  panel actions: %d notifications\n", notified);
}

int main() {
    TestSunAndClock();
    TestWeather();
    TestFriction();
    TestSurfaceField();
    TestSnow();
    TestSerialization();
    TestWater();
    TestVegetation();
    TestSectorReload();
    TestLongRun();
    TestPerformance();
    TestPanelActions();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
