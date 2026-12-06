// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - engine core: subsystem lifecycle + fixed-timestep simulation loop.
//
// Frame structure (Engine::Run):
//   poll input
//   accumulator += frameDt
//   while accumulator >= 1/60:                       <- fixed 60 Hz simulation
//       C# OnFixedUpdate -> app OnFixedUpdate -> vehicle inputs -> Jolt step -> capture poses
//   interpolate render transforms (alpha = accumulator / fixedDt)
//   C# OnUpdate -> app OnUpdate -> sector streaming -> deferred destruction
//   render scene (+ physics debug) -> ImGui -> swap  <- variable rate

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/Camera.h"
#include "core/ECS.h"
#include "core/Input.h"
#include "core/Profiler.h"
#include "environment/Environment.h"

namespace mage {

class Window;
class Renderer;
class PhysicsWorld;
class SectorStreamer;
class ScriptHost;
class AssetManager;
class AudioEngine;
class AnimationSystem;
class NavWorld;
class EnvironmentSystem;
class EnvironmentAudio;
class WaterPhysics;
struct EnvRenderSettings;
struct FootstepEvent;
struct AcousticContext;
struct ParticleBurst;
struct SectorData;
struct SectorCoord;
struct VehicleDesc;

struct EngineConfig {
    std::string title = "MAGE v1";
    int width = 1600;
    int height = 900;
    bool vsync = true;
    int maxFps = 240;               // frame cap (0 = unlimited); protects the GPU when vsync is overridden
    double fixedHz = 60.0;
    int maxFixedStepsPerFrame = 5;
    bool editorMode = false;        // render the scene into an off-screen viewport texture
    bool enableScripting = true;
    bool enableStreaming = true;
    bool enablePathTracing = true;  // Vulkan RT path tracer when the GPU supports it
    bool background = false;        // don't take window focus / keyboard (automated runs)
    bool vulkanDisplay = false;     // present through a Vulkan swapchain (raster path, ImGui via its Vulkan backend); falls back to OpenGL. Not for the editor.
    bool enableEnvironment = true;  // time of day, weather, surface field, water, vegetation, environment audio
    bool audioDevice = true;        // false: mix silently in real time (null device)
    std::filesystem::path environmentFile;  // empty = <assets>/environment/default.json when it exists
    std::filesystem::path sectorDirectory;  // empty = <assets>/sectors (relative paths: under the asset directory)
    bool proceduralSectors = true;  // generate city blocks where no sector file exists
    std::filesystem::path assetDirectory;   // empty = auto (<exe>/assets, then source tree)
    std::filesystem::path scriptDirectory;  // empty = <exe>/Scripts
};



enum class SpawnPhysics : uint8_t { None, Static, Kinematic, Dynamic, Character };

struct SpawnDesc {
    std::string name = "Entity";
    std::string mesh = "cube";      // cube | sphere | cylinder | cone | plane
    std::string model;              // imported model file; replaces mesh + material when set
    std::string texture;            // base colour texture for the primitive
    std::string script;             // C# class, e.g. "GameScripts.PedestrianScript"
    std::string animation;          // clip to loop; empty = the model's idle (or first) clip, "none" = rest pose
    std::vector<std::string> animationFiles; // extra files with clips for the model's skeleton
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
    glm::vec3 albedo{0.8f};
    glm::vec3 emissive{0.0f};
    float metallic = 0.0f;
    float roughness = 0.6f;
    float checkerScale = 0.0f;
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.05f;
    float transmission = 0.0f;
    float ior = 1.5f;
    bool castShadows = true;
    SpawnPhysics physics = SpawnPhysics::None;
    float mass = 0.0f;              // 0 = from volume
    float friction = 0.6f;
    float restitution = 0.1f;
    bool continuousCollision = false;
    std::string surface;            // environment surface material ("asphalt", "grass", "metal", ...)
    std::string sound;              // looping positional sound attached to the entity
    float soundVolume = 1.0f;
    float soundRange = 40.0f;
};

struct FrameStats {
    double frameMs = 0.0;
    double fps = 0.0;
    int fixedStepsThisFrame = 0;
    float interpolationAlpha = 0.0f;
    uint64_t frameIndex = 0;
    double simulationTime = 0.0;
};

class MAGE_API Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool Init(const EngineConfig& config);
    void Run();
    void Shutdown();
    void RequestQuit();
    static Engine* Get();

    // Application hooks.
    std::function<void(float)> OnUpdate;        // variable rate, after interpolation
    std::function<void(float)> OnFixedUpdate;   // 60 Hz, before the physics step
    std::function<void()> OnRender;             // after the scene is submitted (debug lines)
    std::function<void()> OnImGui;              // inside the ImGui frame
    std::function<void(const std::vector<std::filesystem::path>&)> OnFilesDropped;

    // Entities.
    Entity CreateEntity(const std::string& name);
    void DestroyEntity(Entity entity);          // deferred to the end of the frame
    Entity SpawnPrimitive(const SpawnDesc& desc);   // NullEntity if desc.model cannot be loaded
    Entity SpawnVehicle(const std::string& name, const VehicleDesc& desc, const glm::vec3& color,
                        const std::string& scriptClass = {});
    bool GetEntityTransform(Entity entity, glm::vec3& position, glm::quat& rotation) const;
    void SetEntityTransform(Entity entity, const glm::vec3& position, const glm::quat& rotation);
    void StartScripts();
    void SetStreamingFocus(Entity entity) { m_streamingFocus = entity; }
    Entity GetStreamingFocus() const { return m_streamingFocus; }

    // Entity the game camera follows (a character or a vehicle). Also moves the streaming focus.
    void SetCameraTarget(Entity entity) { m_cameraTarget = entity; if (entity != NullEntity) m_streamingFocus = entity; }
    Entity GetCameraTarget() const { return m_cameraTarget; }

    // Characters. Disabling removes the body and hides the model (for example inside a car). Enabling
    // places the feet at 'position' and fails if there is no room.
    bool SetCharacterEnabled(Entity e, bool enabled, const glm::vec3& position);
    void KnockDown(Entity e, const glm::vec3& velocity, float seconds); // seconds <= 0: the component's default

    // Subsystems.
    Registry& GetRegistry() { return m_registry; }
    const Registry& GetRegistry() const { return m_registry; }
    Window& GetWindow() { return *m_window; }
    Renderer& GetRenderer() { return *m_renderer; }
    PhysicsWorld& GetPhysics() { return *m_physics; }
    const PhysicsWorld& GetPhysics() const { return *m_physics; }
    SectorStreamer& GetStreamer() { return *m_streamer; }
    ScriptHost& GetScriptHost() { return *m_scripts; }
    Input& GetInput() { return m_input; }
    AssetManager& GetAssets() { return *m_assets; }
    AudioEngine& GetAudio() { return *m_audio; }
    AnimationSystem& GetAnimation() { return *m_animation; }
    NavWorld& GetNavigation() { return *m_navigation; }
    EnvironmentSystem& GetEnvironment() { return *m_environment; }
    EnvironmentAudio& GetEnvironmentAudio() { return *m_envAudio; }
    WaterPhysics& GetWaterPhysics() { return *m_water; }
    const EnvRenderSettings& GetEnvironmentRender() const { return *m_envRender; }
    bool EnvironmentEnabled() const { return m_config.enableEnvironment; }
    // Surface material of a collision body's owner (entity SurfaceComponent; kNoSurface = default).
    uint8_t SurfaceOf(uint64_t bodyUserData) const;
    size_t VegetationBodies() const { return m_treeBodies.size(); } // tree trunks in the physics world
    void AddParticleBurst(const ParticleBurst& burst);
    // Loads an environment configuration file (time, weather, materials, water, vegetation, ...).
    bool LoadEnvironment(const std::filesystem::path& file);

    // Walks a character to a point, around obstacles. Returns false if the entity is not a character.
    bool NavigateTo(Entity e, const glm::vec3& target, float speed, float stopDistance);
    void StopNavigation(Entity e);
    int NavigationStatus(Entity e) const;       // NavAgentStatus, -1 if it never navigated
    bool AttachScript(Entity e, const std::string& className); // now, or when scripts start

    // Animation by name. False if the entity has no skeleton or no such clip / bone.
    bool PlayAnimation(Entity e, const std::string& clip, float fadeSeconds = 0.2f, bool loop = true, float speed = 1.0f);
    int LoadAnimations(Entity e, const std::string& path); // clips added, -1 on failure
    bool GetBoneTransform(Entity e, const std::string& bone, glm::mat4& world) const;

    // Fonts and on-screen text. A font becomes usable on the next frame; until then (and for
    // handle 0) the built-in font is used. Text lasts one frame: draw it from an update hook.
    int LoadFont(const std::string& path, float sizePixels); // 0 on failure
    void DrawLabel(const std::string& text, const glm::vec2& position, float sizePixels, const glm::vec4& color, int font = 0);
    void SetViewportOrigin(const glm::vec2& origin) { m_viewportOrigin = origin; }
    Camera& GetCamera() { return m_camera; }
    Profiler& GetProfiler() { return m_profiler; }
    const FrameStats& GetFrameStats() const { return m_stats; }
    const EngineConfig& GetConfig() const { return m_config; }
    const std::filesystem::path& AssetDirectory() const { return m_assetDirectory; }

    // Editor viewport (editorMode only).
    void SetViewportSize(int width, int height);
    int ViewportWidth() const { return m_viewportWidth; }
    int ViewportHeight() const { return m_viewportHeight; }
    uint32_t GetViewportTexture() const { return m_viewportTexture; }
    // The viewport as an ImGui texture id (OpenGL texture or Vulkan descriptor set) and whether its rows run bottom-up.
    uint64_t GetViewportTextureId() const;
    bool ViewportTextureFlipped() const { return !m_vulkanDisplay; }

    // Saves the next presented frame (scene + UI) as a 32-bit .bmp (also bound to F12).
    void RequestScreenshot(const std::filesystem::path& path) { m_screenshotPath = path; }

    // Simulation controls.
    bool simulationPaused = false;
    bool stepOnce = false;
    float timeScale = 1.0f;
    bool drawPhysicsDebug = false;
    bool drawNavMesh = false;
    bool drawAudioDebug = false;     // emitters, audibility, occlusion, zones
    bool drawEnvironmentDebug = false; // surface field cells, water bodies, weather / fog volumes
    bool drawPhysicsConstraints = true;
    bool drawPhysicsBounds = false;

private:
    void InitImGui(bool vulkan = false);
    void ShutdownImGui();
    void BuildPendingFonts();
    void DrawLabels();
    void FixedStep(float dt);
    void UpdateCharacters(float dt);
    bool StartCharacterRagdoll(Entity entity, const glm::vec3& velocity, float seconds);
    void UpdateCharacterRagdolls(float dt);
    void UpdateNavigation(float dt);
    void ReleaseNavigation(Entity e);
    void AnimateCharacters(float dt);
    void InterpolateTransforms(float alpha);
    void SubmitScene();
    void RenderFrame();
    void FlushDestroyQueue();
    void DestroyEntityNow(Entity entity);
    void OnSectorLoaded(const SectorData& data);
    void OnSectorUnloaded(const SectorCoord& coord);
    void InitEnvironment();
    AcousticContext AcousticCtx() const;
    void UpdateEnvironment(float dt);
    void EnvironmentFixedStep(float dt);
    void UpdateAudioSources(float dt);
    void UpdateVehicleAudio();
    void SyncTreeBodies();
    void SubmitEnvironment();
    void DrawEnvironmentDebug();
    void ProcessFootsteps();
    void WriteScreenshot(int width, int height);

    EngineConfig m_config;
    std::filesystem::path m_assetDirectory;
    std::unique_ptr<Window> m_window;
    std::unique_ptr<Renderer> m_renderer;
    std::unique_ptr<PhysicsWorld> m_physics;
    std::unique_ptr<SectorStreamer> m_streamer;
    std::unique_ptr<ScriptHost> m_scripts;
    std::unique_ptr<AssetManager> m_assets;
    std::unique_ptr<AudioEngine> m_audio;
    std::unique_ptr<AnimationSystem> m_animation;
    std::unique_ptr<NavWorld> m_navigation;
    std::unique_ptr<EnvironmentSystem> m_environment;
    std::unique_ptr<EnvironmentAudio> m_envAudio;
    std::unique_ptr<WaterPhysics> m_water;
    std::unique_ptr<EnvRenderSettings> m_envRender;
    std::vector<FootstepEvent> m_pendingFootsteps;
    std::vector<ParticleBurst> m_pendingBursts;
    std::unordered_map<uint64_t, uint32_t> m_treeBodies;     // vegetation key -> BodyHandle
    std::vector<VegetationInstance> m_vegetationCache;
    glm::vec3 m_vegetationCenter{1e9f};
    uint64_t m_vegetationVersion = ~0ull;
    glm::vec3 m_lastListener{0.0f};
    bool m_haveListener = false;
    struct FontEntry { std::string key; std::filesystem::path file; float size; void* font = nullptr; };
    struct Label { std::string text; glm::vec2 position; float size; glm::vec4 color; int font; };
    std::vector<FontEntry> m_fonts;
    std::vector<Label> m_labels;
    glm::vec2 m_viewportOrigin{0.0f};
    bool m_fontsDirty = false;
    Registry m_registry;
    Input m_input;
    Camera m_camera;
    Profiler m_profiler;
    FrameStats m_stats;

    std::vector<Entity> m_destroyQueue;
    std::unordered_map<uint64_t, std::vector<Entity>> m_sectorEntities;
    std::unordered_map<uint64_t, size_t> m_sectorVegetation;
    Entity m_streamingFocus = NullEntity;
    Entity m_cameraTarget = NullEntity;
    bool m_scriptsStarted = false;
    std::filesystem::path m_screenshotPath;
    int m_screenshotCounter = 0;
    uint64_t m_minimizedFrames = 0;

    int m_viewportWidth = 1280;
    int m_viewportHeight = 720;
    uint32_t m_viewportTexture = 0;
    double m_accumulator = 0.0;
    bool m_imguiInitialized = false;
    bool m_imguiVulkan = false;     // ImGui runs on its Vulkan backend
    bool m_vulkanDisplay = false;   // the window is presented by a Vulkan swapchain
    void RenderFrameVulkan();
    void SaveScreenshotRgba(const std::vector<uint8_t>& rgbaTopDown, int width, int height);
    bool m_initialized = false;
    bool m_quitRequested = false;
};

} // namespace mage
