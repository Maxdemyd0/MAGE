// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scripting/ScriptHost.h"
#include <cmath>

#include "assets/AssetManager.h"
#include "audio/AudioEngine.h"
#include "core/Engine.h"
#include "navigation/NavWorld.h"
#include "core/Log.h"
#include "physics/PhysicsWorld.h"

#include <string_view>

#ifdef MAGE_HAS_DOTNET
#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <nethost.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

namespace mage {

using namespace interop;

// ============================================================================ Native API for C#
namespace {

Engine* s_engine = nullptr;

glm::vec3 ToGlm(const NVec3& v) { return glm::vec3(v.x, v.y, v.z); }
glm::quat ToGlm(const NQuat& q) { return glm::quat(q.w, q.x, q.y, q.z); }
NVec3 ToNative(const glm::vec3& v) { return NVec3{v.x, v.y, v.z}; }
NQuat ToNative(const glm::quat& q) { return NQuat{q.x, q.y, q.z, q.w}; }

void Native_Log(int32_t level, const char* message) {
    const std::string_view text = message ? message : "";
    switch (level) {
        case 0: Log::Trace("[C#] {}", text); break;
        case 2: Log::Warn("[C#] {}", text); break;
        case 3: Log::Error("[C#] {}", text); break;
        default: Log::Info("[C#] {}", text); break;
    }
}

void Native_GetEntityTransform(uint32_t entity, NVec3* outPosition, NQuat* outRotation) {
    glm::vec3 p(0.0f);
    glm::quat r(1.0f, 0.0f, 0.0f, 0.0f);
    s_engine->GetEntityTransform(entity, p, r);
    if (outPosition) *outPosition = ToNative(p);
    if (outRotation) *outRotation = ToNative(r);
}

void Native_SetEntityTransform(uint32_t entity, const NVec3* position, const NQuat* rotation) {
    glm::vec3 p(0.0f);
    glm::quat r(1.0f, 0.0f, 0.0f, 0.0f);
    s_engine->GetEntityTransform(entity, p, r);
    if (position) p = ToGlm(*position);
    if (rotation) r = glm::normalize(ToGlm(*rotation));
    s_engine->SetEntityTransform(entity, p, r);
}

void Native_ApplyVehicleInput(uint32_t entity, float throttle, float steering, float brake, float handBrake) {
    if (auto* v = s_engine->GetRegistry().TryGet<VehicleComponent>(entity)) {
        v->throttle = throttle;
        v->steering = steering;
        v->brake = brake;
        v->handBrake = handBrake;
    }
}

int32_t Native_GetVehicleState(uint32_t entity, NVehicleState* out) {
    const auto* v = s_engine->GetRegistry().TryGet<VehicleComponent>(entity);
    if (!v || !out) return 0;
    const VehicleTelemetry t = s_engine->GetPhysics().GetVehicleTelemetry(v->vehicle);
    *out = NVehicleState{t.speedKmh, t.forwardSpeed, t.engineRPM, t.gear, t.wheelsInContact};
    return 1;
}

int32_t Native_RaycastWorld(const NVec3* origin, const NVec3* direction, float maxDistance, uint32_t ignoreEntity,
                            NRaycastHit* outHit) {
    if (!origin || !direction) return 0;
    glm::vec3 dir = ToGlm(*direction);
    const float len = glm::length(dir);
    if (len < 1e-6f) return 0;
    dir /= len;

    BodyHandle ignore = InvalidBody;
    if (const auto* rb = s_engine->GetRegistry().TryGet<RigidBodyComponent>(ignoreEntity)) ignore = rb->body;
    else if (const auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(ignoreEntity)) ignore = s_engine->GetPhysics().GetCharacterBody(c->character);

    RaycastHit hit;
    if (!s_engine->GetPhysics().Raycast(ToGlm(*origin), dir, maxDistance, hit, ignore)) return 0;
    if (outHit) {
        const auto entity = static_cast<Entity>(hit.userData);
        *outHit = NRaycastHit{ToNative(hit.point), ToNative(hit.normal), hit.distance,
                              s_engine->GetRegistry().Valid(entity) ? entity : NullEntity};
    }
    return 1;
}

uint32_t Native_SpawnEntity(const char* mesh, const NVec3* position, const NQuat* rotation, const NVec3* scale,
                            int32_t dynamic) {
    SpawnDesc d;
    d.name = mesh ? std::string("Spawned_") + mesh : "Spawned";
    d.mesh = mesh ? mesh : "cube";
    if (position) d.position = ToGlm(*position);
    if (rotation) d.rotation = glm::normalize(ToGlm(*rotation));
    if (scale) d.scale = ToGlm(*scale);
    d.albedo = glm::vec3(0.9f, 0.55f, 0.15f);
    d.roughness = 0.5f;
    d.physics = dynamic ? SpawnPhysics::Dynamic : SpawnPhysics::Static;
    return s_engine->SpawnPrimitive(d);
}

void Native_DestroyEntity(uint32_t entity) { s_engine->DestroyEntity(entity); }
int32_t Native_IsKeyDown(int32_t key) { return s_engine->GetInput().IsKeyDown(key) ? 1 : 0; }
int32_t Native_IsKeyPressed(int32_t key) { return s_engine->GetInput().IsKeyPressed(key) ? 1 : 0; }
int32_t Native_EntityExists(uint32_t entity) { return s_engine->GetRegistry().Valid(entity) ? 1 : 0; }

uint32_t Native_SpawnModel(const char* path, const NVec3* position, const NQuat* rotation, const NVec3* scale, int32_t physics) {
    if (!path) return NullEntity;
    SpawnDesc d;
    d.model = path;
    d.name = path;
    if (position) d.position = ToGlm(*position);
    if (rotation) d.rotation = glm::normalize(ToGlm(*rotation));
    if (scale) d.scale = ToGlm(*scale);
    d.physics = physics == 3 ? SpawnPhysics::Character : physics == 2 ? SpawnPhysics::Dynamic : physics == 1 ? SpawnPhysics::Static : SpawnPhysics::None;
    return s_engine->SpawnPrimitive(d);
}
int32_t Native_SetEntityTexture(uint32_t entity, int32_t slot, const char* path) {
    auto* m = s_engine->GetRegistry().TryGet<MeshComponent>(entity);
    if (!m || slot < 0 || slot > 3) return 0;
    const bool srgb = slot == 0 || slot == 3;
    const TextureHandle h = path && *path ? s_engine->GetAssets().LoadTexture(path, srgb) : 0;
    if (path && *path && h == 0) return 0;
    uint32_t* slots[] = {&m->baseColorTexture, &m->metallicRoughnessTexture, &m->normalTexture, &m->emissiveTexture};
    *slots[slot] = h;
    return 1;
}
uint32_t Native_PlayAudio(const char* path, float volume, float pitch, int32_t loop, const NVec3* position) {
    if (!path) return 0;
    const glm::vec3 p = position ? ToGlm(*position) : glm::vec3(0.0f);
    return s_engine->GetAudio().Play(s_engine->GetAssets().Resolve(path), volume, pitch, loop != 0, position ? &p : nullptr);
}
void Native_StopAudio(uint32_t sound) { s_engine->GetAudio().Stop(sound); }
int32_t Native_LoadFont(const char* path, float size) { return path ? s_engine->LoadFont(path, size) : 0; }
void Native_DrawLabel(const char* text, float x, float y, float size, uint32_t c, int32_t font) {
    if (text) s_engine->DrawLabel(text, {x, y}, size, glm::vec4((c >> 24) & 255, (c >> 16) & 255, (c >> 8) & 255, c & 255) / 255.0f, font);
}

int32_t Native_PlayAnimation(uint32_t entity, const char* clip, float fade, int32_t loop, float speed) {
    return clip && s_engine->PlayAnimation(entity, clip, fade, loop != 0, speed) ? 1 : 0;
}
void Native_StopAnimation(uint32_t entity) {
    if (auto* a = s_engine->GetRegistry().TryGet<AnimatorComponent>(entity)) a->playing = false;
}
int32_t Native_LoadAnimations(uint32_t entity, const char* path) { return path ? s_engine->LoadAnimations(entity, path) : -1; }
int32_t Native_AnimationState(uint32_t entity, float* time, float* duration) {
    const auto* a = s_engine->GetRegistry().TryGet<AnimatorComponent>(entity);
    const auto* mc = s_engine->GetRegistry().TryGet<ModelComponent>(entity);
    const Model* model = a && mc ? s_engine->GetAssets().GetModel(mc->model) : nullptr;
    if (!model) return -1;
    const bool valid = a->clip >= 0 && a->clip < static_cast<int>(model->rig.clips.size());
    if (time) *time = a->time;
    if (duration) *duration = valid ? model->rig.clips[static_cast<size_t>(a->clip)].duration : 0.0f;
    return valid && a->playing ? 1 : 0;
}
void Native_SetAnimation(uint32_t entity, float speed, int32_t inPlace) {
    if (auto* a = s_engine->GetRegistry().TryGet<AnimatorComponent>(entity)) {
        if (std::isfinite(speed)) a->speed = speed;
        a->inPlace = inPlace != 0;
    }
}
int32_t Native_BonePosition(uint32_t entity, const char* bone, NVec3* position, NQuat* rotation) {
    glm::mat4 m;
    if (!bone || !s_engine->GetBoneTransform(entity, bone, m)) return 0;
    const JointPose p = JointPose::FromMatrix(m);
    if (position) *position = NVec3{p.translation.x, p.translation.y, p.translation.z};
    if (rotation) *rotation = NQuat{p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w};
    return 1;
}

void Native_SetCharacterMove(uint32_t entity, const NVec3* velocity, int32_t jump) {
    if (auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(entity); c && velocity) {
        c->moveVelocity = ToGlm(*velocity);
        c->jump |= jump != 0;
    }
}
int32_t Native_GetCharacterState(uint32_t entity, NCharacterState* out) {
    const auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(entity);
    if (!c || !out) return 0;
    *out = NCharacterState{ToNative(c->velocity), ToNative(c->groundNormal), c->landingSpeed, c->impactSpeed,
                           s_engine->GetRegistry().Valid(c->impactEntity) ? c->impactEntity : NullEntity,
                           (c->character != InvalidCharacter ? 1 : 0) | (c->grounded ? 2 : 0) | (c->sliding ? 4 : 0) | (c->knockedDown > 0.0f ? 8 : 0)};
    return 1;
}
int32_t Native_SetCharacterEnabled(uint32_t entity, int32_t enabled, const NVec3* position) {
    return s_engine->SetCharacterEnabled(entity, enabled != 0, position ? ToGlm(*position) : glm::vec3(0.0f)) ? 1 : 0;
}
void Native_SetCharacterOptions(uint32_t entity, float jumpSpeed, float knockdownSpeed, int32_t autoAnimate) {
    if (auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(entity)) {
        if (jumpSpeed >= 0.0f) c->jumpSpeed = jumpSpeed;
        if (knockdownSpeed >= 0.0f) c->knockdownSpeed = knockdownSpeed;
        if (autoAnimate >= 0) c->autoAnimate = autoAnimate != 0;
    }
}
int32_t Native_Crouch(uint32_t entity, int32_t request) {
    auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(entity);
    if (!c) return 0;
    if (request >= 0) c->crouchRequested = request != 0;
    return c->crouched ? 1 : 0;
}
void Native_GetGamepadStick(int32_t right, float* x, float* y) {
    const glm::vec2 stick = s_engine->GetInput().GamepadStick(right != 0);
    *x = stick.x;
    *y = stick.y;
}
int32_t Native_IsGamepadButton(int32_t button, int32_t pressed) {
    return pressed ? s_engine->GetInput().IsGamepadPressed(button) : s_engine->GetInput().IsGamepadDown(button);
}
int32_t Native_ApplyImpulse(uint32_t entity, const NVec3* impulse) {
    const auto* body = s_engine->GetRegistry().TryGet<RigidBodyComponent>(entity);
    if (!impulse || !body || body->motion != BodyMotion::Dynamic) return 0;
    const auto v = ToGlm(*impulse);
    if (glm::any(glm::isnan(v)) || glm::any(glm::isinf(v))) return 0;
    s_engine->GetPhysics().AddImpulse(body->body, v);
    return 1;
}
int32_t Native_DriverState(uint32_t entity, uint32_t* vehicle) {
    const auto* c = s_engine->GetRegistry().TryGet<CharacterComponent>(entity);
    *vehicle = c ? c->interactionVehicle : NullEntity;
    return c ? static_cast<int32_t>(c->driverPhase) : 0;
}
float Native_CameraFov(float degrees) {
    auto& camera = s_engine->GetCamera();
    if (degrees > 0.0f) camera.fovDegrees = std::clamp(degrees, 30.0f, 105.0f);
    return camera.fovDegrees;
}
void Native_KnockDown(uint32_t entity, const NVec3* velocity, float seconds) {
    s_engine->KnockDown(entity, velocity ? ToGlm(*velocity) : glm::vec3(0.0f), seconds);
}
uint32_t Native_GetCamera(NVec3* position, NVec3* forward) {
    if (position) *position = ToNative(s_engine->GetCamera().position);
    if (forward) *forward = ToNative(s_engine->GetCamera().Forward());
    return s_engine->GetCameraTarget();
}
void Native_SetCameraTarget(uint32_t entity) {
    if (s_engine->GetRegistry().Valid(entity)) s_engine->SetCameraTarget(entity);
}

int32_t Native_NavMoveTo(uint32_t entity, const NVec3* target, float speed, float stopDistance) {
    return target && s_engine->NavigateTo(entity, ToGlm(*target), speed, stopDistance) ? 1 : 0;
}
void Native_NavStop(uint32_t entity) { s_engine->StopNavigation(entity); }
int32_t Native_NavStatus(uint32_t entity) { return s_engine->NavigationStatus(entity); }
int32_t Native_NavFindPath(const NVec3* from, const NVec3* to, NVec3* out, int32_t maxPoints, int32_t* result) {
    if (result) *result = 0;
    if (!from || !to) return 0;
    std::vector<glm::vec3> points;
    const NavPathResult r = s_engine->GetNavigation().FindPath(ToGlm(*from), ToGlm(*to), points);
    if (result) *result = static_cast<int32_t>(r);
    const auto n = static_cast<int32_t>(points.size());
    for (int32_t i = 0; out && i < n && i < maxPoints; ++i) out[i] = ToNative(points[static_cast<size_t>(i)]);
    return n;
}
int32_t Native_NavRandomPoint(const NVec3* center, float radius, NVec3* out) {
    glm::vec3 p;
    if (!center || !out || !s_engine->GetNavigation().RandomPoint(ToGlm(*center), radius, p)) return 0;
    *out = ToNative(p);
    return 1;
}
int32_t Native_NavNearestPoint(const NVec3* point, NVec3* out) {
    glm::vec3 p;
    if (!point || !out || !s_engine->GetNavigation().NearestPoint(ToGlm(*point), p)) return 0;
    *out = ToNative(p);
    return 1;
}
int32_t Native_AttachScript(uint32_t entity, const char* className) { return className && s_engine->AttachScript(entity, className) ? 1 : 0; }

// ---- Environment and audio (interop v6) ----
void Native_EnvGetState(NEnvState* out) {
    if (!out) return;
    *out = {};
    if (!s_engine->EnvironmentEnabled()) return;
    const EnvironmentState& st = s_engine->GetEnvironment().State();
    out->timeOfDay = static_cast<float>(st.timeOfDay);
    out->dayOfYear = st.dayOfYear;
    out->sunDirection = ToNative(st.sunDirection);
    out->weather = static_cast<int32_t>(st.currentWeather);
    out->targetWeather = static_cast<int32_t>(st.targetWeather);
    out->rain = st.rain;
    out->snow = st.snow;
    out->wind = ToNative(st.wind);
    out->temperature = st.airTemperature;
    out->humidity = st.humidity;
    out->visibility = st.visibility;
    out->wetness = st.averageWetness;
    out->lightning = st.lightningFlash;
    out->timeScale = s_engine->GetEnvironment().Config().clock.timeScale;
}
void Native_EnvSetTime(float hours) { s_engine->GetEnvironment().SetTimeOfDay(hours); }
void Native_EnvSetTimeScale(float scale) { s_engine->GetEnvironment().SetTimeScale(scale); }
void Native_EnvSetWeather(int32_t type, float seconds) {
    if (type >= 0 && type < static_cast<int32_t>(WeatherType::Count)) s_engine->GetEnvironment().SetWeather(static_cast<WeatherType>(type), seconds);
}
void Native_EnvSampleSurface(const NVec3* p, NSurfaceSample* out) {
    if (!p || !out) return;
    const SurfaceSample s = s_engine->GetEnvironment().SampleSurface(ToGlm(*p));
    *out = {s.valid ? 1 : 0, s.exposed ? 1 : 0, s.wetness, s.puddle, s.snow, s.temperature, s.friction, s.material};
}
void Native_EnvSampleWater(const NVec3* p, NWaterSample* out) {
    if (!p || !out) return;
    const WaterSample w = s_engine->GetEnvironment().SampleWater(ToGlm(*p));
    *out = {w.inside ? 1 : 0, w.surfaceHeight, w.depth, ToNative(w.normal)};
}
void Native_EnvLightning(const NVec3* p) { if (p) s_engine->GetEnvironment().TriggerLightning(ToGlm(*p)); }
uint32_t Native_AudioCreate(const char* file, const NVec3* p, float volume, float pitch, int32_t flags, float minD, float maxD, int32_t bus) {
    if (!file) return 0;
    EmitterDesc d;
    d.file = file;
    d.volume = volume;
    d.pitch = pitch;
    d.loop = (flags & 1) != 0;
    d.spatial = (flags & 2) != 0;
    d.outdoor = (flags & 4) != 0;
    d.occlusion = (flags & 8) != 0;
    d.destroyWhenDone = !d.loop;
    d.bus = bus >= 0 && bus < static_cast<int32_t>(AudioBus::Count) ? static_cast<AudioBus>(bus) : AudioBus::Effects;
    if (p) d.position = ToGlm(*p);
    d.attenuation.minDistance = std::max(minD, 0.1f);
    d.attenuation.maxDistance = std::max(maxD, d.attenuation.minDistance + 1.0f);
    return s_engine->GetAudio().CreateEmitter(d);
}
void Native_AudioUpdate(uint32_t h, const NVec3* p, float volume, float pitch) {
    AudioEngine& a = s_engine->GetAudio();
    if (p) a.SetEmitterTransform(h, ToGlm(*p), {0, 0, 1});
    a.SetEmitterVolume(h, volume);
    a.SetEmitterPitch(h, pitch);
}
void Native_AudioDestroy(uint32_t h) { s_engine->GetAudio().DestroyEmitter(h); }
int32_t Native_AudioIsPlaying(uint32_t h) { return s_engine->GetAudio().IsPlaying(h) ? 1 : 0; }
void Native_AudioSetBus(int32_t bus, float v) { if (bus >= 0 && bus < static_cast<int32_t>(AudioBus::Count)) s_engine->GetAudio().SetBusVolume(static_cast<AudioBus>(bus), v); }
int32_t Native_SetSurface(uint32_t e, const char* material) {
    if (!material || !s_engine->GetRegistry().Valid(e)) return 0;
    const SurfaceId id = s_engine->GetEnvironment().FindMaterial(material);
    if (id == kNoSurface) return 0;
    s_engine->GetRegistry().Add<SurfaceComponent>(e).material = id;
    return 1;
}
int32_t Native_AttachSound(uint32_t e, const char* file, float volume, float range, int32_t loop) {
    if (!file || !s_engine->GetRegistry().Valid(e)) return 0;
    auto& a = s_engine->GetRegistry().Add<AudioSourceComponent>(e);
    a.file = file;
    a.volume = volume;
    a.maxDistance = std::max(range, 2.0f);
    a.loop = loop != 0;
    return 1;
}
void Native_SetListener(uint32_t e) {
    Registry& r = s_engine->GetRegistry();
    std::vector<Entity> holders;
    r.Each<AudioListenerComponent>([&](Entity x, AudioListenerComponent&) { holders.push_back(x); });
    for (Entity x : holders) r.Remove<AudioListenerComponent>(x);
    if (r.Valid(e)) r.Add<AudioListenerComponent>(e);
}

#ifdef MAGE_HAS_DOTNET

#if defined(_WIN32)
#define MAGE_STR(s) L##s
std::string Narrow(const char_t* s) {
    if (!s) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len > 0 ? len - 1 : 0), '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), len, nullptr, nullptr);
    return out;
}
void* LoadLib(const char_t* path) { return reinterpret_cast<void*>(::LoadLibraryW(path)); }
void* GetExport(void* lib, const char* name) {
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(lib), name));
}
#else
#define MAGE_STR(s) s
std::string Narrow(const char_t* s) { return s ? std::string(s) : std::string(); }
void* LoadLib(const char_t* path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
void* GetExport(void* lib, const char* name) { return dlsym(lib, name); }
#endif

void HOSTFXR_CALLTYPE HostErrorWriter(const char_t* message) { Log::Error("[hostfxr] {}", Narrow(message)); }

#endif // MAGE_HAS_DOTNET

} // namespace

// ============================================================================ ScriptHost
ScriptHost::~ScriptHost() { Shutdown(); }

bool ScriptHost::Fail(std::string message) {
    m_lastError = std::move(message);
    m_ready = false;
    return false;
}

bool ScriptHost::Init(Engine& engine, const std::filesystem::path& scriptDirectory) {
    s_engine = &engine;
    m_scriptDirectory = scriptDirectory;

#ifndef MAGE_HAS_DOTNET
    return Fail("engine was built without .NET support (MAGE_ENABLE_DOTNET=OFF or nethost missing)");
#else
    namespace fs = std::filesystem;
    const fs::path coreDll = scriptDirectory / "Mage.Core.dll";
    const fs::path gameDll = scriptDirectory / "GameScripts.dll";
    const fs::path runtimeConfig = scriptDirectory / "Mage.Core.runtimeconfig.json";
    std::error_code ec;
    if (!fs::exists(coreDll, ec) || !fs::exists(runtimeConfig, ec))
        return Fail("Mage.Core.dll / Mage.Core.runtimeconfig.json not found in " + scriptDirectory.string());

    // 1) Locate and load hostfxr through nethost.
    char_t hostfxrPath[4096];
    size_t hostfxrPathSize = sizeof(hostfxrPath) / sizeof(char_t);
    if (const int rc = get_hostfxr_path(hostfxrPath, &hostfxrPathSize, nullptr); rc != 0)
        return Fail(std::format("get_hostfxr_path failed (0x{:08X}) - is the .NET 8+ runtime installed?", static_cast<uint32_t>(rc)));

    m_hostfxrLibrary = LoadLib(hostfxrPath);
    if (!m_hostfxrLibrary) return Fail("could not load hostfxr from " + Narrow(hostfxrPath));

    auto initFn = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(GetExport(m_hostfxrLibrary, "hostfxr_initialize_for_runtime_config"));
    auto getDelegateFn = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(GetExport(m_hostfxrLibrary, "hostfxr_get_runtime_delegate"));
    auto closeFn = reinterpret_cast<hostfxr_close_fn>(GetExport(m_hostfxrLibrary, "hostfxr_close"));
    auto setErrorWriterFn = reinterpret_cast<hostfxr_set_error_writer_fn>(GetExport(m_hostfxrLibrary, "hostfxr_set_error_writer"));
    if (!initFn || !getDelegateFn || !closeFn) return Fail("hostfxr exports missing");
    if (setErrorWriterFn) setErrorWriterFn(HostErrorWriter);

    // 2) Boot the CoreCLR runtime described by Mage.Core.runtimeconfig.json.
    hostfxr_handle context = nullptr;
    const int32_t initRc = initFn(runtimeConfig.c_str(), nullptr, &context);
    if (initRc < 0 || context == nullptr) {
        if (context) closeFn(context);
        return Fail(std::format("hostfxr_initialize_for_runtime_config failed (0x{:08X})", static_cast<uint32_t>(initRc)));
    }

    load_assembly_fn loadAssembly = nullptr;
    get_function_pointer_fn getFunctionPointer = nullptr;
    int32_t rc = getDelegateFn(context, hdt_load_assembly, reinterpret_cast<void**>(&loadAssembly));
    if (rc == 0) rc = getDelegateFn(context, hdt_get_function_pointer, reinterpret_cast<void**>(&getFunctionPointer));
    closeFn(context);
    if (rc != 0 || !loadAssembly || !getFunctionPointer)
        return Fail(std::format("hostfxr_get_runtime_delegate failed (0x{:08X}) - requires .NET 8+", static_cast<uint32_t>(rc)));

    // 3) Load the SDK + game assemblies into the default load context.
    if ((rc = loadAssembly(coreDll.c_str(), nullptr, nullptr)) != 0)
        return Fail(std::format("failed to load Mage.Core.dll (0x{:08X})", static_cast<uint32_t>(rc)));
    if (fs::exists(gameDll, ec)) {
        if ((rc = loadAssembly(gameDll.c_str(), nullptr, nullptr)) != 0)
            return Fail(std::format("failed to load GameScripts.dll (0x{:08X})", static_cast<uint32_t>(rc)));
    } else {
        Log::Warn("GameScripts.dll not found in {} - only Mage.Core is loaded", scriptDirectory.string());
    }

    // 4) Resolve the managed entry point ([UnmanagedCallersOnly] static method).
    FnManagedInitialize managedInit = nullptr;
    rc = getFunctionPointer(MAGE_STR("Mage.Interop.ScriptEngine, Mage.Core"), MAGE_STR("Initialize"),
                            UNMANAGEDCALLERSONLY_METHOD, nullptr, nullptr, reinterpret_cast<void**>(&managedInit));
    if (rc != 0 || !managedInit)
        return Fail(std::format("could not resolve Mage.Interop.ScriptEngine.Initialize (0x{:08X})", static_cast<uint32_t>(rc)));

    // 5) Hand C# the native API and receive its lifecycle callbacks.
    NativeBindings bindings{};
    bindings.structSize = sizeof(NativeBindings);
    bindings.version = kInteropVersion;
    bindings.Log = &Native_Log;
    bindings.GetEntityTransform = &Native_GetEntityTransform;
    bindings.SetEntityTransform = &Native_SetEntityTransform;
    bindings.ApplyVehicleInput = &Native_ApplyVehicleInput;
    bindings.GetVehicleState = &Native_GetVehicleState;
    bindings.RaycastWorld = &Native_RaycastWorld;
    bindings.SpawnEntity = &Native_SpawnEntity;
    bindings.DestroyEntity = &Native_DestroyEntity;
    bindings.IsKeyDown = &Native_IsKeyDown;
    bindings.IsKeyPressed = &Native_IsKeyPressed;
    bindings.EntityExists = &Native_EntityExists;
    bindings.SpawnModel = &Native_SpawnModel;
    bindings.SetEntityTexture = &Native_SetEntityTexture;
    bindings.PlayAudio = &Native_PlayAudio;
    bindings.StopAudio = &Native_StopAudio;
    bindings.LoadFont = &Native_LoadFont;
    bindings.DrawLabel = &Native_DrawLabel;
    bindings.PlayAnimation = &Native_PlayAnimation;
    bindings.StopAnimation = &Native_StopAnimation;
    bindings.LoadAnimations = &Native_LoadAnimations;
    bindings.AnimationState = &Native_AnimationState;
    bindings.SetAnimation = &Native_SetAnimation;
    bindings.BonePosition = &Native_BonePosition;
    bindings.SetCharacterMove = &Native_SetCharacterMove;
    bindings.GetCharacterState = &Native_GetCharacterState;
    bindings.SetCharacterEnabled = &Native_SetCharacterEnabled;
    bindings.SetCharacterOptions = &Native_SetCharacterOptions;
    bindings.KnockDown = &Native_KnockDown;
    bindings.GetCamera = &Native_GetCamera;
    bindings.SetCameraTarget = &Native_SetCameraTarget;
    bindings.NavMoveTo = &Native_NavMoveTo;
    bindings.NavStop = &Native_NavStop;
    bindings.NavStatus = &Native_NavStatus;
    bindings.NavFindPath = &Native_NavFindPath;
    bindings.NavRandomPoint = &Native_NavRandomPoint;
    bindings.NavNearestPoint = &Native_NavNearestPoint;
    bindings.AttachScript = &Native_AttachScript;
    bindings.EnvGetState = &Native_EnvGetState;
    bindings.EnvSetTime = &Native_EnvSetTime;
    bindings.EnvSetTimeScale = &Native_EnvSetTimeScale;
    bindings.EnvSetWeather = &Native_EnvSetWeather;
    bindings.EnvSampleSurface = &Native_EnvSampleSurface;
    bindings.EnvSampleWater = &Native_EnvSampleWater;
    bindings.EnvLightning = &Native_EnvLightning;
    bindings.AudioCreate = &Native_AudioCreate;
    bindings.AudioUpdate = &Native_AudioUpdate;
    bindings.AudioDestroy = &Native_AudioDestroy;
    bindings.AudioIsPlaying = &Native_AudioIsPlaying;
    bindings.AudioSetBus = &Native_AudioSetBus;
    bindings.SetSurface = &Native_SetSurface;
    bindings.AttachSound = &Native_AttachSound;
    bindings.SetListener = &Native_SetListener;
    bindings.Crouch = &Native_Crouch;
    bindings.GetGamepadStick = &Native_GetGamepadStick;
    bindings.IsGamepadButton = &Native_IsGamepadButton;
    bindings.ApplyImpulse = &Native_ApplyImpulse;
    bindings.CameraFov = &Native_CameraFov;
    bindings.DriverState = &Native_DriverState;

    m_callbacks = {};
    const int32_t initResult = managedInit(&bindings, &m_callbacks);
    if (initResult != 0)
        return Fail(std::format("ScriptEngine.Initialize returned {} (interop layout/version mismatch?)", initResult));
    if (!m_callbacks.CreateScript || !m_callbacks.DestroyScript || !m_callbacks.OnUpdate || !m_callbacks.OnFixedUpdate)
        return Fail("ScriptEngine.Initialize did not provide all callbacks");

    m_ready = true;
    Log::Info(".NET scripting ready (hostfxr: {})", Narrow(hostfxrPath));
    return true;
#endif
}

void ScriptHost::CollisionEnter(Entity entity, Entity other, float approachSpeed) {
    if (m_ready && m_instanceCount > 0 && m_callbacks.OnCollisionEnter) m_callbacks.OnCollisionEnter(entity, other, approachSpeed);
}

void ScriptHost::AnimationMarker(Entity entity, const char* marker) {
    if (m_ready && m_instanceCount > 0 && m_callbacks.OnAnimationMarker) m_callbacks.OnAnimationMarker(entity, marker);
}

void ScriptHost::Shutdown() {
    if (m_ready && m_callbacks.Shutdown) m_callbacks.Shutdown();
    m_ready = false;
    m_callbacks = {};
    m_instanceCount = 0;
    // The CoreCLR runtime cannot be unloaded from a process; hostfxr stays resident.
}

bool ScriptHost::CreateInstance(Entity entity, const std::string& className) {
    if (!m_ready) return false;
    const bool ok = m_callbacks.CreateScript(entity, className.c_str()) != 0;
    if (ok) ++m_instanceCount;
    else Log::Error("Failed to create C# script '{}' for entity {}", className, entity);
    return ok;
}

void ScriptHost::DestroyInstance(Entity entity) {
    if (!m_ready) return;
    m_callbacks.DestroyScript(entity);
    if (m_instanceCount > 0) --m_instanceCount;
}

void ScriptHost::Update(float dt) {
    if (m_ready) m_callbacks.OnUpdate(dt);
}

void ScriptHost::FixedUpdate(float fixedDt) {
    if (m_ready) m_callbacks.OnFixedUpdate(fixedDt);
}

} // namespace mage
