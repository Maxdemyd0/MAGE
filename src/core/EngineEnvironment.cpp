// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Engine <-> environment glue: surfaces, tire grip, water physics, footsteps, environmental and
// entity audio, tree collision, and the per-frame renderer input.
#include "core/Engine.h"
#include "audio/AudioEngine.h"
#include "audio/SoundBank.h"
#include "core/Log.h"
#include "environment/EnvironmentAudio.h"
#include "environment/WaterPhysics.h"
#include "physics/PhysicsWorld.h"
#include "raytracing/PathTracer.h"
#include "renderer/EnvironmentRender.h"
#include "renderer/Renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace mage {

namespace {
float Smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

// ============================================================================ Setup
void Engine::InitEnvironment() {
    m_envRender = std::make_unique<EnvRenderSettings>();
    m_water = std::make_unique<WaterPhysics>();
    m_environment = std::make_unique<EnvironmentSystem>();
    m_envAudio = std::make_unique<EnvironmentAudio>();

    EnvironmentConfig cfg;
    std::filesystem::path file = m_config.environmentFile;
    std::error_code ec;
    if (!file.empty() && file.is_relative() && !std::filesystem::exists(file, ec)) file = m_assetDirectory / file;
    if (file.empty() && std::filesystem::exists(m_assetDirectory / "environment" / "default.json", ec)) file = m_assetDirectory / "environment" / "default.json";
    if (!file.empty()) {
        std::string error;
        const auto u8 = file.u8string();
        if (!LoadEnvironmentConfig(std::string(u8.begin(), u8.end()), cfg, &error)) Log::Error("Environment file '{}': {}", file.string(), error);
        else Log::Info("Environment configuration: {}", file.string());
    }
    if (!m_config.enableEnvironment) {
        m_environment->Init(nullptr, cfg, 0); // materials and queries only
        return;
    }
    m_environment->Init(m_physics.get(), cfg);
    m_environment->SetSurfaceLookup([this](uint64_t u) { return SurfaceOf(u); });

    // Tire grip from the surface under each wheel (runs inside the physics step: read-only queries).
    m_physics->SetSurfaceFriction([this](uint64_t user, const glm::vec3& p) {
        const SurfaceSample s = m_environment->SampleSurface(p + glm::vec3(0.0f, 0.05f, 0.0f));
        SurfaceId mat = SurfaceOf(user);
        if (mat == kNoSurface) mat = s.valid ? s.material : kNoSurface;
        const bool open = s.exposed || !s.valid;
        return m_environment->Friction(mat, open ? s.wetness : 0.0f, open ? s.puddle : 0.0f, open ? s.snow : 0.0f, s.temperature);
    });

    if (m_audio->Ready()) {
        m_audio->SetAssetDirectory(m_assetDirectory);
        const int n = RegisterBuiltinSounds(*m_audio);
        m_audio->maxRealVoices = static_cast<uint32_t>(m_environment->Quality().audioVoices);
        Log::Info("Audio: {} built-in sounds, {} voices", n, m_audio->maxRealVoices);
        // Occlusion: count what lies between listener and source; each wall passes its material's
        // transmission and dulls the sound. Paths around the obstacle (over, left, right) let some through.
        m_audio->SetOcclusionQuery([this](const glm::vec3& listener, const glm::vec3& source) {
            auto through = [&](const glm::vec3& a, const glm::vec3& b, float& gain, float& lp) {
                glm::vec3 d = b - a;
                float remaining = glm::length(d);
                if (remaining < 0.3f) return true;
                d /= remaining;
                glm::vec3 from = a;
                bool clear = true;
                for (int hop = 0; hop < 4 && remaining > 0.6f; ++hop) {
                    RaycastHit hit;
                    if (!m_physics->Raycast(from, d, remaining - 0.5f, hit)) break;
                    const Entity e = static_cast<Entity>(hit.userData);
                    const bool moving = !(hit.userData & kVegetationBodyTag) && (m_registry.Has<CharacterComponent>(e) || m_registry.Has<VehicleComponent>(e));
                    if (!moving) {
                        const SurfaceMaterial& m = m_environment->Material(SurfaceOf(hit.userData));
                        gain *= (hit.userData & kVegetationBodyTag) ? 0.85f : m.soundTransmission;
                        lp = std::min(lp, 20000.0f * (0.05f + 0.25f * (1.0f - m.soundAbsorptionHigh)) + 300.0f);
                        clear = false;
                    }
                    const float step = hit.distance + 0.35f; // through the wall
                    from += d * step;
                    remaining -= step;
                }
                return clear;
            };
            float gain = 1.0f, lp = 20000.0f;
            if (through(listener, source, gain, lp)) return OcclusionResult{};
            // Diffraction: try going over or around.
            const glm::vec3 dir = glm::normalize(source - listener);
            const glm::vec3 side = glm::normalize(glm::cross(dir, glm::vec3(0, 1, 0)) + glm::vec3(1e-4f));
            const glm::vec3 corners[3] = {source + glm::vec3(0, 3.0f, 0), source + side * 3.0f, source - side * 3.0f};
            int open = 0;
            for (const glm::vec3& c : corners) {
                float g = 1.0f, l = 20000.0f;
                if (through(listener, c, g, l) && through(c, source, g, l)) ++open;
            }
            if (open) { gain = std::max(gain, 0.18f * static_cast<float>(open)); lp = std::max(lp, 1500.0f + 800.0f * static_cast<float>(open)); }
            return OcclusionResult{gain, lp};
        });
    }
    m_envAudio->Init(*m_audio, *m_environment);
    // "auto" acoustic zones: reverb measured from the materials around the zone's centre.
    m_envAudio->SetZoneMeasure([this](const glm::vec3& center, const glm::vec3& half) {
        const glm::vec3 dirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        float absLow = 0.0f, absHigh = 0.0f, hits = 0.0f, extent = 0.0f;
        for (const glm::vec3& d : dirs) {
            RaycastHit hit;
            const float reach = glm::dot(glm::abs(d), half) * 1.3f + 1.0f;
            if (m_physics->Raycast(center, d, reach, hit)) {
                const SurfaceMaterial& m = m_environment->Material(SurfaceOf(hit.userData));
                absLow += m.soundAbsorptionLow;
                absHigh += m.soundAbsorptionHigh;
                hits += 1.0f;
                extent += hit.distance;
            } else {
                absLow += 1.0f; // open side: the sound leaves
                absHigh += 1.0f;
                extent += reach;
            }
        }
        absLow /= 6.0f;
        absHigh /= 6.0f;
        ReverbParams p = ReverbPreset("room");
        p.roomSize = std::clamp(extent / 6.0f / 12.0f, 0.2f, 0.95f);
        p.damping = std::clamp(absHigh * 1.6f, 0.05f, 0.95f);
        p.wet = std::clamp(0.08f + 0.35f * (1.0f - absLow) * (hits / 6.0f), 0.05f, 0.45f);
        return p;
    });
}

bool Engine::LoadEnvironment(const std::filesystem::path& file) {
    EnvironmentConfig cfg;
    std::string error;
    const auto u8 = file.u8string();
    if (!LoadEnvironmentConfig(std::string(u8.begin(), u8.end()), cfg, &error)) {
        Log::Error("Environment file '{}': {}", file.string(), error);
        return false;
    }
    // Keep what the loaded sectors contributed.
    const EnvironmentConfig& old = m_environment->Config();
    auto sectorOwned = [](const std::string& n) { return n.rfind("sector:", 0) == 0; };
    for (const auto& w : old.water) if (sectorOwned(w.name)) cfg.water.push_back(w);
    for (const auto& f : old.fogVolumes) if (sectorOwned(f.name)) cfg.fogVolumes.push_back(f);
    for (const auto& s : old.sounds) if (sectorOwned(s.name)) cfg.sounds.push_back(s);
    for (const auto& z : old.acousticZones) if (sectorOwned(z.name)) cfg.acousticZones.push_back(z);
    for (const auto& p : old.particles) if (sectorOwned(p.name)) cfg.particles.push_back(p);
    m_environment->ApplyConfig(cfg);
    m_envAudio->ConfigChanged();
    m_audio->maxRealVoices = static_cast<uint32_t>(m_environment->Quality().audioVoices);
    return true;
}

uint8_t Engine::SurfaceOf(uint64_t user) const {
    if (user & kVegetationBodyTag) return m_environment ? m_environment->FindMaterial("wood") : kNoSurface;
    const Entity e = static_cast<Entity>(user);
    if (!m_registry.Valid(e)) return kNoSurface;
    if (const auto* s = m_registry.TryGet<SurfaceComponent>(e)) return s->material;
    if (m_environment) {
        if (m_registry.Has<VehicleComponent>(e)) return m_environment->FindMaterial("metal");
        if (m_registry.Has<CharacterComponent>(e)) return m_environment->FindMaterial("fabric");
    }
    return kNoSurface;
}

void Engine::AddParticleBurst(const ParticleBurst& burst) { if (m_pendingBursts.size() < 256) m_pendingBursts.push_back(burst); }

// ============================================================================ Fixed step
void Engine::EnvironmentFixedStep(float dt) {
    if (!m_config.enableEnvironment || !m_environment) return;
    MAGE_PROFILE_SCOPE(m_profiler, "Environment.Water");
    m_water->Step(*m_physics, *m_environment, dt);
    m_registry.Each<CharacterComponent>([&](Entity e, CharacterComponent& c) {
        if (c.character == InvalidCharacter) { c.waterDepth = 0.0f; return; }
        const WaterSample ws = m_environment->SampleWater(c.currPosition);
        c.waterDepth = ws.inside ? std::max(ws.surfaceHeight - c.currPosition.y, 0.0f) : 0.0f;
        m_water->TrackPoint(e, c.currPosition + glm::vec3(0.0f, 0.15f, 0.0f), c.velocity.y, *m_environment);
    });
}

// ============================================================================ Frame
void Engine::UpdateEnvironment(float dt) {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float realDt = std::min(std::chrono::duration<float>(now - last).count(), 0.25f);
    last = now;
    if (!m_config.enableEnvironment) {
        m_audio->Update(m_camera.position, m_camera.Forward());
        return;
    }
    glm::vec3 focus = m_camera.position;
    if (const auto* t = m_registry.TryGet<TransformComponent>(m_streamingFocus)) focus = t->position;
    m_environment->Update(dt, focus);
    SyncTreeBodies();
    ProcessFootsteps();

    // Water entries / exits: splash sound and spray.
    for (const WaterEvent& ev : m_water->TakeEvents()) {
        if (!ev.entered || ev.speed < 0.6f) continue;
        m_envAudio->PlaySplash(ev.position, ev.speed);
        ParticleBurst b;
        b.kind = ParticleKind::Splash;
        b.position = ev.position;
        b.velocity = glm::vec3(0.0f, std::min(ev.speed * 0.8f, 6.0f), 0.0f);
        b.count = static_cast<int>(std::clamp(ev.speed * 12.0f, 10.0f, 120.0f));
        AddParticleBurst(b);
    }

    // Listener: an entity with AudioListenerComponent, otherwise the camera.
    glm::vec3 listener = m_camera.position, forward = m_camera.Forward();
    m_registry.Each<AudioListenerComponent, TransformComponent>([&](Entity, AudioListenerComponent& l, TransformComponent& t) {
        listener = t.position + l.offset;
    });
    const glm::vec3 velocity = m_haveListener && realDt > 1e-4f ? (listener - m_lastListener) / realDt : glm::vec3(0.0f);
    m_lastListener = listener;
    m_haveListener = true;
    m_audio->SetListener(listener, forward, glm::vec3(0, 1, 0), glm::length(velocity) < 120.0f ? velocity : glm::vec3(0.0f));
    bool sheltered = false;
    {
        glm::vec3 from = listener + glm::vec3(0, 0.3f, 0);
        for (int hop = 0; hop < 3; ++hop) {
            RaycastHit hit;
            if (!m_physics->Raycast(from, glm::vec3(0, 1, 0), 40.0f, hit)) break;
            const Entity e = static_cast<Entity>(hit.userData);
            if ((hit.userData & kVegetationBodyTag) || m_registry.Has<CharacterComponent>(e) || m_registry.Has<VehicleComponent>(e)) { from = hit.point + glm::vec3(0, 0.05f, 0); continue; }
            sheltered = true;
            break;
        }
    }
    m_envAudio->Update(realDt, listener, sheltered);
    UpdateVehicleAudio();
    UpdateAudioSources(realDt);
    MAGE_PROFILE_SCOPE(m_profiler, "Audio.Update");
    m_audio->Update(realDt);
}

void Engine::SyncTreeBodies() {
    std::vector<EnvironmentSystem::TreeBody> added;
    std::vector<uint64_t> removed;
    m_environment->TakeTreeBodyChanges(added, removed);
    for (uint64_t key : removed) {
        auto it = m_treeBodies.find(key);
        if (it == m_treeBodies.end()) continue;
        m_physics->DestroyBody(it->second);
        m_treeBodies.erase(it);
    }
    for (const auto& t : added) {
        if (m_treeBodies.count(t.key)) continue;
        BodyDesc d;
        d.shape = ShapeType::Cylinder;
        d.halfExtents = glm::vec3(t.radius, t.height * 0.5f, 0.0f);
        d.position = t.position + glm::vec3(0.0f, t.height * 0.5f, 0.0f);
        d.userData = kVegetationBodyTag | (t.key & 0xFFFFFFFFFFull);
        m_treeBodies[t.key] = m_physics->CreateBody(d);
    }
}

void Engine::ProcessFootsteps() {
    for (FootstepEvent& f : m_pendingFootsteps) {
        RaycastHit hit;
        SurfaceId mat = kNoSurface;
        if (m_physics->Raycast(f.position + glm::vec3(0, 0.3f, 0), glm::vec3(0, -1, 0), 1.2f, hit)) mat = SurfaceOf(hit.userData);
        const SurfaceSample s = m_environment->SampleSurface(f.position + glm::vec3(0, 0.05f, 0));
        if (mat == kNoSurface) mat = s.valid ? s.material : kNoSurface;
        f.surface = m_environment->Material(mat).footsteps;
        if (s.exposed || !s.valid) { f.wetness = s.wetness; f.puddle = s.puddle; f.snow = s.snow; }
        const WaterSample w = m_environment->SampleWater(f.position);
        f.waterDepth = w.inside ? std::max(w.surfaceHeight - f.position.y, 0.0f) : 0.0f;
        m_envAudio->PlayFootstep(f);
        if (f.puddle > 1.0f || f.waterDepth > 0.05f) {
            ParticleBurst b;
            b.kind = ParticleKind::Splash;
            b.position = f.position + glm::vec3(0, 0.02f, 0);
            b.velocity = glm::vec3(0, 1.2f, 0);
            b.count = 6;
            b.size = 0.06f;
            AddParticleBurst(b);
        }
    }
    m_pendingFootsteps.clear();
}

void Engine::UpdateVehicleAudio() {
    m_registry.Each<VehicleComponent, TransformComponent>([&](Entity e, VehicleComponent& v, TransformComponent& t) {
        const VehicleTelemetry tel = m_physics->GetVehicleTelemetry(v.vehicle);
        VehicleAudioInput in;
        in.position = t.position;
        in.forward = t.rotation * glm::vec3(0, 0, 1);
        if (const auto* rb = m_registry.TryGet<RigidBodyComponent>(e)) in.velocity = m_physics->GetLinearVelocity(rb->body);
        in.rpm = tel.engineRPM;
        in.throttle = v.throttle;
        in.speedKmh = tel.speedKmh;
        in.wheelsInContact = tel.wheelsInContact;
        in.player = e == m_cameraTarget;
        glm::vec3 contact(0.0f);
        int contacts = 0;
        for (int i = 0; i < m_physics->GetWheelCount(v.vehicle); ++i) {
            const WheelState w = m_physics->GetWheelState(v.vehicle, i);
            if (!w.contact) continue;
            in.slip = std::max(in.slip, std::abs(w.lateralSlip) + std::abs(w.longitudinalSlip) * 0.5f);
            contact += w.point;
            ++contacts;
        }
        if (contacts) {
            const SurfaceSample s = m_environment->SampleSurface(contact / static_cast<float>(contacts) + glm::vec3(0, 0.05f, 0));
            if (s.exposed || !s.valid) { in.wetness = s.wetness; in.puddle = s.puddle; in.snow = s.snow; }
            // Spray from the rear wheels on wet roads.
            const float speed = tel.speedKmh / 3.6f;
            if (speed > 6.0f && (in.puddle > 0.5f || in.wetness > 0.7f) && (m_stats.frameIndex % 3 == 0)) {
                const glm::vec3 back = -in.forward;
                ParticleBurst b;
                b.kind = ParticleKind::Splash;
                b.position = contact / static_cast<float>(contacts) + back * (v.bodyHalfExtents.z * 0.6f) + glm::vec3(0, 0.15f, 0);
                b.velocity = back * speed * 0.25f + glm::vec3(0, 1.5f + speed * 0.05f, 0);
                b.count = static_cast<int>(std::clamp(speed * (0.4f + in.puddle * 0.2f), 3.0f, 30.0f));
                b.size = 0.07f;
                b.color = glm::vec4(0.75f, 0.78f, 0.8f, 0.45f);
                AddParticleBurst(b);
            }
        }
        m_envAudio->UpdateVehicle(e, in);
    });
}

void Engine::UpdateAudioSources(float) {
    m_registry.Each<AudioSourceComponent, TransformComponent>([&](Entity, AudioSourceComponent& a, TransformComponent& t) {
        const glm::vec3 p = t.position + t.rotation * a.offset;
        const glm::vec3 f = t.rotation * glm::vec3(0, 0, 1);
        if (!a.emitter && a.playing) {
            EmitterDesc d;
            d.file = a.file;
            d.bus = static_cast<AudioBus>(std::min<uint8_t>(a.bus, static_cast<uint8_t>(AudioBus::Count) - 1));
            d.volume = a.volume;
            d.pitch = a.pitch;
            d.loop = a.loop;
            d.spatial = a.spatial;
            d.occlusion = a.occlusion;
            d.outdoor = a.outdoor;
            d.priority = a.priority;
            d.position = p;
            d.forward = f;
            d.attenuation.minDistance = a.minDistance;
            d.attenuation.maxDistance = a.maxDistance;
            a.emitter = m_audio->CreateEmitter(d);
            if (!a.emitter) a.playing = false; // do not retry every frame
        }
        if (!a.emitter) return;
        if (!a.playing) { m_audio->DestroyEmitter(a.emitter); a.emitter = 0; return; }
        m_audio->SetEmitterTransform(a.emitter, p, f);
        m_audio->SetEmitterVolume(a.emitter, a.volume);
        m_audio->SetEmitterPitch(a.emitter, a.pitch);
        if (!a.loop && !m_audio->IsPlaying(a.emitter)) { m_audio->DestroyEmitter(a.emitter); a.emitter = 0; a.playing = false; }
    });
}

// ============================================================================ Rendering input
void Engine::SubmitEnvironment() {
    if (!m_config.enableEnvironment || !m_environment) { m_renderer->environment = nullptr; return; }
    MAGE_PROFILE_SCOPE(m_profiler, "Render.Environment");
    EnvRenderSettings& e = *m_envRender;
    m_environment->FillRenderSettings(e);
    e.realDt = static_cast<float>(m_stats.frameMs * 0.001);

    // Vegetation near the camera (refreshed when the camera moved or the instances changed).
    const float radius = std::max(m_environment->Quality().treeDistance, m_environment->Quality().grassDistance);
    if (glm::distance(m_vegetationCenter, m_camera.position) > 12.0f || e.vegetationVersion != m_vegetationVersion) {
        m_vegetationCache.clear();
        m_environment->CollectVegetation(m_camera.position, radius + 16.0f, m_vegetationCache);
        m_vegetationCenter = m_camera.position;
        m_vegetationVersion = e.vegetationVersion;
        ++e.vegetationVersion;
    }
    e.vegetation = &m_vegetationCache;
    e.vegetationVersion = m_vegetationVersion ^ static_cast<uint64_t>(std::hash<float>{}(m_vegetationCenter.x + m_vegetationCenter.z * 7.0f));

    const WaterSample w = m_environment->SampleWater(m_camera.position);
    e.underwater = w.inside && w.depth > 0.0f;
    e.underwaterDepth = w.depth;
    e.underwaterBody = w.body;
    e.bursts = std::move(m_pendingBursts);
    m_pendingBursts.clear();
    m_registry.Each<ParticleEmitterComponent, TransformComponent>([&](Entity, ParticleEmitterComponent& pc, TransformComponent& t) {
        if (!pc.enabled) return;
        ParticleEmitterDesc d;
        d.kind = static_cast<ParticleKind>(std::min<uint8_t>(pc.kind, 6));
        d.position = t.position + t.rotation * pc.offset;
        d.rate = pc.rate;
        d.lifetime = pc.lifetime;
        d.size = pc.size;
        d.velocity = t.rotation * pc.velocity;
        d.color = pc.color;
        d.gravity = d.kind == ParticleKind::Sparks ? 1.0f : d.kind == ParticleKind::Smoke || d.kind == ParticleKind::Steam ? -0.04f : 0.0f;
        d.emissive = d.kind == ParticleKind::Sparks;
        d.collide = d.kind == ParticleKind::Sparks || d.kind == ParticleKind::Splash;
        e.emitters.push_back(d);
    });
    e.debugField = drawEnvironmentDebug;
    m_renderer->environment = &e;

    // Raster lighting: the sun by day, the moon by night, lightning flashes.
    LightingSettings& L = m_renderer->lighting;
    const bool night = e.sunStrength < 0.01f;
    glm::vec3 light = night ? e.moonDirection : e.sunDirection;
    if (light.y < 0.02f) light = glm::normalize(glm::vec3(light.x, 0.02f, light.z));
    // Move the light in 0.05 degree steps: invisible, but the path tracer keeps accumulating in between.
    if (glm::dot(light, glm::normalize(L.sunDirection)) < std::cos(glm::radians(0.05f))) L.sunDirection = light;
    const glm::vec3 sunTint = e.sunColor / std::max({e.sunColor.r, e.sunColor.g, e.sunColor.b, 1e-3f});
    L.sunColor = night ? glm::vec3(0.62f, 0.72f, 1.0f) : glm::mix(glm::vec3(1.0f), sunTint, 0.85f) * glm::vec3(1.0f, 0.97f, 0.92f);
    L.sunIntensity = night ? 0.45f * e.moonStrength : 3.4f * e.sunStrength;
    L.skyZenith = e.skyZenith + glm::vec3(1.2f, 1.25f, 1.4f) * e.lightning;
    L.skyHorizon = e.skyHorizon + glm::vec3(1.0f, 1.05f, 1.2f) * e.lightning;
    L.groundColor = e.groundColor;
    L.ambientIntensity = e.ambient + 1.6f * e.lightning;
    L.shadows = L.sunIntensity > 0.01f;
    L.exposure += (e.exposure - L.exposure) * std::clamp(e.realDt * 2.0f, 0.0f, 1.0f); // eye adaptation
    L.fogDensity = e.fogDensity;

    // Path tracer: clouds dim the sun, rain and fog thicken the haze, the night sky follows the moon.
    if (PathTracer* pt = m_renderer->GetPathTracer()) {
        PathTracerSettings& s = pt->settings;
        s.sunIntensity = std::max(Smoothstep(-1.5f, 2.0f, e.sunElevation) > 0.0f ? e.sunStrength : 0.0f, 0.0f);
        const WeatherState& wx = m_environment->State().weather;
        s.hazeDensity = 30.0f * e.haze * (1.0f + 0.6f * e.rain) + 25.0f * wx.fog;
        s.nightSkyLuminance = 0.004f + 0.06f * e.moonStrength * e.nightBrightness + 6.0f * e.lightning;
    }

    if (drawEnvironmentDebug || drawAudioDebug) DrawEnvironmentDebug();
}

void Engine::DrawEnvironmentDebug() {
    Renderer& r = *m_renderer;
    if (drawEnvironmentDebug) {
        std::vector<glm::vec4> cells;
        m_environment->DebugCells(m_camera.target, 24.0f, cells);
        for (const glm::vec4& c : cells) {
            const float wet = std::fmod(c.w, 10.0f), snow = std::floor(c.w / 10.0f);
            const glm::vec3 color = snow > 0.0f ? glm::vec3(1.0f) : glm::mix(glm::vec3(0.6f, 0.45f, 0.2f), glm::vec3(0.1f, 0.4f, 1.0f), wet);
            r.DrawLine(glm::vec3(c.x - 0.4f, c.y + 0.05f, c.z), glm::vec3(c.x + 0.4f, c.y + 0.05f, c.z), color);
            r.DrawLine(glm::vec3(c.x, c.y + 0.05f, c.z), glm::vec3(c.x, c.y + 0.05f + wet * 0.6f + std::min(snow, 30.0f) * 0.03f, c.z), color);
        }
        const EnvironmentConfig& cfg = m_environment->Config();
        for (size_t i = 0; i < cfg.water.size(); ++i) {
            const float h = m_environment->WaterLevel(static_cast<int>(i));
            r.DrawWireBox({glm::vec3(cfg.water[i].min.x, cfg.water[i].bottomHeight, cfg.water[i].min.y), glm::vec3(cfg.water[i].max.x, h, cfg.water[i].max.y)}, {0.1f, 0.6f, 1.0f});
        }
        for (const FogVolume& f : cfg.fogVolumes) r.DrawWireBox({f.min, f.max}, {0.8f, 0.8f, 0.8f});
        for (const WeatherVolume& w : cfg.weatherVolumes) r.DrawWireBox({w.min, w.max}, {0.4f, 0.9f, 0.4f});
        for (const ParticleEmitterDesc& p : cfg.particles) r.DrawWireBox({p.position - p.areaHalfExtents, p.position + p.areaHalfExtents}, {1.0f, 0.6f, 0.1f});
    }
    if (drawAudioDebug) {
        for (const AudioEngine::DebugEmitter& d : m_audio->DebugEmitters()) {
            if (!d.spatial) continue;
            const glm::vec3 color = d.real ? glm::mix(glm::vec3(1.0f, 0.2f, 0.2f), glm::vec3(0.2f, 1.0f, 0.3f), d.occlusion) : glm::vec3(0.4f);
            const float s = 0.2f + std::min(d.audibility, 1.0f) * 0.8f;
            r.DrawLine(d.position - glm::vec3(s, 0, 0), d.position + glm::vec3(s, 0, 0), color);
            r.DrawLine(d.position - glm::vec3(0, s, 0), d.position + glm::vec3(0, s, 0), color);
            r.DrawLine(d.position - glm::vec3(0, 0, s), d.position + glm::vec3(0, 0, s), color);
            if (d.real && d.audibility > 0.01f && glm::distance(d.position, m_camera.position) < 80.0f) r.DrawLine(d.position, m_audio->ListenerPosition(), color * 0.35f);
        }
        for (const auto& [h, z] : m_audio->Zones()) r.DrawWireBox({z.min, z.max}, z.indoor ? glm::vec3(1.0f, 0.4f, 1.0f) : glm::vec3(0.4f, 1.0f, 1.0f));
    }
}

} // namespace mage
