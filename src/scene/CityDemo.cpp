// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/CityDemo.h"

#include "renderer/EnvironmentRender.h"
#include "audio/AudioEngine.h"
#include "renderer/Texture.h"
#include "scene/CityTextures.h"

#include "core/Engine.h"
#include "core/Log.h"
#include "core/Window.h"
#include "animation/AnimationSystem.h"
#include "audio/AudioEngine.h"
#include "environment/Environment.h"
#include "physics/PhysicsWorld.h"
#include "raytracing/PathTracer.h"
#include <chrono>
#include <fstream>
#include "renderer/Renderer.h"
#include "scene/SoakTest.h"
#include "scene/Testbed.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <unordered_map>

namespace mage {
using namespace city;

namespace {

// Per-agent render parts (children are independent entities; the sim entity owns them).
struct CityPartsComponent {
    struct Part {
        Entity entity = NullEntity;
        glm::vec3 pivot{0.0f};
        enum Role : uint8_t { Static, Wheel, WheelFront, LegL, LegR, ArmL, ArmR, Headlight, Brakelight, Umbrella } role = Static;
        glm::vec3 baseEmissive{0.0f};
    };
    std::vector<Part> parts;
    uint32_t body = 0xFFFFFFFFu;     // kinematic collision body (the player's car / character bump into the city's agents)
    float bodyLift = 0.7f;
};

struct MaterialParams { float metallic, roughness, clearcoat; bool shadows; };
// Which procedural texture a surface gets (-1: none). Warm walls are brick, the rest render/panels.
int TextureFor(MaterialClass material, const glm::vec3& colour) {
    switch (material) {
    case MaterialClass::Asphalt: return static_cast<int>(CityTexture::Asphalt);
    case MaterialClass::Concrete: return static_cast<int>(CityTexture::Pavement);
    case MaterialClass::Paint: return static_cast<int>(colour.r > colour.b * 1.35f && colour.r < 0.75f ? CityTexture::Brick : CityTexture::Plaster);
    case MaterialClass::Wood: return static_cast<int>(CityTexture::Wood);
    case MaterialClass::Sand: return static_cast<int>(CityTexture::Sand);
    default: return -1;
    }
}

MaterialParams ParamsFor(MaterialClass c) {
    switch (c) {
        case MaterialClass::Asphalt: return {0.0f, 0.93f, 0.0f, false};
        case MaterialClass::Concrete: return {0.0f, 0.85f, 0.0f, true};
        case MaterialClass::Marking: return {0.0f, 0.7f, 0.0f, false};
        case MaterialClass::Paint: return {0.0f, 0.72f, 0.0f, true};
        case MaterialClass::Glass: return {0.0f, 0.06f, 0.6f, false};
        case MaterialClass::Emissive: return {0.0f, 0.5f, 0.0f, false};
        case MaterialClass::Foliage: return {0.0f, 0.9f, 0.0f, true};
        case MaterialClass::Wood: return {0.0f, 0.8f, 0.0f, true};
        case MaterialClass::Water: return {0.0f, 0.04f, 0.8f, false};
        case MaterialClass::Sand: return {0.0f, 0.95f, 0.0f, false};
        case MaterialClass::Metal: return {0.7f, 0.4f, 0.0f, true};
        default: return {0.0f, 0.8f, 0.0f, true};
    }
}

constexpr float kEmissiveScale = 0.5f;   // radiance of "lit" city surfaces at night (engine emissive units)

glm::quat YawQuat(float yaw) { return glm::angleAxis(yaw, glm::vec3(0, 1, 0)); }
float QuatYaw(const glm::quat& q) {
    return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.y * q.y + q.x * q.x));
}

} // namespace

CityDemo::CityDemo() = default;
CityDemo::~CityDemo() { if (m_soakCsv) std::fclose(m_soakCsv); }

bool CityDemo::Prepare(Engine& engine, Testbed& testbed, const Options& options) {
    m_options = options;
    if (options.hideStats) m_showStats = false;
    m_soakNextRebuild = options.soakRebuildSeconds + 17.0; // staggered so that rebuild, mode change and renderer switch never share a frame
    m_mode = options.mode;
    namespace fs = std::filesystem;
    auto resolve = [&](const std::string& rel) {
        fs::path p(rel);
        if (p.is_absolute() && fs::exists(p)) return p;
        if (fs::exists(engine.AssetDirectory() / "assets" / p)) return engine.AssetDirectory() / "assets" / p;
        if (fs::exists(engine.AssetDirectory() / p)) return engine.AssetDirectory() / p;
#ifdef MAGE_SOURCE_DIR
        if (fs::exists(fs::path(MAGE_SOURCE_DIR) / "assets" / p)) return fs::path(MAGE_SOURCE_DIR) / "assets" / p;
#endif
        return p;
    };
    const std::string cityPath = resolve(options.cityFile).string();
    std::string err;
    if (!LoadCityDescFile(cityPath, m_desc, &err) || !LoadDistrictDescFile(cityPath, m_district, &err)) {
        Log::Error("City: cannot load '{}': {}", cityPath, err);
        return false;
    }
    if (!city::ShowcaseSequence::Load(resolve(options.showcaseFile).string(), m_showcase, &err))
        Log::Warn("City: showcase sequence unavailable: {}", err);
    // Player and car on Main Street (z = 190), mid-block, in the park-side lane; heading east.
    testbed.environmentDemo = true;
    testbed.nativePlayer = true;
    testbed.startOnFoot = !options.startInCar;
    testbed.customSpawn = true;
    testbed.spawnPosition = glm::vec3(130.0f, 0.75f, 193.0f);
    testbed.spawnYawDegrees = 90.0f;
    testbed.playerOffset = options.hasPlayerStart ? glm::vec3(options.playerStartX - 130.0f, 0.0f, options.playerStartZ - 193.0f) : glm::vec3(0.5f, 0.0f, 3.6f);
    return true;
}

bool CityDemo::Start(Engine& engine, Testbed& testbed) {
    m_hourSlider = static_cast<float>(m_options.startHour);
    m_rainSlider = m_options.rain;
    m_clockScale = m_options.clockScale;
    m_settingsVehicles = m_options.vehicles;
    m_settingsPeds = m_options.pedestrians;
    m_editor = std::make_unique<CityEditor>(m_desc);
    if (!BuildCity(engine, m_desc, m_district, false)) return false;
    m_started = true;
    m_driver.player = testbed.Player();
    if (auto* c = engine.GetRegistry().TryGet<CharacterComponent>(m_driver.player)) {
        c->physicalKnockdown = true;
        c->groundIK = true;
    }
    if (const auto* model = engine.GetRegistry().TryGet<ModelComponent>(m_driver.player)) m_pedRig = model->model;
    if (m_options.gameplayCheck) {
        float along = 0.0f;
        const auto& net = m_sim->Network();
        const LaneId lane = net.NearestLane({118.0f, 193.0f}, 10.0f, &along);
        if (lane == kNone) { Log::Error("[CityGameplayCheck] Fixture lane missing"); return false; }
        uint32_t fixture = kNone;
        for (float delta : {0.0f, -8.0f, 8.0f, -16.0f, 16.0f}) {
            if (along + delta < 5.0f || along + delta > net.Lanes()[lane].length - 15.0f) continue;
            fixture = m_sim->Traffic().SpawnAt(lane, along + delta, net.Lanes()[lane].toNode);
            if (fixture != kNone) break;
        }
        if (fixture == kNone) { Log::Error("[CityGameplayCheck] Fixture cannot reserve a lane"); return false; }
        m_gameplayCheckAi = fixture;
        auto& car = m_sim->Traffic().MutableVehicle(fixture);
        car.desiredFactor = 0.0f;
        m_world->StreamNow();
        m_gameplayCheckCar = m_world->EntityOf(MakePersistentId(AgentKind::Vehicle, fixture));
        if (m_gameplayCheckCar == NullEntity) return false;
        const glm::vec3 feet(car.pos.x + car.heading.y * 2.2f, 0.20f, car.pos.y - car.heading.x * 2.2f);
        if (!engine.SetCharacterEnabled(m_driver.player, true, feet)) { Log::Error("[CityGameplayCheck] Fixture feet obstructed"); return false; }
        m_gameplayCheckStage = 1;
    }
    m_driver.acquireTraffic = [this](Engine& e, size_t seat) { return AcquireTraffic(e, seat); };
    m_follow.controlFov = true;
    if (auto* car = engine.GetRegistry().TryGet<VehicleComponent>(testbed.Vehicle())) car->brake = 1.0f;
    if (m_options.startInCar) m_driver.BoardAtSpawn(engine, testbed.Vehicle());
    if (engine.EnvironmentEnabled()) {
        EnvironmentSystem& env = engine.GetEnvironment();
        env.SetTimeScale(1.0f);   // the city clock sets the hour every frame; 1x keeps weather transitions running
        env.SetAutoWeather(false);
        env.Config().nightBrightness = 4.0f;   // streets have no dynamic lights yet: brighter moonlit ambient
        env.ConfigChanged();
    }
    SetMode(engine, testbed, m_options.mode);
    m_modeTime = m_options.showcaseStart;
    if (m_options.openEditor) { m_showEditor = true; m_editorCamera = true; }
    return true;
}

// ------------------------------------------------------------------------------------------------ build

std::vector<CityDemo::Piece> CityDemo::Upload(Engine& engine, const CityMeshData& mesh, const std::string& name) {
    // Identical geometry (a rebuild of an unchanged chunk) reuses the meshes already uploaded: the mesh library
    // has no removal, so re-uploading every rebuild grew private memory by ~330 MB per rebuild (soak finding).
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&](const void* data, size_t bytes) {
        const unsigned char* b = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < bytes; ++i) { hash ^= b[i]; hash *= 1099511628211ull; }
    };
    mix(name.data(), name.size());
    mix(mesh.vertices.data(), mesh.vertices.size() * sizeof(mesh.vertices[0]));
    mix(mesh.indices.data(), mesh.indices.size() * sizeof(mesh.indices[0]));
    const int mat = static_cast<int>(mesh.material);
    mix(&mat, sizeof(mat));
    if (auto hit = m_uploadCache.find(hash); hit != m_uploadCache.end()) { ++m_uploadReuse; return hit->second; }
    struct Group { std::vector<uint32_t> tris; glm::vec3 sum{0.0f}; int n = 0; };
    std::unordered_map<uint32_t, Group> groups;
    auto quant = [](float c) { return static_cast<uint32_t>(std::clamp(c / 4.0f, 0.0f, 1.0f) * 31.0f + 0.5f); };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const glm::vec3 c = (mesh.vertices[mesh.indices[i]].color + mesh.vertices[mesh.indices[i + 1]].color + mesh.vertices[mesh.indices[i + 2]].color) / 3.0f;
        const uint32_t key = (quant(c.x) << 10) | (quant(c.y) << 5) | quant(c.z);
        Group& g = groups[key];
        g.tris.push_back(static_cast<uint32_t>(i));
        g.sum += c;
        ++g.n;
    }
    std::vector<Piece> out;
    std::vector<std::pair<uint32_t, Group*>> ordered;
    for (auto& kv : groups) ordered.push_back({kv.first, &kv.second});
    std::sort(ordered.begin(), ordered.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (auto& [key, g] : ordered) {
        MeshData md;
        std::unordered_map<uint32_t, uint32_t> remap;
        const int texture = TextureFor(mesh.material, g->sum / static_cast<float>(g->n));
        const float uvMetres = texture < 0 ? 1.0f : MakeCityTexture(static_cast<CityTexture>(texture), 8).metres;
        for (uint32_t t : g->tris)
            for (int k = 0; k < 3; ++k) {
                const uint32_t src = mesh.indices[t + k];
                auto it = remap.find(src);
                if (it == remap.end()) {
                    const CityVertex& v = mesh.vertices[src];
                    it = remap.emplace(src, static_cast<uint32_t>(md.vertices.size())).first;
                    md.vertices.push_back({v.pos, v.normal, v.uv / uvMetres});
                }
                md.indices.push_back(it->second);
            }
        Piece p;
        p.mesh = engine.GetRenderer().Meshes().Add(std::format("{}_{}", name, m_uploadCounter++), md);
        const glm::vec3 mean = g->sum / static_cast<float>(g->n);
        p.material = mesh.material;
        p.texture = texture;
        if (mesh.material == MaterialClass::Emissive) {
            p.albedo = glm::vec3(0.02f);
            p.emissive = mean * kEmissiveScale;
        } else {
            p.albedo = glm::clamp(mean, glm::vec3(0.0f), glm::vec3(1.0f));
        }
        out.push_back(p);
    }
    m_uploadCache.emplace(hash, out);
    return out;
}

void CityDemo::DestroyStatic(Engine& engine) {
    for (Entity e : m_static) engine.DestroyEntity(e);
    m_static.clear();
    for (const SignalLens& l : m_lenses) engine.DestroyEntity(l.entity);
    m_lenses.clear();
    m_emissiveStatic.clear();
    m_wetStatic.clear();
    m_detail.clear();
    m_detailCursor = m_detailHidden = 0;
    m_cityAudio.Shutdown(engine.GetAudio());
}

void CityDemo::CreateTextures(Engine& engine) {
    TextureLibrary& library = engine.GetRenderer().Textures();
    const char* names[] = {"asphalt", "pavement", "brick", "plaster", "wood", "sand"};
    for (int i = 0; i < static_cast<int>(CityTexture::Count); ++i) {
        const std::string base = std::format("city://{}", names[i]), normal = base + "_n";
        m_textures[i][0] = library.Find(base, true);
        m_textures[i][1] = library.Find(normal, false);
        if (m_textures[i][0] && m_textures[i][1]) continue;
        CityTextureImage img = MakeCityTexture(static_cast<CityTexture>(i));
        m_textures[i][0] = library.Add(base, img.size, img.size, std::move(img.baseColor), true);
        m_textures[i][1] = library.Add(normal, img.size, img.size, std::move(img.normal), false);
    }
}

void CityDemo::UpdateDetailLod(Engine& engine) {
    if (m_detail.empty()) return;
    Registry& reg = engine.GetRegistry();
    const glm::vec3 eye = engine.GetCamera().position;
    // A bounded number per frame keeps the cost flat; the whole list is revisited within a few frames.
    const size_t budget = std::min<size_t>(m_detail.size(), 192);
    for (size_t n = 0; n < budget; ++n) {
        const DetailItem& d = m_detail[m_detailCursor];
        m_detailCursor = (m_detailCursor + 1) % m_detail.size();
        MeshComponent* mc = reg.TryGet<MeshComponent>(d.entity);
        if (!mc) continue;
        const float distance = glm::distance(eye, glm::clamp(eye, d.min, d.max));
        const bool visible = distance < (mc->visible ? d.range + 20.0f : d.range);   // hysteresis
        if (visible == mc->visible) continue;
        mc->visible = visible;
        if (visible) --m_detailHidden; else ++m_detailHidden;
    }
}

void CityDemo::SpawnStatic(Engine& engine) {
    CreateTextures(engine);
    Registry& reg = engine.GetRegistry();
    size_t pieces = 0;
    for (const CityChunk& chunk : m_geometry.chunks) {
        for (const CityMeshData& m : chunk.meshes) {
            const MaterialParams mp = ParamsFor(m.material);
            for (const Piece& p : Upload(engine, m, std::format("city_c{}_{}_m{}", chunk.cx, chunk.cz, static_cast<int>(m.material)))) {
                SpawnDesc d;
                d.name = "CityGeometry";
                d.mesh = engine.GetRenderer().Meshes().Get(p.mesh)->name;
                d.albedo = p.albedo;
                d.emissive = p.emissive;
                d.metallic = mp.metallic;
                d.roughness = mp.roughness;
                d.clearcoat = mp.clearcoat;
                d.castShadows = mp.shadows;
                if (m.material == MaterialClass::Glass) d.transmission = 0.0f;
                if (m.material == MaterialClass::Asphalt) d.surface = "asphalt";
                else if (m.material == MaterialClass::Sand) d.surface = "gravel";   // closest built-in surface to beach sand
                const Entity e = engine.SpawnPrimitive(d);
                if (e == NullEntity) continue;
                m_static.push_back(e);
                const float range = m.material == MaterialClass::Marking ? 260.0f : m.material == MaterialClass::Wood ? 180.0f
                                  : m.material == MaterialClass::Metal ? 240.0f : m.material == MaterialClass::Foliage ? 450.0f : 0.0f;
                if (range > 0.0f && m_options.detailLod) m_detail.push_back({e, m.boundsMin, m.boundsMax, range});
                if (p.texture >= 0)
                    if (MeshComponent* mc = reg.TryGet<MeshComponent>(e)) {
                        mc->baseColorTexture = m_textures[p.texture][0];
                        mc->normalTexture = m_textures[p.texture][1];
                    }
                if (m.material == MaterialClass::Emissive) m_emissiveStatic.push_back({e, p.emissive});
                if (m.material == MaterialClass::Asphalt || m.material == MaterialClass::Marking ||
                    m.material == MaterialClass::Sand || m.material == MaterialClass::Concrete)
                    m_wetStatic.push_back({e, mp.roughness, p.albedo});
                ++pieces;
            }
        }
        for (const CityCollider& c : chunk.colliders) {
            if (c.kind == CityCollider::Kind::Water) continue;
            SpawnDesc d;
            d.name = "CityCollider";
            d.position = c.center;
            d.rotation = YawQuat(c.yaw);
            d.scale = c.halfExtents * 2.0f;
            d.physics = SpawnPhysics::Static;
            d.castShadows = false;
            const Entity e = engine.SpawnPrimitive(d);
            if (e == NullEntity) continue;
            if (auto* mc = reg.TryGet<MeshComponent>(e)) mc->visible = false;
            m_static.push_back(e);
        }
    }
    // Ground: a thick slab under everything (top at y = 0). Sand and sidewalks are visual only.
    SpawnDesc g;
    g.name = "CityGround";
    g.position = glm::vec3(m_district.groundSize * 0.5f - 100.0f, -1.0f, m_district.groundSize * 0.5f - 100.0f);
    g.scale = glm::vec3(m_district.groundSize * 2.4f, 2.0f, m_district.groundSize * 2.4f);
    g.physics = SpawnPhysics::Static;
    g.friction = 1.0f;
    g.surface = "asphalt";
    g.castShadows = false;
    if (const Entity e = engine.SpawnPrimitive(g); e != NullEntity) {
        if (auto* mc = reg.TryGet<MeshComponent>(e)) mc->visible = false;
        m_static.push_back(e);
    }
    Log::Info("City: {} render pieces, {} static entities ({} triangles, {} colliders)", pieces, m_static.size(), m_geometry.stats.triangles, m_geometry.stats.colliders);
}

void CityDemo::SpawnSignals(Engine& engine) {
    for (const CitySignalHead& h : m_geometry.signalHeads) {
        SpawnDesc d;
        d.name = "SignalLens";
        d.position = h.position;
        d.rotation = YawQuat(h.yaw);
        d.scale = glm::vec3(0.22f, 0.40f, 0.04f);
        d.albedo = glm::vec3(0.02f);
        d.castShadows = false;
        const Entity e = engine.SpawnPrimitive(d);
        if (e == NullEntity) continue;
        m_lenses.push_back({e, h.node, h.phase});
    }
}

bool CityDemo::BuildCity(Engine& engine, const CityDesc& desc, const DistrictDesc& district, bool keepCamera) {
    (void)keepCamera;
    if (m_world) m_world->UnloadEntities();
    m_world.reset();
    DestroyStatic(engine);
    m_vehicleModels.assign(16, {});
    m_pedModels.assign(24, {});
    m_vehicleModelBuilt.assign(16, false);
    m_pedModelBuilt.assign(24, false);

    RoadNetwork net;
    std::string err;
    if (!net.Build(desc, &err)) {
        Log::Error("City: road network invalid: {}", err);
        return false;
    }
    m_desc = desc;
    m_district = district;
    m_geometry = BuildCityGeometry(net, district);

    m_sim = std::make_unique<CitySim>();
    CitySimConfig cfg;
    cfg.seed = m_options.seed;
    cfg.startHour = m_hourSlider;
    cfg.timeScale = m_clockScale;
    if (!m_sim->Load(desc, cfg, &err)) {
        Log::Error("City: simulation load failed: {}", err);
        return false;
    }
    m_sim->Populate(m_settingsVehicles, m_settingsPeds);
    m_sim->SetWeather({m_rainSlider, 0.0f});

    CityWorldConfig wc;
    wc.groundY = 0.02f;
    m_world = std::make_unique<CityWorld>(*m_sim, engine.GetRegistry(), wc);
    Engine* ep = &engine;
    m_world->SetSpawnHook([this, ep](Registry&, Entity e, const CityAgentComponent& a) { AttachAgent(*ep, e, a); });
    m_world->SetDespawnHook([this, ep](Registry&, Entity e, const CityAgentComponent&) { DetachAgent(*ep, e); });
    SpawnStatic(engine);
    SpawnSignals(engine);
    if (m_cityAudio.Init(engine.GetAudio())) m_cityAudio.SetDowntown(engine.GetAudio(), district.downtownCenter, district.downtownRadius * 0.8f);
    if (m_options.vehicleLineup) SpawnLineup(engine);
    return true;
}

// ------------------------------------------------------------------------------------------------ agents

void CityDemo::SpawnLineup(Engine& engine) {
    auto spawnModel = [&](bool vehicle, uint32_t variant, glm::vec3 pos, float yaw) {
        const ModelAsset& asset = Model(engine, vehicle, variant);
        for (const PartAsset& pa : asset.parts)
            for (const Piece& piece : pa.pieces) {
                SpawnDesc d;
                d.name = "CityLineup";
                d.mesh = engine.GetRenderer().Meshes().Get(piece.mesh)->name;
                d.position = pos;
                d.rotation = YawQuat(yaw);
                d.albedo = piece.albedo;
                d.emissive = pa.name == "headlights" || pa.name == "brakelights" ? piece.emissive * 0.3f : piece.emissive;
                const MaterialParams mp = ParamsFor(piece.material);
                d.metallic = mp.metallic;
                d.roughness = mp.roughness;
                d.clearcoat = piece.material == MaterialClass::Paint && vehicle ? 0.5f : mp.clearcoat;
                if (const Entity e = engine.SpawnPrimitive(d); e != NullEntity) m_static.push_back(e);
            }
    };
    // cars parked across the junction apron east of the spawn, pedestrians in front of them
    for (uint32_t i = 0; i < 10; ++i) spawnModel(true, i * 7 + (i % 5), glm::vec3(12.0f + 9.0f * static_cast<float>(i % 5), 0.02f, 186.5f + 6.0f * static_cast<float>(i / 5)), 1.5708f);
    for (uint32_t i = 0; i < 6; ++i) spawnModel(false, i * 13, glm::vec3(24.0f + 2.5f * static_cast<float>(i), 0.15f, 181.0f), 3.14159f);
}

const CityDemo::ModelAsset& CityDemo::Model(Engine& engine, bool vehicle, uint32_t variant) {
    auto& models = vehicle ? m_vehicleModels : m_pedModels;
    auto& built = vehicle ? m_vehicleModelBuilt : m_pedModelBuilt;
    const uint32_t idx = variant % static_cast<uint32_t>(models.size());
    if (!built[idx]) {
        built[idx] = true;
        const CityModel mdl = vehicle ? BuildVehicleModel(idx) : BuildPedestrianModel(idx);
        ModelAsset& asset = models[idx];
        asset.height = mdl.height;
        asset.length = mdl.length;
        for (const CityModelPart& part : mdl.parts) {
            PartAsset pa;
            pa.name = part.name;
            pa.pivot = part.pivot;
            pa.pieces = Upload(engine, part.mesh, std::format("city_{}{}_{}", vehicle ? "v" : "p", idx, part.name));
            asset.parts.push_back(std::move(pa));
        }
    }
    return models[idx];
}

void CityDemo::AttachAgent(Engine& engine, Entity e, const CityAgentComponent& agent) {
    Registry& reg = engine.GetRegistry();
    const bool vehicle = agent.kind == AgentKind::Vehicle;
    const ModelAsset& asset = Model(engine, vehicle, agent.variant);
    CityPartsComponent& parts = reg.Add<CityPartsComponent>(e);
    const TransformComponent& tf = reg.Get<TransformComponent>(e);
    for (const PartAsset& pa : asset.parts) {
        CityPartsComponent::Part role;
        role.pivot = pa.pivot;
        if (pa.name.rfind("wheel_F", 0) == 0) role.role = CityPartsComponent::Part::WheelFront;
        else if (pa.name.rfind("wheel_", 0) == 0) role.role = CityPartsComponent::Part::Wheel;
        else if (pa.name == "legL") role.role = CityPartsComponent::Part::LegL;
        else if (pa.name == "legR") role.role = CityPartsComponent::Part::LegR;
        else if (pa.name == "armL") role.role = CityPartsComponent::Part::ArmL;
        else if (pa.name == "armR") role.role = CityPartsComponent::Part::ArmR;
        else if (pa.name == "headlights") role.role = CityPartsComponent::Part::Headlight;
        else if (pa.name == "brakelights") role.role = CityPartsComponent::Part::Brakelight;
        for (const Piece& piece : pa.pieces) {
            SpawnDesc d;
            d.name = vehicle ? "CityCarPart" : "CityPedPart";
            d.mesh = engine.GetRenderer().Meshes().Get(piece.mesh)->name;
            d.position = tf.position;
            d.albedo = piece.albedo;
            d.emissive = piece.emissive;
            const MaterialParams mp = ParamsFor(piece.material);
            d.metallic = mp.metallic;
            d.roughness = mp.roughness;
            d.clearcoat = piece.material == MaterialClass::Paint && vehicle ? 0.5f : mp.clearcoat;
            d.castShadows = true;
            role.entity = engine.SpawnPrimitive(d);
            if (role.entity == NullEntity) continue;
            role.baseEmissive = piece.emissive;
            parts.parts.push_back(role);
        }
    }
    m_vehicleParts += vehicle ? parts.parts.size() : 0;
    BodyDesc b;
    if (vehicle) { b.shape = ShapeType::Box; b.halfExtents = glm::vec3(0.9f, 0.65f, asset.length * 0.5f); parts.bodyLift = 0.75f; }
    else { b.shape = ShapeType::Capsule; b.halfExtents = glm::vec3(0.28f, 0.6f, 0.0f); parts.bodyLift = 0.9f; }
    b.motion = MotionType::Kinematic;
    b.layer = ObjectLayer::DynamicProp;
    b.position = tf.position + glm::vec3(0.0f, parts.bodyLift, 0.0f);
    b.rotation = tf.rotation;
    b.userData = e;
    parts.body = engine.GetPhysics().CreateBody(b);
}

void CityDemo::DetachAgent(Engine& engine, Entity e) {
    auto& registry = engine.GetRegistry();
    if (const auto* v = registry.TryGet<VehicleComponent>(e)) engine.GetPhysics().DestroyVehicle(v->vehicle);
    if (const auto* rb = registry.TryGet<RigidBodyComponent>(e)) engine.GetPhysics().DestroyBody(rb->body);
    // CityWorld destroys the entity straight from the registry, so the engine never sees it: release the engine sound here.
    if (AudioSourceComponent* sound = engine.GetRegistry().TryGet<AudioSourceComponent>(e); sound && sound->emitter) {
        engine.GetAudio().DestroyEmitter(sound->emitter);
        sound->emitter = 0;
    }
    if (auto* parts = engine.GetRegistry().TryGet<CityPartsComponent>(e))
    {
        for (const auto& p : parts->parts) {
            m_undamagedAlbedo.erase(static_cast<uint32_t>(p.entity));
            engine.DestroyEntity(p.entity);
        }
        if (parts->body != 0xFFFFFFFFu) engine.GetPhysics().DestroyBody(parts->body);
    }
}

void CityDemo::SyncAgents(Engine& engine) {
    Registry& reg = engine.GetRegistry();
    const float night = m_night;
    const glm::vec3 cameraPosition = engine.GetCamera().position;
    const auto* pedModel = engine.GetAssets().GetModel(m_pedRig);
    static const unsigned kSkeletalBudget = std::getenv("MAGE_CITY_SKEL") ? static_cast<unsigned>(std::atoi(std::getenv("MAGE_CITY_SKEL"))) : 28u;
    unsigned skeletalBudget = kSkeletalBudget;
    reg.Each<CityAgentComponent, CityPartsComponent, TransformComponent>([&](Entity e, CityAgentComponent& agent, CityPartsComponent& parts, TransformComponent& tf) {
        const glm::quat root = tf.rotation;
        auto* interaction = reg.TryGet<VehicleComponent>(e);
        const bool physical = interaction && interaction->vehicle != InvalidVehicle;
        const glm::vec3 renderPosition = tf.position - (physical ? root * glm::vec3(0, parts.bodyLift, 0) : glm::vec3(0.0f));
        if (parts.body != 0xFFFFFFFFu) engine.GetPhysics().SetBodyTransform(parts.body, tf.position + glm::vec3(0.0f, parts.bodyLift, 0.0f), root, false);
        const CityVehicleVisual* vv = agent.kind == AgentKind::Vehicle ? reg.TryGet<CityVehicleVisual>(e) : nullptr;
        if (interaction && !physical && vv) interaction->aiSpeedKmh = vv->speed * 3.6f;
        const CityPedVisual* pv = agent.kind == AgentKind::Pedestrian ? reg.TryGet<CityPedVisual>(e) : nullptr;
        bool skeletal = false;
        if (pv && pedModel) {
            auto* mesh = reg.TryGet<ModelComponent>(e);
            skeletal = skeletalBudget > 0 && glm::distance(cameraPosition, tf.position) < (mesh && mesh->visible ? 40.0f : 32.0f);
            if (skeletal) {
                --skeletalBudget;
                if (!mesh) {
                    mesh = &reg.Add<ModelComponent>(e);
                    mesh->model = m_pedRig;
                    reg.Add<AnimatorComponent>(e).time = std::fmod(static_cast<float>(e) * 0.37f, 1.1f); // desynchronise neighbours
                }
                auto& a = reg.Get<AnimatorComponent>(e);
                a.inPlace = true;
                a.evaluateEvery = glm::distance(cameraPosition, tf.position) > 16.0f ? 2 : 1;
                const auto& rig = pedModel->rig;
                const int clip = rig.FindClip(pv->speed > 2.8f ? "run" : pv->speed > 0.15f ? "walk" : "idle");
                PlayClip(a, rig, clip, 0.22f, true, pv->speed < 0.15f ? 1.0f : std::clamp(pv->speed / 1.4f, 0.45f, 2.1f) * (0.92f + 0.16f * static_cast<float>((static_cast<uint32_t>(e) * 2654435761u) >> 24) / 255.0f));
            }
            if (mesh) mesh->visible = skeletal;
        }
        const PedPose pose = pv ? ComputePedPose(pv->stridePhase, pv->speed) : PedPose{};
        for (CityPartsComponent::Part& p : parts.parts) {
            glm::quat local(1, 0, 0, 0);
            glm::vec3 extra(0.0f);
            bool visible = true;
            glm::vec3 emissive = p.baseEmissive;
            switch (p.role) {
                case CityPartsComponent::Part::Wheel: if (vv) local = glm::angleAxis(-vv->wheelAngle, glm::vec3(1, 0, 0)); break;
                case CityPartsComponent::Part::WheelFront:
                    if (vv) local = glm::angleAxis(vv->steerAngle, glm::vec3(0, 1, 0)) * glm::angleAxis(-vv->wheelAngle, glm::vec3(1, 0, 0));
                    break;
                case CityPartsComponent::Part::LegL: local = glm::angleAxis(pose.legL, glm::vec3(1, 0, 0)); extra.y = pose.bob; break;
                case CityPartsComponent::Part::LegR: local = glm::angleAxis(pose.legR, glm::vec3(1, 0, 0)); extra.y = pose.bob; break;
                case CityPartsComponent::Part::ArmL: local = glm::angleAxis(pose.armL, glm::vec3(1, 0, 0)); extra.y = pose.bob; break;
                case CityPartsComponent::Part::ArmR: local = glm::angleAxis(pose.armR, glm::vec3(1, 0, 0)); extra.y = pose.bob; break;
                case CityPartsComponent::Part::Headlight: visible = vv && vv->headlights; break;
                case CityPartsComponent::Part::Brakelight: emissive = p.baseEmissive * (vv && vv->brakeLights ? 1.0f : 0.1f + 0.05f * night); break;
                default: extra.y = agent.kind == AgentKind::Pedestrian ? pose.bob : 0.0f; break;
            }
            if (physical && (p.role == CityPartsComponent::Part::Wheel || p.role == CityPartsComponent::Part::WheelFront)) {
                const int index = (p.role == CityPartsComponent::Part::WheelFront ? 0 : 2) + (p.pivot.x < 0 ? 1 : 0);
                const auto wheel = engine.GetPhysics().GetWheelLocalTransform(interaction->vehicle, index);
                extra.y = wheel[3].y + parts.bodyLift - p.pivot.y;
            }
            const glm::quat rot = root * local;
            TransformComponent& pt = reg.Get<TransformComponent>(p.entity);
            pt.rotation = rot;
            pt.position = renderPosition + root * (p.pivot + extra) - rot * p.pivot;
            if (auto* mc = reg.TryGet<MeshComponent>(p.entity)) {
                mc->visible = visible && !skeletal;
                mc->emissive = emissive;
            }
        }
    });
}

bool CityDemo::PromoteVehicle(Engine& engine, Entity entity, size_t seatIndex) {
    auto& reg = engine.GetRegistry();
    auto& physics = engine.GetPhysics();
    auto* parts = reg.TryGet<CityPartsComponent>(entity);
    const auto* agent = reg.TryGet<CityAgentComponent>(entity);
    const auto* visual = reg.TryGet<CityVehicleVisual>(entity);
    const auto* tf = reg.TryGet<TransformComponent>(entity);
    if (!parts || !agent || !visual || !tf || visual->speed > 0.55f || parts->body == InvalidBody) return false;
    auto desc = MakeVehicleProfile(VehicleProfile::Sedan);
    desc.position = tf->position + glm::vec3(0, parts->bodyLift, 0);
    desc.rotation = tf->rotation;
    desc.halfExtents.z = m_sim->Traffic().Vehicles()[agent->simId].length * 0.5f;
    BodyHandle body;
    const VehicleHandle handle = physics.CreateRaycastVehicle(desc, entity, body);
    if (handle == InvalidVehicle) return false;
    physics.DestroyBody(parts->body);
    parts->body = InvalidBody;
    auto& rb = reg.Add<RigidBodyComponent>(entity);
    rb = {body, BodyMotion::Dynamic, desc.position, desc.position, desc.rotation, desc.rotation};
    auto* existing = reg.TryGet<VehicleComponent>(entity);
    const VehicleComponent original = existing ? *existing : VehicleComponent{};
    auto& v = existing ? *existing : reg.Add<VehicleComponent>(entity);
    v.vehicle = handle;
    v.aiInteractionBody = InvalidBody;
    v.bodyHalfExtents = desc.halfExtents;
    v.proceduralShell = false;
    v.brake = 1.0f;
    if (m_driver.RequestVehicle(engine, entity, seatIndex) && m_sim->Traffic().TakeControl(agent->simId)) return true;
    m_driver.Cancel(engine);
    physics.DestroyVehicle(handle);
    physics.DestroyBody(body);
    reg.Remove<VehicleComponent>(entity);
    reg.Remove<RigidBodyComponent>(entity);
    BodyDesc kinematic;
    kinematic.position = desc.position;
    kinematic.rotation = desc.rotation;
    kinematic.halfExtents = {desc.halfExtents.x, 0.65f, desc.halfExtents.z};
    kinematic.motion = MotionType::Kinematic;
    kinematic.layer = ObjectLayer::DynamicProp;
    kinematic.userData = entity;
    parts->body = physics.CreateBody(kinematic);
    if (original.aiInteractionBody != InvalidBody) {
        auto& restored = reg.Add<VehicleComponent>(entity);
        restored = original;
        restored.aiInteractionBody = parts->body;
    }
    return false;
}

bool CityDemo::AcquireTraffic(Engine& engine, size_t seat) {
    auto& reg = engine.GetRegistry();
    const auto* player = reg.TryGet<CharacterComponent>(m_driver.player);
    if (!player || !player->grounded) return false;
    std::vector<std::pair<float, Entity>> nearby;
    reg.Each<CityAgentComponent, CityVehicleVisual, TransformComponent>([&](Entity e, CityAgentComponent&, CityVehicleVisual& v, TransformComponent& t) {
        const float distance = glm::distance(t.position, player->currPosition);
        if (v.speed < 0.55f && distance < 5.0f && !reg.Has<RigidBodyComponent>(e)) nearby.emplace_back(distance, e);
    });
    std::sort(nearby.begin(), nearby.end());
    // Retain a bounded number of off-lane vehicles until somebody repositions them.
    size_t controlled = 0;
    reg.Each<CityAgentComponent, VehicleComponent>([&](Entity, CityAgentComponent&, VehicleComponent&) { ++controlled; });
    for (auto [distance, entity] : nearby) {
        if (seat != GameplayDriver::AnyPassengerSeat) {
            if (controlled < 8 && PromoteVehicle(engine, entity, seat)) return true;
            continue;
        }
        const auto* parts = reg.TryGet<CityPartsComponent>(entity);
        const auto* agent = reg.TryGet<CityAgentComponent>(entity);
        if (!parts || !agent || parts->body == InvalidBody) continue;
        auto* access = reg.TryGet<VehicleComponent>(entity);
        if (!access) access = &reg.Add<VehicleComponent>(entity);
        access->proceduralShell = false;
        access->aiInteractionBody = parts->body;
        access->bodyHalfExtents.z = m_sim->Traffic().Vehicles()[agent->simId].length * 0.5f;
        if (m_driver.RequestVehicle(engine, entity, seat)) return true;
    }
    return false;
}

void CityDemo::SyncTrafficOwnership(Engine& engine) {
    auto& reg = engine.GetRegistry();
    auto& physics = engine.GetPhysics();
    auto& traffic = m_sim->Traffic();
    reg.Each<CityAgentComponent, VehicleComponent>([&](Entity, CityAgentComponent& agent, VehicleComponent& car) {
        if (car.vehicle != InvalidVehicle || car.aiInteractionBody == InvalidBody) return;
        bool boarding = false;
        for (const auto& seat : car.seats) {
            const auto* c = reg.TryGet<CharacterComponent>(seat.occupant);
            boarding |= c && (c->driverPhase == DriverPhase::Approaching || c->driverPhase == DriverPhase::Entering || c->driverPhase == DriverPhase::Exiting);
        }
        traffic.MutableVehicle(agent.simId).boardingHold = boarding;
    });
    std::vector<Entity> returned;
    reg.Each<CityAgentComponent, VehicleComponent, RigidBodyComponent>(
        [&](Entity entity, CityAgentComponent& agent, VehicleComponent& vehicle, RigidBodyComponent& rigid) {
        const glm::vec3 heading = rigid.currRotation * glm::vec3(0, 0, 1);
        const auto telemetry = physics.GetVehicleTelemetry(vehicle.vehicle);
        traffic.PlaceControlled(agent.simId, {rigid.currPosition.x, rigid.currPosition.z}, {heading.x, heading.z},
                                telemetry.speedKmh / 3.6f);
        bool occupied = false;
        for (const auto& seat : vehicle.seats) occupied |= reg.Valid(seat.occupant) || seat.door > 0.01f;
        if (!occupied && traffic.ReturnControl(agent.simId)) returned.push_back(entity);
        if (auto* visual = reg.TryGet<CityVehicleVisual>(entity)) {
            visual->speed = telemetry.speedKmh / 3.6f;
            visual->wheelAngle = std::fmod(visual->wheelAngle + physics.GetWheelState(vehicle.vehicle, 0).angularVelocity / 60.0f, 6.2831853f);
            visual->steerAngle = vehicle.steering * 0.5f;
            visual->headlights = m_night > 0.5f;
            visual->brakeLights = vehicle.brake > 0.1f;
        }
    });
    for (Entity e : returned) {
        auto& parts = reg.Get<CityPartsComponent>(e);
        auto& vehicle = reg.Get<VehicleComponent>(e);
        auto& rb = reg.Get<RigidBodyComponent>(e);
        const auto& agent = reg.Get<CityAgentComponent>(e);
        const auto& state = traffic.Vehicles()[agent.simId];
        const float yaw = std::atan2(state.heading.x, state.heading.y);
        auto& ip = reg.Get<CityInterpComponent>(e);
        ip.prevPos = ip.currPos = {state.pos.x, m_world->Config().groundY, state.pos.y};
        ip.prevYaw = ip.currYaw = yaw;
        ip.offsetPrev = ip.offsetCurr = glm::vec3(0.0f);
        BodyDesc b;
        b.position = ip.currPos + glm::vec3(0, parts.bodyLift, 0);
        b.rotation = glm::angleAxis(yaw, glm::vec3(0,1,0));
        b.halfExtents = {vehicle.bodyHalfExtents.x, 0.65f, vehicle.bodyHalfExtents.z};
        b.motion = MotionType::Kinematic;
        b.layer = ObjectLayer::DynamicProp;
        b.userData = e;
        physics.DestroyVehicle(vehicle.vehicle);
        physics.DestroyBody(rb.body);
        parts.body = physics.CreateBody(b);
        vehicle.vehicle = InvalidVehicle;
        vehicle.aiInteractionBody = parts.body;
        vehicle.aiSpeedKmh = 0.0f;
        reg.Remove<RigidBodyComponent>(e);
    }
}

void CityDemo::FixedGameplay(Engine& engine, float dt) {
    if (m_mode != Mode::Explore || m_editorCamera) {
        if (auto* car = engine.GetRegistry().TryGet<VehicleComponent>(m_driver.vehicle); car && car->driver == m_driver.player) {
            car->throttle = car->steering = 0.0f;
            car->brake = 1.0f;
        }
        return;
    }
    m_driver.FixedUpdate(engine, dt);
    if (m_options.gameplayCheck) CheckGameplay(engine, dt);
}

void CityDemo::CheckGameplay(Engine& engine, float dt) {
    if (m_gameplayCheckStage < 1 || m_gameplayCheckStage >= 10) return;
    if (m_gameplayCheckStage == 9) {   // on-foot checks run last: the traffic fixture does not wait for them
        if (CheckOnFoot(engine, dt)) { m_gameplayCheckStage = 10; engine.RequestQuit(); }
        return;
    }
    m_gameplayCheckTime += dt;
    auto fail = [&](const char* message) {
        Log::Error("[CityGameplayCheck] Stage {}: {}", m_gameplayCheckStage, message);
        m_gameplayCheckStage = -1;
        engine.RequestQuit();
    };
    auto advance = [&] { ++m_gameplayCheckStage; m_gameplayCheckTime = 0.0f; };
    if (m_gameplayCheckTime > 12.0f) return fail("timed out");
    auto& reg = engine.GetRegistry();
    auto& in = engine.GetInput();
    auto& traffic = m_sim->Traffic();
    auto* car = reg.TryGet<VehicleComponent>(m_gameplayCheckCar);
    float speed = car && car->vehicle != InvalidVehicle ? engine.GetPhysics().GetVehicleTelemetry(car->vehicle).speedKmh : 0.0f;
    const auto* player = reg.TryGet<CharacterComponent>(m_driver.player);
    if (!player) return fail("player missing");
    if (m_gameplayCheckStage == 1 && m_gameplayCheckTime > 0.7f) {
        if (!PromoteVehicle(engine, m_gameplayCheckCar, GameplayDriver::DefaultDriverSeat))
                return fail("could not enter district traffic vehicle");
        traffic.MutableVehicle(m_gameplayCheckAi).desiredFactor = 1.0f;
        advance();
    } else if (m_gameplayCheckStage == 2 && m_driver.phase == DriverPhase::Driving) {
        if (!car || car->driver != m_driver.player || traffic.Vehicles()[m_gameplayCheckAi].state != Vehicle::State::External)
            return fail("ownership transfer did not hold");
        SpawnDesc guest;
        guest.name = "Verification passenger";
        guest.physics = SpawnPhysics::Character;
        guest.position = player->currPosition + glm::vec3(0,2,0);
        m_gameplaySecondOccupant = engine.SpawnPrimitive(guest);
        GameplayDriver passenger;
        passenger.player = m_gameplaySecondOccupant;
        passenger.localInput = passenger.ownsCamera = false;
        if (!passenger.BoardAtSpawn(engine, m_gameplayCheckCar, GameplayDriver::AnyPassengerSeat) ||
            engine.GetCameraTarget() != m_gameplayCheckCar || car->driver != m_driver.player)
            return fail("second occupant overrode driver ownership");
        GameplayDriver duplicate;
        duplicate.player = m_gameplaySecondOccupant;
        duplicate.ownsCamera = false;
        if (duplicate.BoardAtSpawn(engine, m_gameplayCheckCar, 2)) return fail("one actor reserved two seats");
        car->damage = 0.8f;   // injected: checks the feedback, not how impacts accumulate damage
        in.InjectKey(GLFW_KEY_W, true);
        advance();
    } else if (m_gameplayCheckStage == 3 && m_gameplayCheckTime > 1.4f) {
        if (speed < 8.0f) return fail("driving input did not accelerate the city car");
        if (m_playerDamage < 0.7f || m_undamagedAlbedo.empty()) return fail("vehicle damage feedback was not applied");
        engine.DestroyEntity(m_gameplaySecondOccupant);
        if (!m_options.gameplayCapture.empty()) engine.RequestScreenshot(m_options.gameplayCapture);
        in.InjectKey(GLFW_KEY_W, false);
        in.InjectKey(GLFW_KEY_SPACE, true);
        advance();
    } else if (m_gameplayCheckStage == 4 && m_gameplayCheckTime > 0.5f && speed < 1.7f) {
        in.InjectKey(GLFW_KEY_SPACE, false);
        if (!m_driver.RequestExit(engine)) return fail("no safe exit");
        advance();
    } else if (m_gameplayCheckStage == 5 && m_driver.phase == DriverPhase::OnFoot) {
        if (car && car->vehicle != InvalidVehicle) {
            const auto* rb = reg.TryGet<RigidBodyComponent>(m_gameplayCheckCar);
            if (rb) {
                glm::vec3 away = player->currPosition - rb->currPosition;
                away.y = 0.0f;
                const float separation = glm::length(away);
                if (separation > 0.1f && separation < 4.3f)
                    reg.Get<CharacterComponent>(m_driver.player).moveVelocity = away * (2.0f / separation);
                if (m_gameplayCheckTime > 11.9f) {
                    float along = 0;
                    const auto& v = traffic.Vehicles()[m_gameplayCheckAi];
                    auto lane = m_sim->Network().NearestLane(v.pos, 4.0f, &along);
                    Log::Warn("[CityGameplayCheck] handback pos {},{} lane {} along {} speed {}", v.pos.x, v.pos.y, lane, along, v.speed);
                }
            }
            return;
        }
        if (traffic.Vehicles()[m_gameplayCheckAi].state != Vehicle::State::Driving ||
            engine.GetCameraTarget() != m_driver.player || player->character == InvalidCharacter)
            return fail("AI did not reacquire the real vehicle");
        advance();
    } else if (m_gameplayCheckStage == 6 && m_gameplayCheckTime > 0.35f) {
        auto& ai = traffic.MutableVehicle(m_gameplayCheckAi);
        ai.desiredFactor = 0.0f;
        if (ai.speed > 0.55f) return;
        if (!car || !m_driver.BoardAtSpawn(engine, m_gameplayCheckCar, GameplayDriver::AnyPassengerSeat))
            return fail("AI passenger boarding failed");
        if (m_driver.phase != DriverPhase::Passenger || car->driver != NullEntity || car->vehicle != InvalidVehicle)
            return fail("passenger claimed driving controls");
        m_passengerStart = {ai.pos.x, ai.pos.y};
        ai.desiredFactor = 1.0f;
        advance();
    } else if (m_gameplayCheckStage == 7) {
        auto& ai = traffic.MutableVehicle(m_gameplayCheckAi);
        if (m_gameplayCheckTime < 1.8f) return;
        if (glm::distance(glm::vec2(ai.pos.x,ai.pos.y), m_passengerStart) < 0.4f) return fail("AI car did not move with passenger");
        ai.desiredFactor = 0.0f;
        if (m_driver.phase == DriverPhase::Passenger) {
            if (ai.speed > 0.55f) return;
            if (!m_driver.RequestExit(engine)) return fail("passenger had no safe exit");
        }
        if (m_driver.phase != DriverPhase::OnFoot) return;
        ai.desiredFactor = 1.0f;
        engine.KnockDown(m_driver.player, {1.0f,0.75f,0.25f}, 1.25f);
        if (player->character != InvalidCharacter || !reg.Has<CharacterRagdollComponent>(m_driver.player))
            return fail("articulated impact reaction did not start");
        advance();
    } else if (m_gameplayCheckStage == 8) {
        if (!m_ragdollCaptured && m_gameplayCheckTime > 0.82f && !m_options.gameplayCapture.empty()) {
            auto path = std::filesystem::path(m_options.gameplayCapture);
            path.replace_filename(path.stem().string() + "_ragdoll.bmp");
            engine.RequestScreenshot(path);
            m_ragdollCaptured = true;
        }
        if (player->character == InvalidCharacter) return;
        advance();
        Log::Info("[CityGameplayCheck] PASS AI takeover, city driving, exit, AI reacquisition, passenger boarding/exit, ragdoll recovery");
    }
}

bool CityDemo::CheckOnFoot(Engine& engine, float dt) {
    if (m_footStage >= 100) return true;
    m_footTime += dt;
    auto fail = [&](const char* message) {
        Log::Error("[CityFootCheck] Stage {}: {}", m_footStage, message);
        m_gameplayCheckStage = -1;
        engine.RequestQuit();
        return false;
    };
    auto next = [&] { ++m_footStage; m_footTime = 0.0f; };
    auto& reg = engine.GetRegistry();
    auto& in = engine.GetInput();
    auto* c = reg.TryGet<CharacterComponent>(m_driver.player);
    if (!c) return fail("player missing");
    const glm::vec3 pos = c->currPosition;
    const float planar = glm::length(glm::vec2(c->velocity.x, c->velocity.z));
    const float camDistance = glm::distance(glm::vec2(engine.GetCamera().position.x, engine.GetCamera().position.z), glm::vec2(pos.x, pos.z));
    switch (m_footStage) {
    case 0: if (m_footTime > 2.0f) { m_footStart = pos; in.InjectKey(GLFW_KEY_W, true); next(); } break;
    case 1:
        if (m_footTime > 1.5f) {
            if (glm::distance(pos, m_footStart) < 2.0f) return fail("walking input did not move the player");
            in.InjectKey(GLFW_KEY_LEFT_CONTROL, true);
            next();
        }
        break;
    case 2:
        if (m_footTime > 1.0f) {
            if (!c->crouched || planar > 1.8f) return fail("crouch did not lower and slow the player");
            in.InjectKey(GLFW_KEY_W, false);
            in.InjectKey(GLFW_KEY_LEFT_CONTROL, false);
            next();
        }
        break;
    case 3:
        if (m_footTime > 0.8f) {
            if (c->crouched) return fail("player did not stand up again");
            m_footStart = pos;
            m_footPeak = 0.0f;
            in.InjectKey(GLFW_KEY_SPACE, true);
            next();
        }
        break;
    case 4:
        m_footPeak = std::max(m_footPeak, pos.y - m_footStart.y);
        if (m_footTime > 1.3f) {
            in.InjectKey(GLFW_KEY_SPACE, false);
            if (m_footPeak < 0.25f) return fail("jump did not leave the ground");
            in.InjectKey(GLFW_KEY_C, true);
            next();
        }
        break;
    case 5:
        if (m_footTime > 0.8f) {
            if (camDistance > 0.6f) return fail("first-person camera did not move to the head");
            in.InjectKey(GLFW_KEY_C, false);
            next();
        }
        break;
    case 6: if (m_footTime > 0.2f) { in.InjectKey(GLFW_KEY_C, true); next(); } break;
    case 7:
        if (m_footTime > 1.2f) {
            if (camDistance < 1.8f) return fail("third-person camera did not return");
            in.InjectKey(GLFW_KEY_C, false);
            const auto* tf = reg.TryGet<TransformComponent>(m_driver.player);
            glm::vec3 ahead = tf ? tf->rotation * glm::vec3(0, 0, 1) : glm::vec3(0, 0, 1);
            ahead.y = 0.0f;
            ahead = glm::normalize(ahead);
            SpawnDesc d;
            d.name = "City carry crate";
            d.physics = SpawnPhysics::Dynamic;
            d.scale = glm::vec3(0.5f);
            d.mass = 8.0f;
            d.position = glm::vec3(pos.x, 0.3f, pos.z) + ahead * 1.1f;
            m_footCrate = engine.SpawnPrimitive(d);
            next();
        }
        break;
    case 8: if (m_footTime > 0.8f) { in.InjectKey(GLFW_KEY_E, true); next(); } break;
    case 9:
        if (m_footTime > 1.2f) {
            in.InjectKey(GLFW_KEY_E, false);
            const auto* rb = reg.TryGet<RigidBodyComponent>(m_footCrate);
            if (!rb || rb->currPosition.y < 0.65f) return fail("crate was not picked up");
            next();
        }
        break;
    case 10: if (m_footTime > 0.2f) { in.InjectKey(GLFW_KEY_E, true); next(); } break;
    case 11:
        if (m_footTime > 1.2f) {
            in.InjectKey(GLFW_KEY_E, false);
            const auto* rb = reg.TryGet<RigidBodyComponent>(m_footCrate);
            if (!rb || rb->currPosition.y > 0.55f) return fail("crate was not dropped");
            engine.DestroyEntity(m_footCrate);
            if (!engine.GetConfig().enableScripting) { Log::Warn("[CityFootCheck] scripting disabled: managed probe skipped"); m_footStage = 100; return true; }
            SpawnDesc d;
            d.name = "Managed collision probe";
            d.script = "GameScripts.GameplayProbe";
            d.physics = SpawnPhysics::Dynamic;
            d.position = pos + glm::vec3(2.5f, 3.5f, 0.0f);
            m_footProbe = engine.SpawnPrimitive(d);
            next();
        }
        break;
    case 12:
        if (!reg.Valid(m_footProbe)) {
            Log::Info("[CityFootCheck] PASS walk, crouch, stand, jump, first/third person camera, carry and drop, managed script collision");
            m_footStage = 100;
            return true;
        }
        if (m_footTime > 5.0f) return fail("managed probe did not receive contact");
        break;
    }
    if (m_footTime > 8.0f) return fail("timed out");
    return false;
}

void CityDemo::SyncVehicleDamage(Engine& engine, float dt) {
    auto& reg = engine.GetRegistry();
    m_damageSmoke += dt;
    const bool puff = m_damageSmoke > 0.12f;
    if (puff) m_damageSmoke = 0.0f;
    m_playerDamage = 0.0f;
    reg.Each<VehicleComponent, CityPartsComponent, TransformComponent>([&](Entity e, VehicleComponent& v, CityPartsComponent& parts, TransformComponent& tf) {
        if (e == m_driver.vehicle) m_playerDamage = v.damage;
        if (v.damage <= 0.02f) return;
        const float shade = 1.0f - 0.55f * std::min(v.damage, 1.0f);
        for (const auto& part : parts.parts)
            if (auto* mesh = reg.TryGet<MeshComponent>(part.entity)) {
                auto [it, added] = m_undamagedAlbedo.emplace(static_cast<uint32_t>(part.entity), mesh->albedo);
                mesh->albedo = it->second * shade;
            }
        if (puff && v.damage > 0.35f) {
            ParticleBurst b;
            b.kind = ParticleKind::Smoke;
            b.position = tf.position + tf.rotation * glm::vec3(0.0f, 0.7f, 1.7f);
            b.velocity = {0.0f, 1.1f, 0.0f};
            b.count = 1 + static_cast<int>(v.damage * 4.0f);
            engine.AddParticleBurst(b);
        }
    });
}

void CityDemo::UpdateExploreCamera(Engine& engine, float dt) {
    m_driver.UpdateInput(engine);
    const auto& input = engine.GetInput();
    if (input.IsKeyPressed(GLFW_KEY_V)) engine.GetWindow().SetCursorCaptured(!engine.GetWindow().CursorCaptured());
    if (input.IsKeyPressed(GLFW_KEY_C) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_RIGHT_THUMB)) m_firstPerson = !m_firstPerson;
    const bool driving = m_driver.InVehicle();
    auto& reg = engine.GetRegistry();
    auto& physics = engine.GetPhysics();
    auto* character = reg.TryGet<CharacterComponent>(m_driver.player);
    const Entity subject = driving ? m_driver.vehicle : m_driver.player;
    const auto* tf = reg.TryGet<TransformComponent>(subject);
    if (!tf || !character) return;
    const auto* body = reg.TryGet<RigidBodyComponent>(subject);
    const auto* vehicle = driving ? reg.TryGet<VehicleComponent>(subject) : nullptr;
    const BodyHandle self = driving && body ? body->body : vehicle ? vehicle->aiInteractionBody :
        physics.GetCharacterBody(character->character);
    const glm::vec3 forward = tf->rotation * glm::vec3(0,0,1);
    m_follow.distance = driving ? m_carZoom : m_walkZoom;
    m_follow.pivotHeight = driving ? 1.1f : character->crouched ? 1.0f : 1.55f;
    m_follow.firstPerson = !driving && m_firstPerson;
    m_driver.strafe = m_follow.firstPerson || input.IsMouseDown(GLFW_MOUSE_BUTTON_RIGHT);
    m_follow.recenterOnHeading = driving;
    m_follow.speedFov = driving ? 5.0f : 2.0f;
    m_follow.speedForFullFov = driving ? 30.0f : 6.0f;
    const glm::vec3 feet = tf->position - glm::vec3(0, driving ? 0.0f : character->originHeight, 0);
    const glm::vec3 velocity = vehicle && !body ? forward * (vehicle->aiSpeedKmh / 3.6f) :
        driving ? physics.GetLinearVelocity(self) : character->velocity;
    m_follow.Update(engine.GetCamera(), input, feet, velocity,
                    std::atan2(forward.x, forward.z), dt, !ImGui::GetIO().WantCaptureMouse, engine.GetWindow().CursorCaptured(),
                    [&](const glm::vec3& from, const glm::vec3& dir, float distance) {
                        return physics.SphereClearance(from, dir, distance, 0.19f, self);
                    });
    (driving ? m_carZoom : m_walkZoom) = m_follow.distance;
    if (auto* model = reg.TryGet<ModelComponent>(m_driver.player))
        model->visible = m_driver.phase == DriverPhase::Exiting || (!driving && (!m_follow.firstPerson || character->knockedDown > 0.0f) &&
            glm::distance(engine.GetCamera().position, engine.GetCamera().target) > 0.82f);
}

void CityDemo::SyncSignals(Engine& engine) {
    if (!m_sim) return;
    Registry& reg = engine.GetRegistry();
    for (const SignalLens& l : m_lenses) {
        const SignalState s = m_sim->Signals().State(l.node, l.phase);
        const glm::vec3 col = s == SignalState::Green ? glm::vec3(0.1f, 1.0f, 0.25f) : s == SignalState::Yellow ? glm::vec3(1.0f, 0.75f, 0.05f) : glm::vec3(1.0f, 0.08f, 0.05f);
        if (auto* mc = reg.TryGet<MeshComponent>(l.entity)) {
            mc->albedo = col * 0.3f;
            mc->emissive = col * 6.0f;
        }
    }
}

void CityDemo::SyncEnvironment(Engine& engine) {
    if (!engine.EnvironmentEnabled() || !m_sim) return;
    EnvironmentSystem& env = engine.GetEnvironment();
    const double hour = m_sim->ClockHours();
    env.SetTimeOfDay(std::fmod(hour + 24.0, 24.0));
    const float rain = m_sim->GetWeather().rain;
    const int cls = rain > 0.75f ? 3 : rain > 0.15f ? 2 : 0;
    if (cls != m_lastWeatherClass) {
        m_lastWeatherClass = cls;
        env.SetWeather(cls == 3 ? WeatherType::HeavyRain : cls == 2 ? WeatherType::Rain : WeatherType::Clear, 6.0f);
    }
    // City lights (windows, lamps) follow the sun: dark in daylight, full at night.
    const float elevation = env.State().sunElevation;
    m_night = std::clamp((6.0f - elevation) / 10.0f, 0.0f, 1.0f);
    Registry& reg = engine.GetRegistry();
    for (const auto& [e, base] : m_emissiveStatic)
        if (auto* mc = reg.TryGet<MeshComponent>(e)) mc->emissive = base * (0.04f + 0.96f * m_night);
    // Atmosphere (Vulkan display only; the GL path ignores it): contact shading always, more glow after dark and in rain.
    PostSettings post = engine.GetRenderer().Post();
    post.ssao = m_options.postEffects;
    post.ibl = m_options.postEffects;     // sky-based ambient and reflections (Vulkan raster)
    post.aoRadius = 0.5f;
    post.aoIntensity = 0.55f;   // the default 1.0 left dark halos around window frames at close range
    post.bloom = m_options.postEffects;
    post.bloomIntensity = 0.03f + 0.05f * m_night + 0.02f * rain;
    engine.GetRenderer().SetPost(post);
    // Wet roads: ease toward the rain level, then lower roughness and darken the albedo (puddle-like sheen).
    const float target = std::clamp(rain * 1.4f, 0.0f, 1.0f);
    const float before = m_wet;
    m_wet += std::clamp(target - m_wet, -0.004f, 0.004f);   // per frame; ~4 s to fully wet at 60 FPS, slower to dry
    if (std::abs(m_wet - before) > 1e-5f || (m_wet > 0.0f && before == 0.0f)) {
        for (const WetSurface& w : m_wetStatic)
            if (auto* mc = reg.TryGet<MeshComponent>(w.entity)) {
                mc->roughness = w.roughness * (1.0f - 0.68f * m_wet);
                mc->albedo = w.albedo * (1.0f - 0.38f * m_wet);
            }
    }
}

void CityDemo::SubmitLights(Engine& engine, Testbed& testbed) {
    m_lightsSubmitted = 0;
    if (!m_started || !m_world || m_night < 0.05f) return;
    Renderer& r = engine.GetRenderer();
    const glm::vec3 eye = engine.GetCamera().position;
    auto d2 = [&](const glm::vec3& p) { const glm::vec3 d = p - eye; return glm::dot(d, d); };
    auto submit = [&](const LocalLight& l) { if (m_lightsSubmitted < 256) { r.SubmitLight(l); ++m_lightsSubmitted; } };
    auto make = [](glm::vec3 pos, glm::vec3 col, float intensity, float radius) {
        LocalLight l;
        l.position[0] = pos.x; l.position[1] = pos.y; l.position[2] = pos.z;
        l.color[0] = col.x; l.color[1] = col.y; l.color[2] = col.z;
        l.intensity = intensity;
        l.radius = radius;
        return l;
    };
    const float night = m_night;
    // headlights of nearby vehicles that have them on (spots), the player's car included
    struct Cand { float dist; glm::vec3 pos, fwd; bool head; bool brake; };
    std::vector<Cand> cars;
    Registry& reg = engine.GetRegistry();
    reg.Each<CityAgentComponent, CityVehicleVisual, TransformComponent>([&](Entity, CityAgentComponent& a, CityVehicleVisual& v, TransformComponent& t) {
        if (a.kind != AgentKind::Vehicle) return;
        const float dd = d2(t.position);
        if (dd > 90.0f * 90.0f) return;
        cars.push_back({dd, t.position, t.rotation * glm::vec3(0, 0, 1), v.headlights, v.brakeLights});
    });
    glm::vec3 pp; glm::quat pq;
    if (testbed.Vehicle() != NullEntity && engine.GetEntityTransform(testbed.Vehicle(), pp, pq)) cars.push_back({d2(pp), pp, pq * glm::vec3(0, 0, 1), true, false});
    std::sort(cars.begin(), cars.end(), [](const Cand& a, const Cand& b) { return a.dist < b.dist; });
    int heads = 0, brakes = 0;
    for (const Cand& c : cars) {
        if (c.head && heads < 20) {
            ++heads;
            LocalLight l = make(c.pos + c.fwd * 2.1f + glm::vec3(0, 0.75f, 0), {1.0f, 0.93f, 0.8f}, 90.0f, 42.0f);
            l.spot = true;
            const glm::vec3 dir = glm::normalize(c.fwd + glm::vec3(0, -0.06f, 0));
            l.direction[0] = dir.x; l.direction[1] = dir.y; l.direction[2] = dir.z;
            l.innerAngle = 0.28f; l.outerAngle = 0.55f;
            submit(l);
        }
        if (c.brake && brakes < 12) {
            ++brakes;
            submit(make(c.pos - c.fwd * 2.3f + glm::vec3(0, 0.8f, 0), {1.0f, 0.06f, 0.03f}, 5.0f, 7.0f));
        }
    }
    // street lamps: downward spots on the nearest poles
    std::vector<std::pair<float, const CityLamp*>> lamps;
    for (const CityLamp& l : m_geometry.lamps) {
        const float dd = d2(l.position);
        if (dd < 120.0f * 120.0f) lamps.push_back({dd, &l});
    }
    std::sort(lamps.begin(), lamps.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < lamps.size() && i < 110; ++i) {
        LocalLight l = make(lamps[i].second->position + glm::vec3(0, 0.1f, 0), {1.0f, 0.78f, 0.5f}, 70.0f * night * lamps[i].second->intensity, 26.0f);
        l.spot = true;
        l.direction[0] = 0.0f; l.direction[1] = -1.0f; l.direction[2] = 0.0f;
        l.innerAngle = 0.5f; l.outerAngle = 1.05f;
        submit(l);
    }
    // traffic signal heads: a small coloured glow on the nearest ones
    std::vector<std::pair<float, size_t>> sigs;
    for (size_t i = 0; i < m_geometry.signalHeads.size(); ++i) {
        const float dd = d2(m_geometry.signalHeads[i].position);
        if (dd < 60.0f * 60.0f) sigs.push_back({dd, i});
    }
    std::sort(sigs.begin(), sigs.end());
    for (size_t i = 0; i < sigs.size() && i < 16; ++i) {
        const CitySignalHead& h = m_geometry.signalHeads[sigs[i].second];
        const SignalState s = m_sim->Signals().State(h.node, h.phase);
        const glm::vec3 col = s == SignalState::Green ? glm::vec3(0.1f, 1.0f, 0.25f) : s == SignalState::Yellow ? glm::vec3(1.0f, 0.75f, 0.05f) : glm::vec3(1.0f, 0.08f, 0.05f);
        const glm::vec3 fwd(std::sin(h.yaw), 0, std::cos(h.yaw));
        submit(make(h.position + fwd * 0.4f, col, 1.4f, 4.5f));   // a hint of spill, not a floodlight
    }
    // lit windows: one warm light per nearby building facade, brighter for storefronts
    if (night > 0.3f) {
        std::vector<std::pair<float, const CityBuildingInfo*>> bl;
        for (const CityBuildingInfo& b : m_geometry.buildings) {
            const float dd = d2(b.center);
            if (dd < 110.0f * 110.0f) bl.push_back({dd, &b});
        }
        std::sort(bl.begin(), bl.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < bl.size() && i < 60 && m_lightsSubmitted < 250; ++i) {
            const CityBuildingInfo& b = *bl[i].second;
            const glm::vec3 out(std::sin(b.yaw), 0, std::cos(b.yaw));
            const glm::vec3 pos = b.center + out * (b.size.y * 0.5f + 3.0f) + glm::vec3(0, std::min(b.height * 0.4f, 6.0f), 0);
            submit(make(pos, b.storefront ? glm::vec3(1.0f, 0.8f, 0.55f) : glm::vec3(1.0f, 0.74f, 0.45f), (b.storefront ? 4.0f : 1.8f) * night, 13.0f));
        }
    }
}

void CityDemo::SoakGameplay(Engine& engine) {
    if (m_mode != Mode::Explore || m_editorCamera || m_soakTime < m_soakNextAction) return;
    m_soakNextAction = m_soakTime + 5.0;
    Registry& reg = engine.GetRegistry();
    Input& in = engine.GetInput();
    in.InjectKey(GLFW_KEY_LEFT_CONTROL, false);
    in.InjectKey(GLFW_KEY_W, false);
    if (m_driver.InVehicle()) {
        // drive for one period, then brake until it is slow enough to leave
        if (!m_soakDrove) {
            m_soakDrove = true;
            ++m_soakDrives;
            in.InjectKey(GLFW_KEY_SPACE, false);
            in.InjectKey(GLFW_KEY_W, true);
        } else if (m_driver.RequestExit(engine)) {
            ++m_soakExits;
            m_soakDrove = false;
        } else {
            in.InjectKey(GLFW_KEY_SPACE, true);
            m_soakNextAction = m_soakTime + 1.0;
        }
        return;
    }
    m_soakDrove = false;
    in.InjectKey(GLFW_KEY_SPACE, false);
    if (m_driver.phase != DriverPhase::OnFoot) return;
    const auto* player = reg.TryGet<CharacterComponent>(m_driver.player);
    if (!player || player->character == InvalidCharacter) return;
    switch ((m_soakEntries + m_soakKnockdowns) % 3) {
    case 2:
        engine.KnockDown(m_driver.player, {1.0f, 0.75f, 0.25f}, 1.25f);
        ++m_soakKnockdowns;
        return;
    default: break;
    }
    // step 2: the player stands beside the held car
    if (reg.Valid(m_soakCar)) {
        const Entity car = m_soakCar;
        m_soakCar = NullEntity;
        const uint32_t held = reg.Has<CityAgentComponent>(car) ? reg.Get<CityAgentComponent>(car).simId : 0xFFFFFFFFu;
        if (PromoteVehicle(engine, car, GameplayDriver::DefaultDriverSeat)) {
            ++m_soakEntries;
        } else {
            ++m_soakRefused;
        }
        if (held != 0xFFFFFFFFu) m_sim->Traffic().MutableVehicle(held).desiredFactor = 1.0f;
        return;
    }
    // step 1: hold the nearest stopped car and stand the player beside it
    in.InjectKey(GLFW_KEY_LEFT_CONTROL, (m_soakEntries % 2) == 1);
    std::vector<std::pair<float, Entity>> stopped;
    reg.Each<CityVehicleVisual, CityPartsComponent, TransformComponent>([&](Entity e, CityVehicleVisual& v, CityPartsComponent&, TransformComponent& t) {
        if (v.speed <= 0.5f && !v.parked && reg.Has<CityAgentComponent>(e)) stopped.push_back({glm::distance(t.position, player->currPosition), e});
    });
    std::sort(stopped.begin(), stopped.end());
    for (size_t i = 0; i < stopped.size() && i < 8; ++i) {
        const TransformComponent& tf = reg.Get<TransformComponent>(stopped[i].second);
        glm::vec3 beside = tf.position + tf.rotation * glm::vec3(2.2f, 0.0f, 0.0f);
        beside.y = 0.2f;
        if (!engine.SetCharacterEnabled(m_driver.player, true, beside)) continue;
        m_soakCar = stopped[i].second;
        m_sim->Traffic().MutableVehicle(reg.Get<CityAgentComponent>(m_soakCar).simId).desiredFactor = 0.0f;
        m_soakNextAction = m_soakTime + 1.2;
        return;
    }
}

void CityDemo::SoakTick(Engine& engine, Testbed& testbed, float dt) {
    m_soakTime += dt;
    SoakGameplay(engine);
    const double frameMs = engine.GetFrameStats().frameMs;
    m_soakWorstMs = std::max(m_soakWorstMs, frameMs);
    if (frameMs > 33.4) ++m_soakSlowFrames;
    const uint64_t spawned = m_world ? static_cast<uint64_t>(m_world->Stats().spawned) : 0;
    if (frameMs > 50.0 && m_soakTime > 5.0) {
        ++m_soakStalls;
        std::string sections;
        for (const auto& s : engine.GetProfiler().Samples())
            if (s.lastMs > 3.0) sections += std::format(" {}={:.1f}", s.name, s.lastMs);
        Log::Warn("[CityStall {:7.1f} s] frame {:.1f} ms, mode {}, {:.1f} s after mode change, {:.1f} s after rebuild, {:.1f} s after renderer switch, {} agents spawned this frame |{}",
                  m_soakTime, frameMs, static_cast<int>(m_mode), m_soakTime - m_soakModeAt, m_soakTime - m_soakRebuildAt, m_soakTime - m_soakPtAt,
                  spawned - std::min(spawned, m_soakSpawned), sections.empty() ? " no profiled section over 3 ms (outside engine sections: driver, OS or present)" : sections);
    }
    m_soakSpawned = spawned;
    // mode cycle: showcase -> benchmark route -> explore (the autodrive keys drive the car there) every 60 s
    if (m_soakTime >= m_soakNextMode) {
        m_soakNextMode += 60.0;
        m_soakModeAt = m_soakTime;
        m_soakModeIndex = (m_soakModeIndex + 1) % 3;
        SetMode(engine, testbed, m_soakModeIndex == 0 ? Mode::Showcase : m_soakModeIndex == 1 ? Mode::Benchmark : Mode::Explore);
    }
    if (m_mode != Mode::Showcase && m_sim) {
        // one city day per 10 minutes and a new rain level every 20 s (showcase shots set their own)
        m_sim->SetClockHours(std::fmod(6.0 + m_soakTime / 600.0 * 24.0, 24.0));
        if (m_soakTime >= m_soakNextWeather) {
            m_soakNextWeather += 20.0;
            static const float levels[] = {0.0f, 0.4f, 0.9f, 0.0f, 0.7f};
            m_soakRain = levels[(static_cast<int>(m_soakTime / 20.0)) % 5];
        }
        m_sim->SetWeather({m_soakRain, 0.0f});
    }
    if (m_soakTime >= m_soakNextPt) {
        m_soakNextPt += 60.0;
        Renderer& r = engine.GetRenderer();
        if (r.PathTracingAvailable()) { r.pathTracing = !r.pathTracing; ++m_soakPtToggles; m_soakPtAt = m_soakTime; }
    }
    if (m_soakTime >= m_soakNextRebuild) {
        m_soakNextRebuild += m_options.soakRebuildSeconds;
        m_editorNeedsApply = true;   // full city rebuild (geometry, entities, sim) every 10 minutes
        ++m_soakRebuilds;
        m_soakRebuildAt = m_soakTime;
    }
    if (m_soakTime >= m_soakNextLog) {
        m_soakNextLog += 10.0;
        const MemorySnapshot mem = TakeMemorySnapshot();
        const CityWorldStats& cs = m_world->Stats();
        const auto& fs = engine.GetFrameStats();
        const bool pt = engine.GetRenderer().pathTracing && engine.GetRenderer().PathTracingAvailable();
        Log::Info("[CitySoak {:6.0f} s] private {:.1f} MB, heap live {:.1f} MB in {} blocks, committed {:.1f} MB | entities {}, vehicles {}, peds {}, lights {}, {:.0f} FPS, mode {}, rain {:.1f}, rebuilds {}, pt toggles {}, {}",
                  m_soakTime, mem.privateBytes / 1048576.0, mem.heapAllocated / 1048576.0, mem.heapBlocks, mem.heapCommitted / 1048576.0, engine.GetRegistry().AliveCount(),
                  cs.vehicleEntities, cs.pedEntities, m_lightsSubmitted, fs.fps, static_cast<int>(m_mode), m_soakRain, m_soakRebuilds, m_soakPtToggles, pt ? "path traced" : "raster");
        Log::Info("[CitySoak {:6.0f} s] gameplay: {} entry requests ({} refused), {} drives, {} exits, {} knock-downs | audio: {} emitters", m_soakTime, m_soakEntries, m_soakRefused, m_soakDrives, m_soakExits, m_soakKnockdowns, engine.GetAudio().ActiveCount());
        if (!m_options.soakCsv.empty() && !m_soakCsv) {
            m_soakCsv = std::fopen(m_options.soakCsv.c_str(), "w");
            if (m_soakCsv) std::fprintf(m_soakCsv, "seconds,private_mb,heap_live_mb,heap_blocks,heap_committed_mb,entities,vehicles,peds,lights,fps,mode,rain,rebuilds,renderer,worst_frame_ms,frames_over_33ms,stalls_over_50ms\n");
        }
        if (m_soakCsv) {
            std::fprintf(m_soakCsv, "%.0f,%.2f,%.2f,%zu,%.2f,%zu,%d,%d,%u,%.0f,%d,%.1f,%d,%s,%.1f,%d,%d\n", m_soakTime, mem.privateBytes / 1048576.0, mem.heapAllocated / 1048576.0, mem.heapBlocks,
                         mem.heapCommitted / 1048576.0, engine.GetRegistry().AliveCount(), cs.vehicleEntities, cs.pedEntities, m_lightsSubmitted, fs.fps, static_cast<int>(m_mode), m_soakRain,
                         m_soakRebuilds, pt ? "pt" : "raster", m_soakWorstMs, m_soakSlowFrames, m_soakStalls);
            std::fflush(m_soakCsv);
        }
        m_soakWorstMs = 0.0;
        m_soakSlowFrames = 0;
    }
}

void CityDemo::SetHour(double hour) {
    m_hourSlider = static_cast<float>(hour);
    if (m_sim) m_sim->SetClockHours(hour);
}
void CityDemo::SetRain(float rain) {
    m_rainSlider = rain;
    if (m_sim) m_sim->SetWeather({rain, 0.0f});
}

// ------------------------------------------------------------------------------------------------ modes

void CityDemo::SetMode(Engine& engine, Testbed& testbed, Mode mode) {
    if (m_lensOwned) {
        if (auto* tracer = engine.GetRenderer().GetPathTracer()) {
            tracer->settings.depthOfField = m_savedDof;
            tracer->settings.focusDistance = m_savedFocus;
            tracer->settings.fStop = m_savedFStop;
        }
        m_lensOwned = false;
    }
    engine.GetCamera().up = {0,1,0};
    m_mode = mode;
    m_modeTime = 0.0;
    m_fade = 0.0f;
    m_shotName.clear();
    if (mode == Mode::Explore) {
        engine.SetCameraTarget(m_driver.InVehicle() ? m_driver.vehicle : testbed.Player());
        m_follow.Reset();
    }
}

void CityDemo::FeedPlayer(Engine& engine, Testbed& testbed, float dt) {
    if (!m_world) return;
    glm::vec3 pos(0.0f);
    glm::quat rot;
    PlayerBody body;
    std::vector<Vec2> focus;
    if (m_mode == Mode::Explore) {
        const Entity target = engine.GetCameraTarget();
        if (target != NullEntity && engine.GetEntityTransform(target, pos, rot)) {
            const auto* car = engine.GetRegistry().TryGet<VehicleComponent>(target);
            const bool inCar = car != nullptr;
            body.present = true;
            body.pos = {pos.x, pos.z};
            body.inVehicle = inCar;
            body.vehicleAlreadyInTraffic = inCar && engine.GetRegistry().Has<CityAgentComponent>(target);
            body.radius = inCar ? car->bodyHalfExtents.x : 0.35f;
            body.length = inCar ? car->bodyHalfExtents.z * 2.0f : 0.7f;
            const glm::vec2 now(pos.x, pos.z);
            if (m_havePrevPlayer && dt > 1e-4f) body.velocity = {(now.x - m_prevPlayer.x) / dt, (now.y - m_prevPlayer.y) / dt};
            m_prevPlayer = now;
            m_havePrevPlayer = true;
            focus.push_back(body.pos);
        }
    } else {
        const glm::vec3 c = engine.GetCamera().position;
        const glm::vec3 f = engine.GetCamera().target;
        focus.push_back({c.x, c.z});
        focus.push_back({f.x, f.z});
        m_havePrevPlayer = false;
    }
    m_world->SetPlayer(body);
    if (!focus.empty()) m_world->SetFocus(focus);
}

void CityDemo::UpdateCameraModes(Engine& engine, Testbed& testbed, float dt) {
    Camera& cam = engine.GetCamera();
    if (m_mode != Mode::Showcase || !m_timelinePaused) m_modeTime += dt;
    if (m_editorCamera && m_mode == Mode::Explore) {
        Input& in = engine.GetInput();
        const float speed = m_editorCamHeight * 0.8f * dt;
        if (!ImGui::GetIO().WantCaptureKeyboard) {
            if (in.IsKeyDownRaw(GLFW_KEY_W)) m_editorCamXZ.y += speed;
            if (in.IsKeyDownRaw(GLFW_KEY_S)) m_editorCamXZ.y -= speed;
            if (in.IsKeyDownRaw(GLFW_KEY_D)) m_editorCamXZ.x += speed;
            if (in.IsKeyDownRaw(GLFW_KEY_A)) m_editorCamXZ.x -= speed;
            if (in.IsKeyDownRaw(GLFW_KEY_Q)) m_editorCamHeight = std::min(m_editorCamHeight * (1.0f + dt), 700.0f);
            if (in.IsKeyDownRaw(GLFW_KEY_E)) m_editorCamHeight = std::max(m_editorCamHeight * (1.0f - dt), 25.0f);
        }
        if (!ImGui::GetIO().WantCaptureMouse) m_editorCamHeight = std::clamp(m_editorCamHeight * (1.0f - in.ScrollDelta() * 0.1f), 25.0f, 700.0f);
        cam.position = glm::vec3(m_editorCamXZ.x, m_editorCamHeight, m_editorCamXZ.y - 0.01f);
        cam.target = glm::vec3(m_editorCamXZ.x, 0.0f, m_editorCamXZ.y);
        cam.fovDegrees = 50.0f;
        return;
    }
    if (m_mode == Mode::Menu) {
        m_menuAngle += dt * 0.07f;
        const glm::vec3 centre(210.0f, 0.0f, 200.0f);
        cam.position = centre + glm::vec3(std::cos(m_menuAngle) * 330.0f, 90.0f + 20.0f * std::sin(m_menuAngle * 2.0f), std::sin(m_menuAngle) * 330.0f);
        cam.target = centre + glm::vec3(0.0f, 6.0f, 0.0f);
        cam.fovDegrees = 52.0f;
    } else if (m_mode == Mode::Showcase && !m_showcase.shots.empty()) {
        const ShowcaseState st = m_showcase.Evaluate(static_cast<float>(m_modeTime));
        cam.position = st.pose.position;
        cam.target = st.pose.target;
        cam.up = st.pose.up;
        if (st.trackPlayer) {
            glm::vec3 target;
            glm::quat rotation;
            const Entity subject = m_driver.InVehicle() ? m_driver.vehicle : m_driver.player;
            if (engine.GetEntityTransform(subject, target, rotation) && glm::distance(target, cam.position) > 0.1f) {
                cam.target = target + glm::vec3(0,1.1f,0);
                if (std::abs(glm::dot(cam.Forward(), cam.up)) > 0.98f) cam.up = {0,0,1};
            }
        }
        if (auto* tracer = engine.GetRenderer().GetPathTracer()) {
            const bool authored = st.pose.focusDistance >= 0.0f || st.pose.fStop >= 0.0f;
            if (authored && !m_lensOwned) {
                m_savedDof = tracer->settings.depthOfField;
                m_savedFocus = tracer->settings.focusDistance;
                m_savedFStop = tracer->settings.fStop;
                m_lensOwned = true;
            }
            if (m_lensOwned) {
                tracer->settings.depthOfField = authored || m_savedDof;
                tracer->settings.focusDistance = st.pose.focusDistance >= 0 ? st.pose.focusDistance : m_savedFocus;
                tracer->settings.fStop = st.pose.fStop > 0 ? std::clamp(st.pose.fStop, 0.7f, 24.0f) : m_savedFStop;
            }
        }
        cam.fovDegrees = st.pose.fovDegrees;
        m_fade = st.blackAlpha;
        m_shotName = m_showcase.shots[std::min<size_t>(st.shot, m_showcase.shots.size() - 1)].name;
        if (m_sim) {
            m_sim->SetClockHours(st.hour);
            m_sim->SetWeather({st.rain, 0.0f});
        }
        if (st.finished) SetMode(engine, testbed, Mode::Menu);
    } else if (m_mode == Mode::Benchmark) {
        // Repeatable route: a loop along Main Street at street level, then an aerial sweep.
        const float t = static_cast<float>(m_modeTime);
        const float period = 40.0f;
        const float u = std::fmod(t, period) / period;
        if (u < 0.5f) {
            const float x = 10.0f + 380.0f * (u * 2.0f);
            cam.position = glm::vec3(x, 5.5f, 186.0f);
            cam.target = glm::vec3(x + 60.0f, 3.0f, 190.0f);
            cam.fovDegrees = 62.0f;
        } else {
            const float a = (u - 0.5f) * 2.0f * 6.2831853f;
            cam.position = glm::vec3(210.0f + std::cos(a) * 260.0f, 85.0f, 200.0f + std::sin(a) * 260.0f);
            cam.target = glm::vec3(210.0f, 6.0f, 200.0f);
            cam.fovDegrees = 55.0f;
        }
        if (m_sim) m_sim->SetClockHours(m_hourSlider);
    }
}

void CityDemo::Update(Engine& engine, Testbed& testbed, float dt) {
    if (!m_started || !m_world) return;
    if (m_options.editSelfTest) {
        m_selfTestTime += dt;
        if (m_selfTestStage == 0 && m_selfTestTime > 2.0) {
            // new road across the park block + a signal toggle + a destination, then a live rebuild
            const size_t roads = m_editor->Desc().roads.size();
            const RoadId r = m_editor->PlaceRoad({95.0f, 300.0f}, {95.0f, 410.0f});   // already exists -> must be rejected
            const RoadId r2 = m_editor->PlaceRoad({150.0f, 190.0f}, {150.0f, 300.0f}, 1);  // split-free new street from Main St into the park
            const PoiId poi = m_editor->AddPoi({150.0f, 250.0f}, PoiKind::Park, false);
            Log::Info("City edit self-test: duplicate road {} ({}), new road {} ({}), poi {}, roads {} -> {}", r == kNone ? "rejected" : "ACCEPTED", m_editor->LastError(),
                      r2 == kNone ? "rejected" : "accepted", r2 == kNone ? m_editor->LastError() : "ok", poi, roads, m_editor->Desc().roads.size());
            m_editorNeedsApply = true;
            m_selfTestStage = 1;
        } else if (m_selfTestStage == 1 && m_selfTestTime > 4.0) {
            Log::Info("City edit self-test: after rebuild {} static entities, {} triangles, {} vehicles + {} pedestrians; undo: {}", m_static.size(), m_geometry.stats.triangles,
                      m_world->Stats().vehicleEntities, m_world->Stats().pedEntities, m_editor->Undo() ? "ok" : "failed");
            m_editorNeedsApply = true;
            m_selfTestStage = 2;
        } else if (m_selfTestStage == 2 && m_selfTestTime > 6.0) {
            Log::Info("City edit self-test: after undo + rebuild {} static entities, {} triangles", m_static.size(), m_geometry.stats.triangles);
            m_editorCamera = true;
            m_selfTestStage = 3;
        } else if (m_selfTestStage == 3 && m_selfTestTime > 8.0) {   // the top-down camera has settled
            m_editorCheckPassed = CheckEditorMouse(engine);
            m_editorCamera = false;
            m_selfTestStage = 4;
        }
    }
    if (m_options.soak) SoakTick(engine, testbed, dt);
    if (m_editorNeedsApply) {
        const auto applyStart = std::chrono::steady_clock::now();
        ApplyEditedCity(engine, testbed);
        Log::Info("[CityRebuild] full city rebuild took {:.1f} ms on the main thread", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - applyStart).count());
    }
    Input& input = engine.GetInput();
    if (input.IsKeyPressed(GLFW_KEY_F8)) m_showTimeline = !m_showTimeline;
    if (input.IsKeyPressed(GLFW_KEY_F7)) m_showStats = !m_showStats;
    if (input.IsKeyPressed(GLFW_KEY_F6)) m_showEditor = !m_showEditor;
    if (m_mode != Mode::Menu && !engine.GetInput().IsKeyPressedRaw(GLFW_KEY_LEFT_CONTROL) && input.IsKeyPressedRaw(GLFW_KEY_F10)) SetMode(engine, testbed, Mode::Menu);
    m_frameMsAvg = m_frameMsAvg * 0.95f + static_cast<float>(engine.GetFrameStats().frameMs) * 0.05f;
    if (m_mode != Mode::Explore || m_editorCamera) UpdateCameraModes(engine, testbed, dt);
    else UpdateExploreCamera(engine, dt);
    FeedPlayer(engine, testbed, dt);
    SyncTrafficOwnership(engine);
    m_world->Update(dt);
    SyncEnvironment(engine);
    SyncAgents(engine);
    SyncSignals(engine);
    SyncVehicleDamage(engine, dt);
    UpdateDetailLod(engine);
    SyncAudio(engine, dt);
}

CitySurface CityDemo::SurfaceAt(const glm::vec3& p) const {
    const city::Vec2 q(p.x, p.z);
    auto inside = [&](const std::vector<DistrictDesc::Rect>& rects) {
        return std::any_of(rects.begin(), rects.end(), [&](const DistrictDesc::Rect& r) { return q.x >= r.min.x && q.x <= r.max.x && q.y >= r.min.y && q.y <= r.max.y; });
    };
    if (m_sim)
        for (const city::Road& r : m_sim->Network().Roads()) {
            const city::Vec2 ab = r.b - r.a;
            const float t = std::clamp(glm::dot(q - r.a, ab) / std::max(1e-4f, glm::dot(ab, ab)), 0.0f, 1.0f);
            if (glm::distance(q, r.a + ab * t) <= r.halfWidth) return CitySurface::Asphalt;
        }
    if (inside(m_district.parks)) return CitySurface::Grass;
    if (inside(m_district.sand)) return CitySurface::Gravel;
    return CitySurface::Concrete;
}

void CityDemo::SyncAudio(Engine& engine, float dt) {
    AudioEngine& audio = engine.GetAudio();
    if (!audio.Ready()) { m_world->TakeAudioEvents(); return; }
    Registry& reg = engine.GetRegistry();
    std::vector<CityVehicleSound> vehicles;
    reg.Each<CityVehicleVisual, TransformComponent>([&](Entity e, CityVehicleVisual& v, TransformComponent& t) {
        const CityAgentComponent* agent = reg.TryGet<CityAgentComponent>(e);
        const AudioSourceComponent* source = reg.TryGet<AudioSourceComponent>(e);
        if (!agent) return;
        CityVehicleSound s;
        s.id = agent->persistentId;
        s.position = t.position + glm::vec3(0.0f, 0.4f, 0.0f);
        s.velocity = t.rotation * glm::vec3(0.0f, 0.0f, v.speed);
        s.speed = v.speed;
        s.parked = v.parked;
        s.engineEmitter = source ? source->emitter : 0;
        vehicles.push_back(s);
    });
    const float rain = m_sim->GetWeather().rain;
    m_cityAudio.Update(audio, audio.ListenerPosition(), vehicles, rain, dt);
    for (const CityAudioEvent& ev : m_world->TakeAudioEvents()) {
        if (ev.kind == CityAudioEventKind::Horn) m_cityAudio.Horn(audio, ev.position + glm::vec3(0, 0.8f, 0));
        else if (ev.kind == CityAudioEventKind::Footstep) m_cityAudio.Footstep(audio, ev.position, SurfaceAt(ev.position), rain);
        else if (ev.kind == CityAudioEventKind::Impact) {
            const glm::vec3 pos = ev.position;
            audio.Play("mage://impact/1", 0.35f, 1.0f, false, &pos);
        }
    }
}

std::string CityDemo::SummaryLine() const {
    if (!m_world) return "City: not loaded";
    const CityWorldStats& s = m_world->Stats();
    const CityAudioStats& a = m_cityAudio.Stats();
    return std::format("City: {} vehicles + {} pedestrians loaded, {} spawned / {} despawned, sim step {:.2f} ms, {} static entities, clock {:.2f} h; "
                       "audio: {} tyre loops, {} footsteps, {} horns, {} brake squeals; detail LOD: {} of {} hidden",
                       s.vehicleEntities, s.pedEntities, s.spawned, s.despawned, m_sim->LastStep().totalUs / 1000.0, m_static.size(), m_sim->ClockHours(),
                       a.tyreEmitters, a.footsteps, a.horns, a.squeals, m_detailHidden, m_detail.size());
}

// ------------------------------------------------------------------------------------------------ UI

void CityDemo::DrawUI(Engine& engine, Testbed& testbed) {
    if (!m_started) return;
    if (m_fade > 0.001f) {
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize, IM_COL32(0, 0, 0, static_cast<int>(std::clamp(m_fade, 0.0f, 1.0f) * 255.0f)));
    }
    if (m_mode == Mode::Menu) DrawMenu(engine, testbed);
    if (m_mode == Mode::Showcase && !m_shotName.empty() && m_fade < 0.5f) {
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        dl->AddText(nullptr, 34.0f, ImVec2(ds.x * 0.05f, ds.y * 0.88f), IM_COL32(255, 255, 255, 235), m_shotName.c_str());
        dl->AddText(nullptr, 20.0f, ImVec2(ds.x * 0.05f, ds.y * 0.84f), IM_COL32(230, 200, 120, 220), "MAGE  |  PROJECT METROPOLIS");
    }
    if (m_mode == Mode::Explore && !m_editorCamera) {
        const char* prompt = m_driver.InVehicle() ? "F / Y  Exit when stopped" :
            m_driver.phase == DriverPhase::OnFoot ? "F / Y  Drive a stopped car    Alt+F / LB+Y  Ride" : "F / Y  Cancel entry";
        ImGui::GetForegroundDrawList()->AddText({24, ImGui::GetIO().DisplaySize.y - 40}, IM_COL32(255,255,255,245), prompt);
        if (m_driver.InVehicle() && m_playerDamage > 0.02f)
            ImGui::GetForegroundDrawList()->AddText({24, ImGui::GetIO().DisplaySize.y - 64}, IM_COL32(255, 170, 90, 245),
                                                    std::format("Vehicle damage {:.0f}%", m_playerDamage * 100.0f).c_str());
    }
    if (m_showStats && m_mode != Mode::Menu) DrawStats(engine);
    if (m_showEditor) DrawEditor(engine, testbed);
    if (m_showTimeline && !m_showcase.shots.empty()) {
        if (ImGui::Begin("Showcase Timeline", &m_showTimeline, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (m_mode != Mode::Showcase && ImGui::Button("Preview sequence")) SetMode(engine, testbed, Mode::Showcase);
            ImGui::Checkbox("Pause", &m_timelinePaused);
            float time = static_cast<float>(m_modeTime);
            if (ImGui::SliderFloat("Time (s)", &time, 0.0f, m_showcase.TotalDuration())) m_modeTime = time;
            ImGui::SliderInt("Shot", &m_timelineShot, 0, static_cast<int>(m_showcase.shots.size()) - 1);
            auto& shot = m_showcase.shots[m_timelineShot];
            ImGui::TextUnformatted(shot.name.c_str());
            ImGui::SliderFloat("Fade (s)", &shot.fade, 0.0f, shot.duration * 0.5f);
            ImGui::Checkbox("Track player", &shot.trackPlayer);
            m_timelineKey = std::min(m_timelineKey, static_cast<int>(shot.path.keys.size()) - 1);
            ImGui::SliderInt("Key", &m_timelineKey, 0, static_cast<int>(shot.path.keys.size()) - 1);
            auto& key = shot.path.keys[m_timelineKey];
            ImGui::DragFloat3("Position", &key.position.x, 0.25f);
            ImGui::DragFloat3("Look at", &key.target.x, 0.25f);
            ImGui::Checkbox("Use rotation", &key.useRotation);
            if (key.useRotation) ImGui::DragFloat4("Quaternion (xyzw)", &key.rotation.x, 0.01f);
            ImGui::SliderFloat("Field of view", &key.fovDegrees, 15.0f, 110.0f);
            ImGui::DragFloat("Focus distance (-1 default)", &key.focusDistance, 0.1f, -1.0f, 500.0f);
            ImGui::DragFloat("f-stop (-1 default)", &key.fStop, 0.05f, -1.0f, 24.0f);
            if (ImGui::Button("Export showcase_edited.json") && shot.path.Valid()) {
                std::ofstream file("showcase_edited.json", std::ios::binary);
                file << m_showcase.Serialize();
                if (!file) Log::Warn("Could not export showcase_edited.json");
            }
        }
        ImGui::End();
    }
}

void CityDemo::DrawMenu(Engine& engine, Testbed& testbed) {
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float scale = std::clamp(ds.y / 900.0f, 0.75f, 1.8f);
    // styled panel: dark glass, rounded corners, warm accent
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * scale, 24.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * scale, 10.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.05f, 0.07f, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.15f, 0.19f, 0.9f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.62f, 0.22f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.95f, 0.72f, 0.3f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.85f, 0.62f, 0.22f, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.07f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.0f, 0.5f));
    ImGui::Begin("##citymenu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::SetWindowFontScale(2.6f * scale);
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.38f, 1.0f), "MAGE");
    ImGui::SetWindowFontScale(1.25f * scale);
    ImGui::TextColored(ImVec4(0.8f, 0.85f, 0.92f, 1.0f), "PROJECT METROPOLIS");
    ImGui::SetWindowFontScale(0.95f * scale);
    ImGui::TextDisabled("A living coastal city, simulated and rendered in real time");
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 4.0f), ImVec2(p.x + 120.0f * scale, p.y + 7.0f), IM_COL32(217, 158, 56, 255), 2.0f);
        ImGui::Dummy(ImVec2(0, 16.0f * scale));
    }
    ImGui::SetWindowFontScale(1.45f * scale);
    const ImVec2 sz(340.0f * scale, 46.0f * scale);
    if (ImGui::Button("Explore", sz)) SetMode(engine, testbed, Mode::Explore);
    if (ImGui::Button("Cinematic Showcase", sz)) SetMode(engine, testbed, Mode::Showcase);
    if (ImGui::Button("Benchmark", sz)) SetMode(engine, testbed, Mode::Benchmark);
    if (ImGui::Button(m_showSettings ? "Settings (hide)" : "Settings", sz)) m_showSettings = !m_showSettings;
    if (ImGui::Button("City Editor", sz)) { m_showEditor = true; }
    if (ImGui::Button("Quit", sz)) m_quit = true;
    if (m_showSettings) {
        ImGui::SetWindowFontScale(1.0f * scale);
        ImGui::Separator();
        ImGui::SliderFloat("Time of day", &m_hourSlider, 0.0f, 24.0f, "%.1f h");
        ImGui::SliderFloat("Rain", &m_rainSlider, 0.0f, 1.0f);
        ImGui::SliderFloat("Clock speed", &m_clockScale, 0.0f, 600.0f, "%.0fx");
        ImGui::SliderInt("Vehicles", &m_settingsVehicles, 0, 400);
        ImGui::SliderInt("Pedestrians", &m_settingsPeds, 0, 800);
        if (ImGui::Button("Apply (reloads the city)")) m_editorNeedsApply = true, m_editorMessage.clear();
    }
    ImGui::SetWindowFontScale(0.9f * scale);
    ImGui::Dummy(ImVec2(0, 6.0f * scale));
    ImGui::TextDisabled("WASD move   Shift run   Space jump   F car   F6 editor   F7 stats   F10 menu");
    ImGui::End();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(5);
}

void CityDemo::DrawStats(Engine& engine) {
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##citystats", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs);
    const CityWorldStats& s = m_world->Stats();
    const auto& fs = engine.GetFrameStats();
    ImGui::Text("MAGE | Project Metropolis  [%s]", m_mode == Mode::Explore ? "Explore" : m_mode == Mode::Showcase ? "Showcase" : m_mode == Mode::Benchmark ? "Benchmark" : "Menu");
    ImGui::Text("%.0f FPS  (%.2f ms avg)", fs.fps, m_frameMsAvg);
    ImGui::Text("Vehicles %d   Pedestrians %d   sim %.2f ms", s.vehicleEntities, s.pedEntities, m_sim->LastStep().totalUs / 1000.0);
    ImGui::Text("Clock %02d:%02d   rain %.1f", static_cast<int>(m_sim->ClockHours()) % 24, static_cast<int>(std::fmod(m_sim->ClockHours(), 1.0) * 60.0), m_sim->GetWeather().rain);
    ImGui::Text("%zu static entities, %zu tris", m_static.size(), m_geometry.stats.triangles);
    ImGui::End();
}

} // namespace mage
