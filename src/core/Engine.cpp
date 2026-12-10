// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "core/Engine.h"
#include "animation/AnimationSystem.h"
#include "assets/AssetManager.h"
#include "audio/AudioEngine.h"
#include "environment/EnvironmentAudio.h"
#include "environment/WaterPhysics.h"
#include "renderer/EnvironmentRender.h"
#include "core/Log.h"
#include "navigation/NavWorld.h"
#include "core/Window.h"
#include "physics/PhysicsWorld.h"
#include "renderer/GL.h"
#include "renderer/Renderer.h"
#include "scripting/ScriptHost.h"
#include "streaming/SectorStreamer.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <timeapi.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace mage {

namespace {

Engine* s_engine = nullptr;

std::filesystem::path ExecutableDirectory() {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4];
    const DWORD len = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return std::filesystem::path(std::wstring(buffer, len)).parent_path();
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) == 0) return std::filesystem::path(buffer).parent_path();
    return std::filesystem::current_path();
#else
    char buffer[4096];
    const ssize_t len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (len > 0) return std::filesystem::path(std::string(buffer, static_cast<size_t>(len))).parent_path();
    return std::filesystem::current_path();
#endif
}

uint64_t SectorKey(int32_t x, int32_t z) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
}

ShapeType ShapeForMesh(const std::string& mesh) {
    if (mesh == "sphere") return ShapeType::Sphere;
    if (mesh == "cylinder" || mesh == "cone") return ShapeType::Cylinder;
    return ShapeType::Box;
}

} // namespace

Engine::Engine() { s_engine = this; }

Engine::~Engine() {
    Shutdown();
    if (s_engine == this) s_engine = nullptr;
}

Engine* Engine::Get() { return s_engine; }

// ============================================================================ Init / Shutdown
bool Engine::Init(const EngineConfig& config) {
    if (m_initialized) return true;
    m_config = config;
    Log::Info("MAGE v1 - Maxdemyd0's Advanced Game Engine - starting ({})", config.editorMode ? "editor" : "runtime");

    const std::filesystem::path exeDir = ExecutableDirectory();
    std::error_code ec;
    if (!config.assetDirectory.empty()) m_assetDirectory = config.assetDirectory;
#ifdef MAGE_SOURCE_DIR
    // The editor works on the project's own assets, not on the copy next to the executable.
    else if (config.editorMode && std::filesystem::exists(std::filesystem::path(MAGE_SOURCE_DIR) / "assets", ec))
        m_assetDirectory = std::filesystem::path(MAGE_SOURCE_DIR) / "assets";
#endif
    else if (std::filesystem::exists(exeDir / "assets", ec)) m_assetDirectory = exeDir / "assets";
#ifdef MAGE_SOURCE_DIR
    else m_assetDirectory = std::filesystem::path(MAGE_SOURCE_DIR) / "assets";
#endif

    // Window + GL.
    // Vulkan display first when requested (falls back to the OpenGL window if any step fails).
    const bool wantVulkan = config.vulkanDisplay;
    for (int attempt = wantVulkan ? 0 : 1; attempt < 2; ++attempt) {
        const bool vulkan = attempt == 0;
        if (m_imguiInitialized) ShutdownImGui();
        if (m_renderer) { m_renderer->Shutdown(); m_renderer.reset(); }
        m_window = std::make_unique<Window>();
        if (!m_window->Create(config.title, config.width, config.height, config.vsync, !config.background, vulkan)) {
            if (vulkan) { Log::Warn("Vulkan display unavailable (window) - using OpenGL"); continue; }
            return false;
        }
        if (!gl::LoadFunctions([](const char* name) { return reinterpret_cast<void*>(glfwGetProcAddress(name)); })) {
            Log::Error("Failed to load OpenGL functions");
            return false;
        }
        m_renderer = std::make_unique<Renderer>();
        if (!m_renderer->Init(exeDir / "shaders", config.enablePathTracing, vulkan)) {
            if (vulkan) { Log::Warn("Vulkan display unavailable (renderer) - using OpenGL"); continue; }
            Log::Error("Renderer initialization failed");
            return false;
        }
        if (vulkan) {
            m_input.Attach(m_window->Handle());
            InitImGui(true);
            if (!m_renderer->AttachVulkanDisplay(m_window->Handle(), config.vsync)) {
                Log::Warn("Vulkan display unavailable (swapchain) - using OpenGL");
                continue;
            }
            m_vulkanDisplay = true;
        }
        break;
    }
    // Creating the Vulkan device (driver layers / overlay hooks) can unbind the GL context on
    // this thread; make sure it is current again before anything else touches OpenGL.
    // GLFW only tracks its own bookkeeping, so query the real driver state where possible.
#if defined(_WIN32)
    const bool contextLost = wglGetCurrentContext() == nullptr;
#else
    const bool contextLost = glfwGetCurrentContext() != m_window->GLHandle();
#endif
    if (contextLost) Log::Warn("OpenGL context was unbound during Vulkan initialization - restoring it");
    glfwMakeContextCurrent(nullptr);
    glfwMakeContextCurrent(m_window->GLHandle());

    if (!m_vulkanDisplay) {
        m_input.Attach(m_window->Handle());
        InitImGui();
    }

    // Physics.
    m_physics = std::make_unique<PhysicsWorld>();
    if (!m_physics->Init()) return false;

#ifdef _WIN32
    timeBeginPeriod(1); // default is 15.6 ms, which makes the frame cap overshoot
#endif
    m_assets = std::make_unique<AssetManager>();
    m_assets->Init(m_renderer.get(), m_assetDirectory);
    m_animation = std::make_unique<AnimationSystem>();
    m_navigation = std::make_unique<NavWorld>();
    if (!m_navigation->Init(*m_physics)) return false;
    m_audio = std::make_unique<AudioEngine>();
    m_audio->Init(config.background || !config.audioDevice ? AudioOutput::Null : AudioOutput::Device); // automated runs stay silent
    InitEnvironment();

    // Scripting (optional: the engine keeps running without it).
    m_scripts = std::make_unique<ScriptHost>();
    if (config.enableScripting) {
        const std::filesystem::path scriptDir = config.scriptDirectory.empty() ? exeDir / "Scripts" : config.scriptDirectory;
        if (!m_scripts->Init(*this, scriptDir))
            Log::Warn("C# scripting unavailable: {}", m_scripts->LastError());
    }

    // World streaming.
    m_streamer = std::make_unique<SectorStreamer>();
    if (config.enableStreaming) {
        StreamerConfig sc;
        sc.sectorDirectory = config.sectorDirectory.empty() ? m_assetDirectory / "sectors"
                           : config.sectorDirectory.is_relative() ? m_assetDirectory / config.sectorDirectory : config.sectorDirectory;
        sc.proceduralFallback = config.proceduralSectors;
        m_streamer->Start(
            sc, [this](const SectorData& d) { OnSectorLoaded(d); }, [this](const SectorCoord& c) { OnSectorUnloaded(c); });
    }

    m_camera.position = glm::vec3(0.0f, 6.0f, -12.0f);
    m_camera.target = glm::vec3(0.0f, 1.0f, 0.0f);
    m_initialized = true;
    return true;
}

void Engine::InitImGui(bool vulkan) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // Keyboard navigation would make ImGui claim WASD whenever a panel has focus; editor only.
    if (m_config.editorMode) io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = m_config.editorMode ? "mage_editor.ini" : "mage_runtime.ini";

    const float scale = std::clamp(m_window->GetContentScale(), 1.0f, 3.0f);
    ImFontConfig fontConfig;
    fontConfig.SizePixels = 13.0f * scale;
    io.Fonts->AddFontDefault(&fontConfig);

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.94f;
    style.Colors[ImGuiCol_Header] = ImVec4(0.55f, 0.20f, 0.18f, 0.55f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.70f, 0.26f, 0.22f, 0.80f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.86f, 0.36f, 0.26f, 1.00f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.95f, 0.45f, 0.30f, 1.00f);
    style.ScaleAllSizes(scale);

    if (m_config.background) io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    m_imguiVulkan = vulkan;
    if (vulkan) {
        ImGui_ImplGlfw_InitForOther(m_window->Handle(), true);
    } else {
        ImGui_ImplGlfw_InitForOpenGL(m_window->Handle(), true);
        ImGui_ImplOpenGL3_Init("#version 410 core");
    }
    m_imguiInitialized = true;
}

void Engine::ShutdownImGui() {
    if (!m_imguiInitialized) return;
    if (m_imguiVulkan) { if (m_renderer) m_renderer->ShutdownVulkanDisplay(); }
    else ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    m_imguiInitialized = false;
}

void Engine::Shutdown() {
    if (!m_initialized) return;
    Log::Info("Engine shutting down");

    if (m_streamer) m_streamer->Stop();

    // Tear down every entity (scripts first, then vehicles/bodies) while subsystems still exist.
    std::vector<Entity> all;
    m_registry.ForEachEntity([&](Entity e) { all.push_back(e); });
    for (Entity e : all) DestroyEntityNow(e);
    m_registry.Clear();
    m_sectorEntities.clear();

    if (m_scripts) m_scripts->Shutdown();
#ifdef _WIN32
    if (m_assets) timeEndPeriod(1);
#endif
    if (m_envAudio) m_envAudio->Shutdown();
    if (m_environment) m_environment->Shutdown();
    if (m_audio) m_audio->Shutdown();
    if (m_navigation) m_navigation->Shutdown();
    if (m_physics) m_physics->Shutdown();
    ShutdownImGui();
    if (m_renderer) m_renderer->Shutdown();
    m_renderer.reset();
    if (m_window) m_window->Destroy();

    m_animation.reset();
    m_assets.reset();
    m_audio.reset();
    m_fonts.clear();
    m_streamer.reset();
    m_physics.reset();
    m_scripts.reset();
    m_window.reset();
    m_initialized = false;
}

void Engine::RequestQuit() { m_quitRequested = true; }

// ============================================================================ Main loop
void Engine::Run() {
    if (!m_initialized) return;
    using Clock = std::chrono::steady_clock;
    const double fixedDt = 1.0 / m_config.fixedHz;
    auto last = Clock::now();
    double fpsTimer = 0.0;
    int fpsFrames = 0;

    while (!m_quitRequested && !m_window->ShouldClose()) {
        const auto now = Clock::now();
        double frameDt = std::chrono::duration<double>(now - last).count();
        last = now;
        frameDt = std::min(frameDt, 0.25); // avoid the spiral of death after a hitch
        m_stats.frameMs = frameDt * 1000.0;
        fpsTimer += frameDt;
        ++fpsFrames;
        if (fpsTimer >= 0.5) {
            m_stats.fps = fpsFrames / fpsTimer;
            fpsTimer = 0.0;
            fpsFrames = 0;
        }

        MAGE_PROFILE_SCOPE(m_profiler, "Frame");

        // ---- Input -------------------------------------------------------------------
        m_input.BeginFrame();
        m_window->PollEvents();
        m_input.EndFrame();
        // Runtime: keys reach the game unless the player is typing into an ImGui text field.
        if (!m_config.editorMode && m_imguiInitialized) m_input.SetGameInputEnabled(!ImGui::GetIO().WantTextInput);
        if (m_config.background) m_input.SetGameInputEnabled(false);

        // ---- Fixed-timestep simulation -----------------------------------------------
        int steps = 0;
        {
            MAGE_PROFILE_SCOPE(m_profiler, "Simulation");
            if (!simulationPaused) m_accumulator += frameDt * static_cast<double>(timeScale);
            else if (stepOnce) m_accumulator += fixedDt;
            stepOnce = false;

            while (m_accumulator >= fixedDt && steps < m_config.maxFixedStepsPerFrame) {
                FixedStep(static_cast<float>(fixedDt));
                m_accumulator -= fixedDt;
                m_stats.simulationTime += fixedDt;
                ++steps;
            }
            if (steps == m_config.maxFixedStepsPerFrame) m_accumulator = std::min(m_accumulator, fixedDt);
        }
        m_stats.fixedStepsThisFrame = steps;
        m_stats.interpolationAlpha = static_cast<float>(m_accumulator / fixedDt);
        InterpolateTransforms(m_stats.interpolationAlpha);

        // ---- Variable-rate update ----------------------------------------------------
        {
            MAGE_PROFILE_SCOPE(m_profiler, "Scripts.Update");
            if (m_scripts->IsReady()) m_scripts->Update(static_cast<float>(frameDt));
        }
        if (OnUpdate) OnUpdate(static_cast<float>(frameDt));

        {
            MAGE_PROFILE_SCOPE(m_profiler, "Streaming");
            glm::vec3 focus = m_camera.position;
            if (const auto* t = m_registry.TryGet<TransformComponent>(m_streamingFocus)) focus = t->position;
            m_streamer->Update(focus);
            MAGE_PROFILE_SCOPE(m_profiler, "Navigation.Tiles");
            m_navigation->Update(focus);
        }
        {
            MAGE_PROFILE_SCOPE(m_profiler, "Environment");
            UpdateEnvironment(simulationPaused ? 0.0f : static_cast<float>(frameDt) * timeScale);
        }
        FlushDestroyQueue();
        {
            MAGE_PROFILE_SCOPE(m_profiler, "Animation");
            const float animDt = simulationPaused ? static_cast<float>(steps * fixedDt) : static_cast<float>(frameDt) * timeScale;
            AnimateCharacters(animDt);
            m_animation->Update(m_registry, *m_assets, m_renderer->Meshes(), animDt);
            for (const auto& event : m_animation->Events()) m_scripts->AnimationMarker(event.entity, event.marker.c_str());
        }
        if (auto dropped = m_window->TakeDroppedFiles(); !dropped.empty() && OnFilesDropped) OnFilesDropped(dropped);

        // ---- Render --------------------------------------------------------------------
        if (!m_config.background && m_window->IsMinimized()) {
            if (m_minimizedFrames++ % 600 == 0) Log::Info("Window minimized: not rendering");
            ++m_stats.frameIndex;
            m_labels.clear();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        RenderFrame();
        ++m_stats.frameIndex;

        // Frame cap: sleep coarsely, then spin for the last fraction of a millisecond.
        if (m_config.maxFps > 0) {
            const auto target = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / m_config.maxFps));
            while (Clock::now() < target) {
                if (target - Clock::now() > std::chrono::milliseconds(2)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                else std::this_thread::yield();
            }
        }
    }
    Log::Info("Main loop ended ({})", m_quitRequested ? "quit requested" : "window closed");
}

void Engine::FixedStep(float dt) {
    {
        MAGE_PROFILE_SCOPE(m_profiler, "Scripts.FixedUpdate");
        if (m_scripts->IsReady()) m_scripts->FixedUpdate(dt);
    }
    if (OnFixedUpdate) OnFixedUpdate(dt);

    m_registry.Each<VehicleComponent>([&](Entity, VehicleComponent& v) {
        m_physics->SetVehicleInput(v.vehicle, v.throttle, v.steering, v.brake, v.handBrake);
    });

    UpdateNavigation(dt);
    UpdateCharacterRagdolls(dt);
    UpdateCharacters(dt);
    EnvironmentFixedStep(dt);

    {
        MAGE_PROFILE_SCOPE(m_profiler, "Physics.Step");
        m_physics->Step(dt);
    }

    auto recordImpact = [&](uint64_t owner, BodyHandle body, float speed) {
        const Entity entity = static_cast<Entity>(owner);
        auto* vehicle = m_registry.TryGet<VehicleComponent>(entity);
        const auto* rigid = m_registry.TryGet<RigidBodyComponent>(entity);
        if (vehicle && rigid && rigid->body == body && speed > 3.0f) {
            vehicle->damage = std::min(1.0f, vehicle->damage + (speed - 3.0f) * 0.025f);
            if (speed > 5.0f && m_config.enableEnvironment) {
                const auto position = rigid->currPosition;
                m_audio->Play("mage://impact/1", std::min(0.75f, speed * 0.04f), 1.0f, false, &position);
            }
        }
    };
    for (const auto& contact : m_physics->Contacts()) {
        recordImpact(contact.ownerA, contact.a, contact.approachSpeed);
        recordImpact(contact.ownerB, contact.b, contact.approachSpeed);
        const auto matchingEntity = [&](uint64_t owner, BodyHandle handle) {
            const Entity e = static_cast<Entity>(owner);
            const auto* rigid = m_registry.TryGet<RigidBodyComponent>(e);
            return rigid && rigid->body == handle ? e : NullEntity;
        };
        const Entity a = matchingEntity(contact.ownerA, contact.a), b = matchingEntity(contact.ownerB, contact.b);
        if (a != NullEntity) m_scripts->CollisionEnter(a, b, contact.approachSpeed);
        if (b != NullEntity) m_scripts->CollisionEnter(b, a, contact.approachSpeed);
    }
    m_registry.Each<RigidBodyComponent>([&](Entity, RigidBodyComponent& rb) {
        if (rb.motion == BodyMotion::Static) return;
        rb.prevPosition = rb.currPosition;
        rb.prevRotation = rb.currRotation;
        m_physics->GetBodyTransform(rb.body, rb.currPosition, rb.currRotation);
    });
}

// ============================================================================ Navigation
bool Engine::NavigateTo(Entity e, const glm::vec3& target, float speed, float stopDistance) {
    const auto* c = m_registry.TryGet<CharacterComponent>(e);
    if (!c) return false;
    auto* n = m_registry.TryGet<NavAgentComponent>(e);
    if (!n || !n->steered) {
        ReleaseNavigation(e); // it may have been an obstacle so far
        n = &m_registry.Add<NavAgentComponent>(e);
        n->steered = true;
        n->handles[0] = m_navigation->AddAgent(c->currPosition, c->radius + 0.05f, c->height);
    }
    return m_navigation->MoveAgent(n->handles[0], target, speed, stopDistance);
}

void Engine::StopNavigation(Entity e) {
    if (const auto* n = m_registry.TryGet<NavAgentComponent>(e); n && n->steered) m_navigation->StopAgent(n->handles[0]);
}

int Engine::NavigationStatus(Entity e) const {
    const auto* n = m_registry.TryGet<NavAgentComponent>(e);
    return n && n->steered ? static_cast<int>(m_navigation->AgentStatus(n->handles[0])) : -1;
}

void Engine::ReleaseNavigation(Entity e) {
    if (auto* n = m_registry.TryGet<NavAgentComponent>(e)) {
        for (uint32_t h : n->handles) m_navigation->RemoveAgent(h);
        m_registry.Remove<NavAgentComponent>(e);
    }
}

void Engine::UpdateNavigation(float dt) {
    MAGE_PROFILE_SCOPE(m_profiler, "Navigation.Agents");
    m_registry.Each<CharacterComponent>([&](Entity e, CharacterComponent& c) {
        auto* n = m_registry.TryGet<NavAgentComponent>(e);
        if (c.character == InvalidCharacter) { // in a car: not on the street
            if (n && !n->steered) ReleaseNavigation(e);
            else if (n) m_navigation->PauseAgent(n->handles[0], true);
            return;
        }
        if (!n) {
            n = &m_registry.Add<NavAgentComponent>(e);
            n->handles[0] = m_navigation->AddObstacle(c.currPosition, c.radius + 0.05f, c.height);
        }
        m_navigation->SetAgentBody(n->handles[0], c.currPosition, c.velocity);
        if (n->steered) m_navigation->PauseAgent(n->handles[0], c.knockedDown > 0.0f);
    });
    m_registry.Each<VehicleComponent, RigidBodyComponent>([&](Entity e, VehicleComponent& v, RigidBodyComponent& rb) {
        auto* n = m_registry.TryGet<NavAgentComponent>(e);
        const float radius = v.bodyHalfExtents.x * 1.35f;
        const glm::vec3 forward = rb.currRotation * glm::vec3(0.0f, 0.0f, std::max(v.bodyHalfExtents.z - radius * 0.7f, 0.0f));
        const glm::vec3 feet = rb.currPosition - glm::vec3(0.0f, v.bodyHalfExtents.y + 0.4f, 0.0f);
        if (!n) {
            n = &m_registry.Add<NavAgentComponent>(e);
            for (uint32_t& h : n->handles) h = m_navigation->AddObstacle(feet, radius, 1.6f);
        }
        const glm::vec3 velocity = m_physics->GetLinearVelocity(rb.body);
        m_navigation->SetAgentBody(n->handles[0], feet + forward, velocity);
        m_navigation->SetAgentBody(n->handles[1], feet - forward, velocity);
    });

    m_navigation->UpdateAgents(dt);

    m_registry.Each<NavAgentComponent, CharacterComponent>([&](Entity, NavAgentComponent& n, CharacterComponent& c) {
        if (!n.steered) return;
        const bool moving = m_navigation->AgentStatus(n.handles[0]) == NavAgentStatus::Moving;
        if (moving || n.drives) c.moveVelocity = moving ? m_navigation->AgentVelocity(n.handles[0]) : glm::vec3(0.0f);
        n.drives = moving; // when idle, scripts may move the character themselves
    });
}

// ============================================================================ Characters
namespace {
float WrapPi(float a) { return std::remainder(a, 6.28318531f); }
glm::quat HeadingRotation(float heading) { return glm::angleAxis(heading, glm::vec3(0, 1, 0)); }
float HeadingOf(const glm::quat& q) {
    const glm::vec3 f = q * glm::vec3(0, 0, 1);
    return std::atan2(f.x, f.z);
}
} // namespace

void Engine::UpdateCharacters(float dt) {
    MAGE_PROFILE_SCOPE(m_profiler, "Characters");
    m_registry.Each<CharacterComponent>([&](Entity e, CharacterComponent& c) {
        if (c.character == InvalidCharacter) return;
        c.animationOverrideRemaining = std::max(0.0f, c.animationOverrideRemaining - dt);
        const bool down = c.knockedDown > 0.0f;
        if (down) {
            // The last moments pass only on the ground and with room to stand up (not under a car).
            const float next = c.knockedDown - dt;
            const bool mayRise = next > 0.4f || (c.grounded && (next > 0.0f || m_physics->CharacterFits(c.radius, c.height, c.currPosition, m_physics->GetCharacterBody(c.character))));
            c.knockedDown = mayRise ? std::max(next, 0.0f) : std::max(c.knockedDown, 0.01f);
        }

        // Grip of the ground (wet, snow, ice) and wading slow the character down.
        float grip = 1.0f;
        if (m_environment && c.grounded) grip = std::clamp(m_environment->SampleSurface(c.currPosition + glm::vec3(0, 0.1f, 0)).friction, 0.25f, 1.0f);
        const float wade = std::clamp(1.0f - c.waterDepth / 1.4f, 0.35f, 1.0f);
        if (!down && c.crouchRequested != c.crouched &&
            m_physics->SetCharacterHeight(c.character, c.crouchRequested ? c.crouchHeight : c.height))
            c.crouched = c.crouchRequested;
        CharacterMove move;
        move.velocity = down ? glm::vec3(0.0f) : c.moveVelocity * wade;
        move.acceleration = down ? 6.0f * grip : (glm::dot(move.velocity, move.velocity) < 0.01f ? c.deceleration : c.acceleration) * grip;
        move.airAcceleration = down ? 0.0f : c.airAcceleration;
        move.passThroughVehicles = down;
        move.jumpSpeed = c.jump && !down && !c.crouched ? c.jumpSpeed : 0.0f;
        c.jump = false;
        const CharacterState s = m_physics->UpdateCharacter(c.character, move, dt);

        c.prevPosition = c.currPosition;
        c.prevHeading = c.heading;
        c.currPosition = s.position;
        c.grounded = s.grounded;
        c.sliding = s.sliding;
        c.velocity = s.velocity;
        c.groundVelocity = s.groundVelocity;
        c.groundNormal = s.groundNormal;
        c.airTime = s.grounded ? 0.0f : c.airTime + dt;
        c.landingSpeed = s.landingSpeed;
        c.impactSpeed = s.impactSpeed;
        c.impactEntity = s.impactSpeed > 0.0f ? static_cast<Entity>(s.impactUserData) : NullEntity;

        // Footsteps: one per stride while walking on the ground, a heavy one on landing.
        if (c.footsteps && m_environment && !down) {
            const float horizontal = glm::length(glm::vec2(s.velocity.x - s.groundVelocity.x, s.velocity.z - s.groundVelocity.z));
            if (s.grounded) c.stepDistance += horizontal * dt;
            const float stride = horizontal > 3.2f ? 1.15f : 0.72f;
            const bool landed = s.landingSpeed > 2.0f;
            if ((s.grounded && c.stepDistance >= stride) || landed) {
                c.stepDistance = 0.0f;
                FootstepEvent step;
                step.position = s.position;
                step.speed = landed ? s.landingSpeed : horizontal;
                step.weight = landed ? std::clamp(s.landingSpeed / 4.0f, 1.0f, 2.0f) : 1.0f;
                step.listenerOwned = e == m_cameraTarget;
                m_pendingFootsteps.push_back(step);
            }
        }
        if (!down && (c.useFacingHeading || glm::length(glm::vec2(c.moveVelocity.x, c.moveVelocity.z)) > 0.1f)) {
            const float target = c.useFacingHeading ? c.facingHeading : std::atan2(c.moveVelocity.x, c.moveVelocity.z);
            c.heading += std::clamp(WrapPi(target - c.heading), -c.turnSpeed * dt, c.turnSpeed * dt);
        }
        if (!down && s.impactSpeed > c.knockdownSpeed) {
            glm::vec3 launch = s.impactDirection * s.impactSpeed;
            launch.y = std::max(launch.y, 0.0f) + std::min(s.impactSpeed * 0.25f, 4.0f);
            KnockDown(e, launch, 0.0f);
        }
    });
}

void Engine::KnockDown(Entity e, const glm::vec3& velocity, float seconds) {
    auto* c = m_registry.TryGet<CharacterComponent>(e);
    if (!c || c->character == InvalidCharacter) return;
    if (c->physicalKnockdown && StartCharacterRagdoll(e, velocity, seconds)) return;
    m_physics->SetCharacterVelocity(c->character, velocity);
    c->knockedDown = seconds > 0.0f ? seconds : c->knockdownSeconds;
    c->startKnockdownClip = true;
    // Falls backwards, away from what hit it.
    if (glm::length(glm::vec2(velocity.x, velocity.z)) > 0.1f) c->heading = c->prevHeading = std::atan2(-velocity.x, -velocity.z);
}

bool Engine::StartCharacterRagdoll(Entity e, const glm::vec3& velocity, float seconds) {
    auto& c = m_registry.Get<CharacterComponent>(e);
    auto* a = m_registry.TryGet<AnimatorComponent>(e);
    auto* mc = m_registry.TryGet<ModelComponent>(e);
    auto* tf = m_registry.TryGet<TransformComponent>(e);
    const Model* model = mc ? m_assets->GetModel(mc->model) : nullptr;
    if (!a || !model || !tf || glm::distance(c.currPosition, m_camera.position) > 65.0f) return false;
    unsigned active = 0;
    m_registry.Each<CharacterRagdollComponent>([&](Entity, CharacterRagdollComponent& r) { active += r.handle != InvalidRagdoll; });
    if (active >= 6) return false;
    if (const auto* existing = m_registry.TryGet<CharacterRagdollComponent>(e); existing && existing->handle != InvalidRagdoll) return false;

    auto& rig = model->rig;
    std::vector<glm::mat4> globals;
    if (const auto* state = m_animation->Get(e); state && state->globals.size() == rig.nodes.size()) globals = state->globals;
    else ComputeGlobals(rig, rig.RestPose(), globals);
    const glm::mat4 world = glm::translate(glm::mat4(1), c.currPosition + glm::vec3(0,c.originHeight,0)) *
        glm::mat4_cast(HeadingRotation(c.heading)) * glm::scale(glm::mat4(1),tf->scale);
    struct Profile { const char* bone; int parent; glm::vec3 center, half; float mass, swing; };
    const Profile profile[] = {
        {"Hips", -1, {0,.02f,0}, {.16f,.11f,.12f}, 15,45},
        {"Chest", 0, {0,.045f,0}, {.18f,.14f,.105f}, 17,38},
        {"Head", 1, {0,.055f,0}, {.085f,.105f,.085f}, 5,46},
        {"LeftUpLeg", 0, {0,-.17f,0}, {.075f,.17f,.075f}, 8,65},
        {"LeftLeg", 3, {0,-.17f,0}, {.055f,.17f,.055f}, 5,80},
        {"RightUpLeg", 0, {0,-.17f,0}, {.075f,.17f,.075f}, 8,65},
        {"RightLeg", 5, {0,-.17f,0}, {.055f,.17f,.055f}, 5,80},
        {"LeftArm", 1, {0,-.11f,0}, {.050f,.11f,.050f}, 4,90},
        {"LeftForeArm", 7, {0,-.105f,0}, {.045f,.105f,.045f}, 3,75},
        {"RightArm", 1, {0,-.11f,0}, {.050f,.11f,.050f}, 4,90},
        {"RightForeArm", 9, {0,-.105f,0}, {.045f,.105f,.045f}, 3,75}
    };
    std::vector<RagdollPart> parts;
    CharacterRagdollComponent record;
    const glm::vec3 scale = glm::clamp(glm::abs(tf->scale), glm::vec3(0.5f), glm::vec3(2.0f));
    for (const auto& part : profile) {
        const int node = rig.FindNode(part.bone);
        if (node < 0) return false;
        const auto joint = JointPose::FromMatrix(world * globals[node]);
        const glm::vec3 offset = part.center * scale;
        parts.push_back({joint.translation + joint.rotation * offset, joint.rotation, part.half * scale,
                         joint.translation, part.parent, part.mass, part.swing, 25.0f});
        record.bones.push_back({node, offset});
    }
    record.handle = m_physics->CreateRagdoll(parts, velocity);
    if (record.handle == InvalidRagdoll) return false;
    record.remaining = std::clamp(seconds > 0.0f ? seconds : c.knockdownSeconds, 0.65f, 5.0f);
    record.autoAnimate = c.autoAnimate;
    record.start = c.currPosition;
    if (!SetCharacterEnabled(e, false, {})) { m_physics->DestroyRagdoll(record.handle); return false; }
    m_registry.Add<CharacterRagdollComponent>(e) = std::move(record);
    mc->visible = true;
    c.knockedDown = 1.0f;
    return true;
}

void Engine::UpdateCharacterRagdolls(float dt) {
    m_registry.Each<CharacterRagdollComponent, CharacterComponent, AnimatorComponent, TransformComponent>(
        [&](Entity e, CharacterRagdollComponent& r, CharacterComponent& c, AnimatorComponent& a, TransformComponent& tf) {
        if (r.handle == InvalidRagdoll) {
            r.recovery = std::max(0.0f, r.recovery - dt);
            a.physicalWeight = r.recovery / 0.42f;
            if (r.recovery == 0.0f) a.physicalBones.reset();
            return;
        }
        const auto pelvis = m_physics->RagdollBody(r.handle, 0);
        glm::vec3 center;
        glm::quat rotation;
        m_physics->GetBodyTransform(pelvis, center, rotation);
        r.remaining -= dt;
        if (r.remaining <= 0.0f && (glm::length(m_physics->GetLinearVelocity(pelvis)) < 1.6f || r.remaining < -2.0f)) {
            const glm::vec3 offsets[] = {{0,0,0},{1.1f,0,0},{-1.1f,0,0},{0,0,1.1f},{0,0,-1.1f}};
            for (const auto& offset : offsets) {
                RaycastHit ground;
                const glm::vec3 origin = (r.remaining < -5.0f ? r.start : center) + offset + glm::vec3(0,1.0f,0);
                if (!m_physics->Raycast(origin, {0,-1,0}, 4.0f, ground) || ground.normal.y < 0.65f) continue;
                if (m_physics->GetMass(ground.body) > 0.0f) continue;
                if (SetCharacterEnabled(e, true, ground.point + glm::vec3(0,0.035f,0))) {
                    r.recovery = 0.42f;
                    c.autoAnimate = r.autoAnimate;
                    break;
                }
            }
        }
        if (r.recovery == 0.0f) tf.position = center - glm::vec3(0,0.55f,0);
        const glm::mat4 inverseWorld = glm::inverse(glm::translate(glm::mat4(1),tf.position) *
            glm::mat4_cast(tf.rotation) * glm::scale(glm::mat4(1),tf.scale));
        auto bones = std::make_shared<std::vector<AnimatorComponent::PhysicalBone>>();
        bones->reserve(r.bones.size());
        for (size_t i = 0; i < r.bones.size(); ++i) {
            glm::vec3 bodyCenter;
            glm::quat bodyRotation;
            m_physics->GetBodyTransform(m_physics->RagdollBody(r.handle, i), bodyCenter, bodyRotation);
            const auto& bone = r.bones[i];
            const glm::vec3 joint = bodyCenter - bodyRotation * bone.center;
            bones->push_back({bone.node, inverseWorld * glm::translate(glm::mat4(1),joint) * glm::mat4_cast(bodyRotation)});
        }
        a.physicalBones = std::move(bones);
        a.physicalWeight = 1.0f;
        if (r.recovery > 0.0f) {
            m_physics->DestroyRagdoll(r.handle);
            r.handle = InvalidRagdoll;
        }
    });
}

bool Engine::SetCharacterEnabled(Entity e, bool enabled, const glm::vec3& position) {
    auto* c = m_registry.TryGet<CharacterComponent>(e);
    auto* t = m_registry.TryGet<TransformComponent>(e);
    if (!c || !t) return false;
    if (enabled) {
        const BodyHandle self = c->character != InvalidCharacter ? m_physics->GetCharacterBody(c->character) : InvalidBody;
        if (!m_physics->CharacterFits(c->radius, c->height, position, self)) return false;
        const auto previous = c->character;
        CharacterDesc d;
        d.position = position;
        d.radius = c->radius;
        d.height = c->height;
        d.mass = c->mass;
        d.stepHeight = c->stepHeight;
        d.maxSlopeDegrees = c->maxSlopeDegrees;
        d.pushForce = c->pushForce;
        const auto replacement = m_physics->CreateCharacter(d, e);
        if (replacement == InvalidCharacter) return false;
        if (previous != InvalidCharacter) m_physics->DestroyCharacter(previous);
        c->character = replacement;
        c->prevPosition = c->currPosition = position;
        c->heading = c->prevHeading = HeadingOf(t->rotation);
        c->velocity = c->groundVelocity = c->moveVelocity = glm::vec3(0.0f);
        c->knockedDown = c->airTime = c->impactSpeed = c->landingSpeed = 0.0f;
        c->crouched = c->crouchRequested = false;
        c->animationOverrideRemaining = 0.0f;
        c->jump = c->grounded = c->startKnockdownClip = false;
        t->position = position + glm::vec3(0.0f, c->originHeight, 0.0f);
    } else if (c->character != InvalidCharacter) {
        m_physics->DestroyCharacter(c->character);
        c->character = InvalidCharacter;
        c->grounded = false;
        c->velocity = glm::vec3(0.0f);
    }
    if (auto* mc = m_registry.TryGet<ModelComponent>(e)) mc->visible = enabled;
    if (auto* mc = m_registry.TryGet<MeshComponent>(e)) mc->visible = enabled;
    return true;
}

// Picks clips by name from the movement: idle, walk, run, fall, knockdown (missing ones are skipped).
void Engine::AnimateCharacters(float dt) {
    m_registry.Each<CharacterComponent, AnimatorComponent, ModelComponent>([&](Entity e, CharacterComponent& c, AnimatorComponent& a, ModelComponent& mc) {
        const Model* model = m_assets->GetModel(mc.model);
        if (!model || !c.autoAnimate || c.character == InvalidCharacter) return;
        const Rig& rig = model->rig;
        if (c.groundIK) {
            const auto* previous = m_animation->Get(e);
            const auto* transform = m_registry.TryGet<TransformComponent>(e);
            const float relativeSpeed = glm::length(c.velocity - c.groundVelocity);
            const float phase = a.clip >= 0 && rig.clips[a.clip].duration > 0.0f ? a.time / rig.clips[a.clip].duration : 0.0f;
            if (previous && previous->model == mc.model && transform) {
                const glm::mat4 world = glm::translate(glm::mat4(1),transform->position) * glm::mat4_cast(transform->rotation) *
                    glm::scale(glm::mat4(1),transform->scale);
                const auto inverse = glm::inverse(world);
                for (int i = 0; i < 2; ++i) {
                    auto& foot = a.feet[i];
                    foot.foot = rig.FindNode(i == 0 ? "LeftFoot" : "RightFoot");
                    foot.knee = foot.foot >= 0 ? rig.nodes[foot.foot].parent : -1;
                    foot.hip = foot.knee >= 0 ? rig.nodes[foot.knee].parent : -1;
                    float weight = 0.0f;
                    const float swing = std::cos(phase * 6.2831853f + i * 3.1415927f);
                    if (foot.hip >= 0 && c.grounded && c.knockedDown <= 0.0f && c.animationOverrideRemaining <= 0.0f && relativeSpeed < 4.4f) {
                        const glm::vec3 ankle(world * previous->globals[foot.foot][3]);
                        RaycastHit hit;
                        if (m_physics->Raycast(ankle + glm::vec3(0,.22f,0), {0,-1,0}, .51f, hit,
                                m_physics->GetCharacterBody(c.character)) && hit.normal.y > .62f) {
                            const glm::vec3 target = ankle + glm::vec3(0,std::clamp(hit.point.y + .075f - ankle.y,-.23f,.23f),0);
                            foot.position = glm::vec3(inverse * glm::vec4(target,1));
                            foot.normal = glm::inverse(transform->rotation) * hit.normal;
                            weight = relativeSpeed < 0.18f ? .82f : std::clamp(.40f - .55f * swing, 0.0f, .75f);
                        }
                    }
                    foot.weight += (weight - foot.weight) * (1.0f - std::exp(-dt * 13.0f));
                    if (foot.weight < .003f) foot.weight = 0.0f;
                }
            }
        }
        const int idle = rig.FindClip("idle"), walk = rig.FindClip("walk"), run = rig.FindClip("run");
        if (c.startKnockdownClip) {
            c.startKnockdownClip = false;
            PlayClip(a, rig, rig.FindClip("knockdown"), 0.08f, false, 1.0f);
        }
        if (c.knockedDown > 0.0f || c.animationOverrideRemaining > 0.0f) return;
        if (!c.grounded && c.airTime > 0.15f) {
            if (PlayClip(a, rig, rig.FindClip("fall"), 0.2f, true, 1.0f)) return;
        }
        const glm::vec3 relative = c.velocity - c.groundVelocity;
        const float speed = glm::length(glm::vec2(relative.x, relative.z));
        if (c.crouched && PlayClip(a, rig, rig.FindClip(speed < 0.15f ? "crouch_idle" : "crouch_walk"), 0.15f, true, speed < 0.15f ? 1.0f : std::clamp(speed / 1.30f, 0.45f, 1.6f))) return;
        if (speed < 0.15f) {
            PlayClip(a, rig, idle, 0.2f, true, 1.0f);
            a.blendClip = -1;
            a.blendWeight = 0.0f;
            return;
        }
        const auto* t = m_registry.TryGet<TransformComponent>(e);
        const float scale = t ? std::max(std::abs(t->scale.z), 1e-3f) : 1.0f;
        auto natural = [&](int clip, float fallback) {
            const float v = clip >= 0 ? ClipTravelSpeed(rig, rig.clips[static_cast<size_t>(clip)]) : 0.0f;
            return v > 0.1f ? v * scale : fallback;
        };
        const float walkSpeed = natural(walk, 1.4f), runSpeed = natural(run, 4.2f);
        if (c.useFacingHeading) {
            const glm::vec3 forward(std::sin(c.heading), 0, std::cos(c.heading));
            const glm::vec3 right(-forward.z, 0, forward.x);
            const float longitudinal = glm::dot(relative, forward), lateral = glm::dot(relative, right);
            const int sideClip = rig.FindClip(lateral > 0.0f ? "strafe_right" : "strafe_left");
            const int axialClip = longitudinal < 0.0f ? rig.FindClip("walk_back") : speed > runSpeed ? run : walk;
            if ((sideClip >= 0 && std::abs(lateral) > 0.1f) || (longitudinal < 0.0f && axialClip >= 0)) {
                const bool sideDominant = axialClip < 0 || (sideClip >= 0 && std::abs(lateral) >= std::abs(longitudinal));
                const int primary = sideDominant ? sideClip : axialClip;
                const int secondary = sideDominant ? axialClip : sideClip;
                if (PlayClip(a, rig, primary, 0.15f, true, std::clamp(speed / walkSpeed, 0.5f, 2.0f))) {
                    a.blendClip = secondary;
                    a.blendWeight = secondary < 0 ? 0.0f :
                        (sideDominant ? std::abs(longitudinal) : std::abs(lateral)) / (std::abs(longitudinal) + std::abs(lateral));
                    return;
                }
            }
        }
        if (idle >= 0 && walk >= 0 && run >= 0) {
            const int sprint = rig.FindClip("sprint");
            const float sprintSpeed = std::max(runSpeed + 0.5f, natural(sprint, 5.8f));
            const int primary = speed < walkSpeed ? idle : speed < runSpeed ? walk : run;
            const int secondary = primary == idle ? walk : primary == walk ? run : sprint;
            const float low = primary == idle ? 0.0f : primary == walk ? walkSpeed : runSpeed;
            const float high = primary == idle ? walkSpeed : primary == walk ? runSpeed : sprintSpeed;
            const float weight = std::clamp((speed - low) / std::max(0.1f, high - low), 0.0f, 1.0f);
            const float strideSpeed = primary == idle ? walkSpeed : primary == walk ? glm::mix(walkSpeed, runSpeed, weight) :
                sprint >= 0 ? glm::mix(runSpeed, sprintSpeed, weight) : runSpeed;
            const float rate = std::clamp(speed / strideSpeed, 0.55f, 2.0f);
            const float phase = a.clip >= 0 && rig.clips[a.clip].duration > 0.0f
                ? a.time / rig.clips[a.clip].duration : 0.0f;
            const bool preservePhase = a.clip == walk || a.clip == run || a.clip == sprint;
            const bool changed = a.clip != primary;
            PlayClip(a, rig, primary, 0.16f, true, rate);
            if (changed && preservePhase && primary != idle) a.time = phase * rig.clips[primary].duration;
            a.blendClip = secondary;
            a.blendWeight = secondary >= 0 ? weight : 0.0f;
            return;
        }
        const float middle = (walkSpeed + runSpeed) * 0.5f;
        c.running = speed > middle * (c.running ? 0.9f : 1.1f);
        const int sprint = rig.FindClip("sprint");
        int clip = speed > runSpeed * 1.25f && sprint >= 0 ? sprint : c.running ? run : walk;
        if (clip < 0) clip = c.running ? walk : run;
        PlayClip(a, rig, clip, 0.2f, true, std::clamp(speed / (clip == run ? runSpeed : walkSpeed), 0.4f, 2.5f));
    });
}

void Engine::InterpolateTransforms(float alpha) {
    m_registry.Each<CharacterComponent, TransformComponent>([&](Entity, CharacterComponent& c, TransformComponent& t) {
        if (c.character == InvalidCharacter) return;
        t.position = glm::mix(c.prevPosition, c.currPosition, alpha) + glm::vec3(0.0f, c.originHeight, 0.0f);
        t.rotation = HeadingRotation(c.prevHeading + WrapPi(c.heading - c.prevHeading) * alpha);
    });
    m_registry.Each<RigidBodyComponent, TransformComponent>([&](Entity, RigidBodyComponent& rb, TransformComponent& t) {
        if (rb.motion == BodyMotion::Static) return;
        t.position = glm::mix(rb.prevPosition, rb.currPosition, alpha);
        t.rotation = glm::slerp(rb.prevRotation, rb.currRotation, alpha);
    });
}

// ============================================================================ Rendering
void Engine::SetViewportSize(int width, int height) {
    m_viewportWidth = std::max(width, 1);
    m_viewportHeight = std::max(height, 1);
}

void Engine::SubmitScene() {
    MAGE_PROFILE_SCOPE(m_profiler, "Render.Submit");
    Renderer& r = *m_renderer;

    m_registry.Each<MeshComponent, TransformComponent>([&](Entity, MeshComponent& m, TransformComponent& t) {
        if (!m.visible) return;
        DrawCommand cmd;
        cmd.mesh = m.mesh;
        cmd.model = t.Matrix();
        cmd.material = Material{m.albedo, m.metallic, m.roughness, m.checkerScale, m.emissive,
                                m.clearcoat, m.clearcoatRoughness, m.transmission, m.ior,
                                m.baseColorTexture, m.metallicRoughnessTexture, m.normalTexture, m.emissiveTexture};
        cmd.castShadows = m.castShadows;
        r.Submit(cmd);
    });

    m_registry.Each<ModelComponent, TransformComponent>([&](Entity e, ModelComponent& m, TransformComponent& t) {
        const Model* model = m.visible ? m_assets->GetModel(m.model) : nullptr;
        if (!model) return;
        const glm::mat4 world = t.Matrix();
        const AnimationSystem::Instance* anim = m_animation->Get(e);
        if (anim && (anim->model != m.model || anim->geometry.size() != model->parts.size())) anim = nullptr;
        for (size_t i = 0; i < model->parts.size(); ++i) {
            const Model::Part& part = model->parts[i];
            DrawCommand cmd{part.mesh, world * part.transform, part.material, m.castShadows};
            if (anim && part.skin >= 0) cmd.skinned = &anim->geometry[i];
            else if (anim && part.node >= 0) cmd.model = world * anim->globals[static_cast<size_t>(part.node)];
            r.Submit(cmd);
        }
    });

    // Vehicles: wheels (from the Jolt suspension state) + a cabin on top of the chassis.
    const MeshHandle cylinder = r.Meshes().Find("cylinder");
    const MeshHandle cube = r.Meshes().Find("cube");
    m_registry.Each<VehicleComponent, TransformComponent>([&](Entity, VehicleComponent& v, TransformComponent& t) {
        glm::vec3 position = t.position;
        glm::quat rotation = t.rotation;
        if (v.vehicle == InvalidVehicle && v.aiInteractionBody != InvalidBody)
            m_physics->GetBodyTransform(v.aiInteractionBody, position, rotation);
        const glm::mat4 body = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
        for (const auto& seat : v.seats) {
            if (seat.door <= 0.0f) continue;
            const float side = seat.openSide != 0 ? static_cast<float>(seat.openSide) : seat.access.x < 0.0f ? -1.0f : 1.0f;
            const auto he = v.bodyHalfExtents;
            const float length = he.z * 0.48f;
            auto hinge = glm::translate(body, glm::vec3(side * he.x, he.y, seat.access.z + length * 0.5f));
            hinge = glm::rotate(hinge, -side * seat.door * 1.15f, glm::vec3(0,1,0));
            DrawCommand door;
            door.mesh = cube;
            door.model = glm::scale(glm::translate(hinge, glm::vec3(0,0.035f,-length*0.5f)), {0.085f,0.40f,length});
            door.material = Material{glm::vec3(0.24f,0.27f,0.30f),0.4f,0.4f};
            r.Submit(door);
        }
        if (!v.proceduralShell) return;
        const float radius = m_physics->GetWheelRadius(v.vehicle);
        const float width = m_physics->GetWheelWidth(v.vehicle);
        for (int i = 0; i < m_physics->GetWheelCount(v.vehicle); ++i) {
            const glm::mat4 wheel = body * m_physics->GetWheelLocalTransform(v.vehicle, i);
            DrawCommand tire;
            tire.mesh = cylinder;
            tire.model = glm::scale(wheel, glm::vec3(radius * 2.0f, width, radius * 2.0f));
            tire.material = Material{glm::vec3(0.035f), 0.0f, 0.9f, 0.0f, glm::vec3(0.0f)};
            r.Submit(tire);
            DrawCommand hub;
            hub.mesh = cylinder;
            hub.model = glm::scale(wheel, glm::vec3(radius * 1.1f, width * 1.04f, radius * 1.1f));
            hub.material = Material{glm::vec3(0.91f, 0.92f, 0.92f), 1.0f, 0.18f, 0.0f, glm::vec3(0.0f)};
            r.Submit(hub);
        }
        const glm::vec3 he = v.bodyHalfExtents;
        DrawCommand cabin;
        cabin.mesh = cube;
        cabin.model = glm::scale(glm::translate(body, glm::vec3(0.0f, he.y + 0.27f, -0.25f)),
                                 glm::vec3(he.x * 1.7f, 0.55f, he.z * 1.0f));
        // Tinted thin-walled glass (path traced: see-through with reflections; raster: dark).
        cabin.material = Material{glm::vec3(0.42f, 0.5f, 0.52f), 0.0f, 0.03f, 0.0f, glm::vec3(0.0f), 0.0f, 0.05f, 0.9f, 1.52f};
        r.Submit(cabin);
        // Interior (seats / dash) seen through the tinted glass.
        DrawCommand interior;
        interior.mesh = cube;
        interior.model = glm::scale(glm::translate(body, glm::vec3(0.0f, he.y + 0.12f, -0.25f)),
                                    glm::vec3(he.x * 1.6f, 0.36f, he.z * 0.92f));
        interior.material = Material{glm::vec3(0.025f, 0.024f, 0.023f), 0.0f, 0.85f, 0.0f, glm::vec3(0.0f)};
        r.Submit(interior);
        // Tail lights.
        for (float side : {-1.0f, 1.0f}) {
            DrawCommand light;
            light.mesh = cube;
            light.model = glm::scale(glm::translate(body, glm::vec3(side * he.x * 0.7f, he.y * 0.3f, -he.z - 0.01f)),
                                     glm::vec3(0.35f, 0.12f, 0.04f));
            const bool braking = v.brake > 0.0f || v.throttle < 0.0f;
            light.material = Material{glm::vec3(0.6f, 0.02f, 0.02f), 0.0f, 0.3f, 0.0f,
                                      glm::vec3(braking ? 1.2f : 0.25f, braking ? 0.02f : 0.004f, 0.0f), 1.0f, 0.02f};
            light.castShadows = false;
            r.Submit(light);
        }
    });
}

uint64_t Engine::GetViewportTextureId() const { return m_vulkanDisplay ? m_renderer->VulkanViewportTexture() : m_viewportTexture; }

void Engine::RenderFrameVulkan() {
    int fbWidth = 0, fbHeight = 0;
    m_window->GetFramebufferSize(fbWidth, fbHeight);
    int sceneW = fbWidth, sceneH = fbHeight;
    if (m_config.editorMode) { // the scene fills the viewport panel; the swapchain carries the UI
        sceneW = m_viewportWidth;
        sceneH = m_viewportHeight;
        m_renderer->SetVulkanEditorViewport(sceneW, sceneH);
    }
    {
        MAGE_PROFILE_SCOPE(m_profiler, "Render.Scene");
        m_renderer->BeginFrame(m_camera, sceneW, sceneH);
        SubmitScene();
        SubmitEnvironment();
        if (drawNavMesh) {
            std::vector<glm::vec3> lines;
            m_navigation->DebugEdges(m_camera.target, 45.0f, lines);
            for (size_t i = 0; i + 1 < lines.size(); i += 2)
                m_renderer->DrawLine(lines[i] + glm::vec3(0, 0.06f, 0), lines[i + 1] + glm::vec3(0, 0.06f, 0), {0.1f, 0.75f, 1.0f});
        }
        if (OnRender) OnRender();
        if (drawPhysicsDebug) {
            MAGE_PROFILE_SCOPE(m_profiler, "Render.PhysicsDebug");
            PhysicsWorld::DebugDrawSettings dds;
            dds.constraints = drawPhysicsConstraints;
            dds.boundingBoxes = drawPhysicsBounds;
            m_physics->DebugDraw(*m_renderer, m_camera.position, dds);
        }
    }
    {
        MAGE_PROFILE_SCOPE(m_profiler, "Render.ImGui");
        BuildPendingFonts();
        m_renderer->VulkanImGuiNewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        if (OnImGui) OnImGui();
        DrawLabels();
        ImGui::Render();
    }
    if (m_input.IsKeyPressedRaw(GLFW_KEY_F12))
        m_screenshotPath = std::format("mage_screenshot_{:03}.bmp", m_screenshotCounter++);
    std::vector<uint8_t> shot;
    {
        MAGE_PROFILE_SCOPE(m_profiler, "Render.Present");
        // Automated (background) runs screenshot the scene without UI, like the OpenGL path; interactive runs capture the presented frame.
        const bool sceneOnly = m_config.background && !m_config.editorMode && !m_screenshotPath.empty();
        m_renderer->PresentVulkan(m_screenshotPath.empty() || sceneOnly ? nullptr : &shot);
        if (sceneOnly) m_renderer->CaptureVulkan(fbWidth, fbHeight, shot);
    }
    if (!m_screenshotPath.empty()) {
        if (!shot.empty()) SaveScreenshotRgba(shot, fbWidth, fbHeight);
        else m_screenshotPath.clear();
    }
}

void Engine::SaveScreenshotRgba(const std::vector<uint8_t>& rgba, int width, int height) {
    width = static_cast<int>(rgba.size() / 4 / std::max(height, 1));
    std::vector<uint8_t> bgra(rgba.size());
    for (int y = 0; y < height; ++y) // BMP rows are bottom-up
        for (int x = 0; x < width; ++x) {
            const size_t s = (static_cast<size_t>(y) * width + x) * 4, d = (static_cast<size_t>(height - 1 - y) * width + x) * 4;
            bgra[d] = rgba[s + 2]; bgra[d + 1] = rgba[s + 1]; bgra[d + 2] = rgba[s]; bgra[d + 3] = 255;
        }
    uint8_t header[54] = {'B', 'M'};
    auto put32 = [&](int offset, uint32_t v) { for (int i = 0; i < 4; ++i) header[offset + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put32(2, 54 + static_cast<uint32_t>(bgra.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(width));
    put32(22, static_cast<uint32_t>(height));
    header[26] = 1;
    header[28] = 32;
    put32(34, static_cast<uint32_t>(bgra.size()));
    std::ofstream out(m_screenshotPath, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
    if (out) Log::Info("Screenshot saved: {}", m_screenshotPath.string());
    else Log::Error("Could not write screenshot {}", m_screenshotPath.string());
    m_screenshotPath.clear();
}

void Engine::RenderFrame() {
    int fbWidth = 0, fbHeight = 0;
    m_window->GetFramebufferSize(fbWidth, fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) return;
    if (m_vulkanDisplay) { RenderFrameVulkan(); return; }

    int width = fbWidth, height = fbHeight;
    uint32_t target = 0;
    if (m_config.background && !m_config.editorMode) {
        // Hidden window: render into an off-screen target of the configured size (screenshots read it).
        width = m_config.width;
        height = m_config.height;
        RenderTarget& rt = m_renderer->GetViewportTarget(width, height);
        target = rt.fbo;
    } else if (m_config.editorMode) {
        RenderTarget& rt = m_renderer->GetViewportTarget(m_viewportWidth, m_viewportHeight);
        width = rt.width;
        height = rt.height;
        target = rt.fbo;
        m_viewportTexture = rt.color;
    }

    {
        MAGE_PROFILE_SCOPE(m_profiler, "Render.Scene");
        m_renderer->BeginFrame(m_camera, width, height);
        SubmitScene();
        SubmitEnvironment();
        if (drawNavMesh) {
            std::vector<glm::vec3> lines;
            m_navigation->DebugEdges(m_camera.target, 45.0f, lines);
            for (size_t i = 0; i + 1 < lines.size(); i += 2)
                m_renderer->DrawLine(lines[i] + glm::vec3(0, 0.06f, 0), lines[i + 1] + glm::vec3(0, 0.06f, 0), {0.1f, 0.75f, 1.0f});
        }
        if (OnRender) OnRender();
        if (drawPhysicsDebug) {
            MAGE_PROFILE_SCOPE(m_profiler, "Render.PhysicsDebug");
            PhysicsWorld::DebugDrawSettings dds;
            dds.constraints = drawPhysicsConstraints;
            dds.boundingBoxes = drawPhysicsBounds;
            m_physics->DebugDraw(*m_renderer, m_camera.position, dds);
        }
        m_renderer->EndFrame(target);
    }

    {
        MAGE_PROFILE_SCOPE(m_profiler, "Render.ImGui");
        using namespace gl;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, fbWidth, fbHeight);
        if (m_config.editorMode) {
            glClearColor(0.08f, 0.08f, 0.09f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }
        BuildPendingFonts();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        if (OnImGui) OnImGui();
        DrawLabels();
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

    if (m_input.IsKeyPressedRaw(GLFW_KEY_F12))
        m_screenshotPath = std::format("mage_screenshot_{:03}.bmp", m_screenshotCounter++);
    if (!m_screenshotPath.empty()) WriteScreenshot(m_config.background && !m_config.editorMode ? m_config.width : fbWidth,
                                                   m_config.background && !m_config.editorMode ? m_config.height : fbHeight);

    m_window->SwapBuffers();
}

// ============================================================================ Animation
bool Engine::PlayAnimation(Entity e, const std::string& clip, float fade, bool loop, float speed) {
    auto* a = m_registry.TryGet<AnimatorComponent>(e);
    const auto* mc = m_registry.TryGet<ModelComponent>(e);
    const Model* model = a && mc ? m_assets->GetModel(mc->model) : nullptr;
    return model && PlayClip(*a, model->rig, model->rig.FindClip(clip), fade, loop, speed);
}

int Engine::LoadAnimations(Entity e, const std::string& path) {
    const auto* mc = m_registry.TryGet<ModelComponent>(e);
    return mc ? m_assets->LoadAnimations(mc->model, path) : -1;
}

bool Engine::GetBoneTransform(Entity e, const std::string& bone, glm::mat4& world) const {
    const auto* mc = m_registry.TryGet<ModelComponent>(e);
    const auto* t = m_registry.TryGet<TransformComponent>(e);
    const Model* model = mc && t ? m_assets->GetModel(mc->model) : nullptr;
    const int node = model ? model->rig.FindNode(bone) : -1;
    if (node < 0) return false;
    const AnimationSystem::Instance* anim = m_animation->Get(e);
    if (anim && anim->model == mc->model) {
        world = t->Matrix() * anim->globals[static_cast<size_t>(node)];
    } else {
        std::vector<glm::mat4> globals;
        ComputeGlobals(model->rig, model->rig.RestPose(), globals);
        world = t->Matrix() * globals[static_cast<size_t>(node)];
    }
    return true;
}

// ============================================================================ Fonts & text
int Engine::LoadFont(const std::string& path, float size) {
    size = std::clamp(size, 4.0f, 256.0f);
    const std::filesystem::path file = m_assets->Resolve(path);
    const std::string key = std::format("{}@{:.1f}", PathToUtf8(file), size);
    for (size_t i = 0; i < m_fonts.size(); ++i)
        if (m_fonts[i].key == key) return static_cast<int>(i) + 1;
    std::string error;
    if (!ValidateFont(file, error)) {
        Log::Error("Font '{}': {}", path, error);
        return 0;
    }
    m_fonts.push_back({key, file, size, nullptr});
    m_fontsDirty = true;
    return static_cast<int>(m_fonts.size());
}

void Engine::DrawLabel(const std::string& text, const glm::vec2& position, float size, const glm::vec4& color, int font) {
    m_labels.push_back({text, position, size, color, font});
}

void Engine::BuildPendingFonts() { // must run outside an ImGui frame
    if (!m_fontsDirty) return;
    m_fontsDirty = false;
    // Latin, Greek, Cyrillic and general punctuation.
    static const ImWchar ranges[] = {0x0020, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x2010, 0x205E, 0x20A0, 0x20BF, 0};
    ImGuiIO& io = ImGui::GetIO();
    for (FontEntry& f : m_fonts) {
        if (f.font) continue;
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(f.file, bytes) || bytes.empty()) continue;
        void* copy = ImGui::MemAlloc(bytes.size()); // the atlas owns and frees this
        std::memcpy(copy, bytes.data(), bytes.size());
        f.font = io.Fonts->AddFontFromMemoryTTF(copy, static_cast<int>(bytes.size()), f.size, nullptr, ranges);
    }
    if (m_vulkanDisplay) {
        if (!m_renderer->RebuildVulkanFonts()) Log::Error("Font atlas could not be built");
        return;
    }
    ImGui_ImplOpenGL3_DestroyFontsTexture();
    if (!io.Fonts->Build() || !ImGui_ImplOpenGL3_CreateFontsTexture()) Log::Error("Font atlas could not be built");
}

void Engine::DrawLabels() {
    if (m_labels.empty()) return;
    ImDrawList* dl = m_config.editorMode ? ImGui::GetForegroundDrawList() : ImGui::GetBackgroundDrawList();
    const ImVec2 o = m_config.editorMode ? ImVec2(m_viewportOrigin.x, m_viewportOrigin.y) : ImGui::GetMainViewport()->Pos;
    if (m_config.editorMode) dl->PushClipRect(o, ImVec2(o.x + static_cast<float>(m_viewportWidth), o.y + static_cast<float>(m_viewportHeight)), true);
    for (const Label& l : m_labels) {
        auto* font = l.font > 0 && l.font <= static_cast<int>(m_fonts.size()) ? static_cast<ImFont*>(m_fonts[static_cast<size_t>(l.font) - 1].font) : nullptr;
        dl->AddText(font ? font : ImGui::GetFont(), l.size, ImVec2(o.x + l.position.x, o.y + l.position.y),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(l.color.r, l.color.g, l.color.b, l.color.a)), l.text.c_str());
    }
    if (m_config.editorMode) dl->PopClipRect();
    m_labels.clear();
}

void Engine::WriteScreenshot(int width, int height) {
    using namespace gl;
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (m_config.background && !m_config.editorMode) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_renderer->GetViewportTarget(width, height).fbo); // the scene without UI
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glReadBuffer(GL_BACK);
    }
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (size_t i = 0; i < pixels.size(); i += 4) {
        std::swap(pixels[i], pixels[i + 2]); // RGBA -> BGRA
        pixels[i + 3] = 255;
    }

    // BMP rows are bottom-up, exactly like glReadPixels.
    const uint32_t dataSize = static_cast<uint32_t>(pixels.size());
    uint8_t header[54] = {'B', 'M'};
    auto put32 = [&](int offset, uint32_t v) { for (int i = 0; i < 4; ++i) header[offset + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(width));
    put32(22, static_cast<uint32_t>(height));
    header[26] = 1;
    header[28] = 32;
    put32(34, dataSize);

    std::ofstream out(m_screenshotPath, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    if (out) Log::Info("Screenshot saved: {}", m_screenshotPath.string());
    else Log::Error("Could not write screenshot {}", m_screenshotPath.string());
    m_screenshotPath.clear();
}

// ============================================================================ Entities
Entity Engine::CreateEntity(const std::string& name) {
    const Entity e = m_registry.Create();
    m_registry.Add<NameComponent>(e).name = name;
    return e;
}

void Engine::DestroyEntity(Entity entity) {
    if (m_registry.Valid(entity) && std::find(m_destroyQueue.begin(), m_destroyQueue.end(), entity) == m_destroyQueue.end())
        m_destroyQueue.push_back(entity);
}

void Engine::FlushDestroyQueue() {
    // Swap first: destroying a script may queue more destructions.
    while (!m_destroyQueue.empty()) {
        std::vector<Entity> queue;
        queue.swap(m_destroyQueue);
        for (Entity e : queue) DestroyEntityNow(e);
    }
}

void Engine::DestroyEntityNow(Entity e) {
    if (const auto* c = m_registry.TryGet<CharacterComponent>(e); c && c->interactionVehicle != NullEntity) {
        if (auto* v = m_registry.TryGet<VehicleComponent>(c->interactionVehicle)) {
            for (auto& seat : v->seats) {
                if (seat.occupant != e) continue;
                seat.occupant = NullEntity;
                seat.door = 0.0f;
            }
            if (v->driver == e) {
                v->driver = NullEntity;
                v->throttle = v->steering = v->handBrake = 0.0f;
                v->brake = 1.0f;
            }
        }
    }
    if (const auto* ragdoll = m_registry.TryGet<CharacterRagdollComponent>(e)) m_physics->DestroyRagdoll(ragdoll->handle);
    if (!m_registry.Valid(e)) return;
    if (auto* s = m_registry.TryGet<ScriptComponent>(e); s && s->instantiated) m_scripts->DestroyInstance(e);
    if (auto* a = m_registry.TryGet<AudioSourceComponent>(e); a && a->emitter) m_audio->DestroyEmitter(a->emitter);
    if (m_envAudio && m_registry.Has<VehicleComponent>(e)) m_envAudio->RemoveVehicle(e);
    if (m_water) m_water->Forget(e);
    if (auto* v = m_registry.TryGet<VehicleComponent>(e)) m_physics->DestroyVehicle(v->vehicle);
    if (auto* rb = m_registry.TryGet<RigidBodyComponent>(e)) m_physics->DestroyBody(rb->body);
    ReleaseNavigation(e);
    if (auto* c = m_registry.TryGet<CharacterComponent>(e)) m_physics->DestroyCharacter(c->character);
    if (m_streamingFocus == e) m_streamingFocus = NullEntity;
    if (m_cameraTarget == e) m_cameraTarget = NullEntity;
    m_registry.Destroy(e);
}

Entity Engine::SpawnPrimitive(const SpawnDesc& d) {
    ModelHandle modelHandle = InvalidModel;
    if (!d.model.empty()) {
        modelHandle = m_assets->LoadModel(d.model);
        if (modelHandle == InvalidModel) return NullEntity;
    }
    const Model* model = m_assets->GetModel(modelHandle);

    const Entity e = CreateEntity(d.name);
    auto& t = m_registry.Add<TransformComponent>(e);
    t.position = d.position;
    t.rotation = glm::normalize(d.rotation);
    t.scale = d.scale;

    if (model) {
        auto& mc = m_registry.Add<ModelComponent>(e);
        mc.model = modelHandle;
        mc.castShadows = d.castShadows;
        for (const std::string& file : d.animationFiles) m_assets->LoadAnimations(modelHandle, file);
        if (!model->rig.Empty()) {
            auto& a = m_registry.Add<AnimatorComponent>(e);
            int clip = model->rig.FindClip(d.animation);
            if (d.animation.empty()) {
                clip = model->rig.FindClip("idle");
                if (clip < 0) clip = 0; // PlayClip ignores it when there are no clips
            } else if (clip < 0 && d.animation != "none") {
                Log::Warn("Model '{}' has no animation '{}'", d.model, d.animation);
            }
            PlayClip(a, model->rig, clip, 0.0f, true, 1.0f);
        }
    } else {
    auto& m = m_registry.Add<MeshComponent>(e);
    m.mesh = m_renderer->Meshes().Find(d.mesh);
    if (m.mesh == InvalidMesh) m.mesh = m_renderer->Meshes().Find("cube");
    m.albedo = d.albedo;
    m.emissive = d.emissive;
    m.metallic = d.metallic;
    m.roughness = d.roughness;
    m.checkerScale = d.checkerScale;
    m.clearcoat = d.clearcoat;
    m.clearcoatRoughness = d.clearcoatRoughness;
    m.transmission = d.transmission;
    m.ior = d.ior;
    m.castShadows = d.castShadows;
    if (!d.texture.empty()) m.baseColorTexture = m_assets->LoadTexture(d.texture);
    }

    if (d.physics == SpawnPhysics::Character) {
        auto& c = m_registry.Add<CharacterComponent>(e);
        AABB box{glm::vec3(-0.5f), glm::vec3(0.5f)};
        if (model) box = model->bounds;
        const glm::vec3 scale = glm::abs(d.scale);
        c.height = std::clamp((box.max.y - box.min.y) * scale.y, 0.4f, 10.0f);
        c.radius = std::min(0.3f * c.height / 1.8f, c.height * 0.45f);
        c.originHeight = -box.min.y * scale.y;
        if (d.mass > 0.0f) c.mass = d.mass;
        if (auto* a = m_registry.TryGet<AnimatorComponent>(e)) a->inPlace = true;
        if (!d.animation.empty()) c.autoAnimate = false; // an explicit clip wins
        if (!SetCharacterEnabled(e, true, d.position - glm::vec3(0.0f, c.originHeight, 0.0f))) Log::Warn("Character '{}' has no room to stand and starts disabled", d.name);
    } else if (d.physics != SpawnPhysics::None) {
        BodyDesc b;
        b.shape = ShapeForMesh(d.mesh);
        const glm::vec3 s = glm::abs(d.scale);
        if (model) {
            b.shape = d.physics == SpawnPhysics::Static ? ShapeType::Mesh : ShapeType::ConvexHull;
            b.points.reserve(model->collisionVertices.size());
            for (const glm::vec3& p : model->collisionVertices) b.points.push_back(p * d.scale);
            if (b.shape == ShapeType::Mesh) b.triangles = model->collisionIndices;
        } else if (b.shape == ShapeType::Sphere) b.halfExtents = glm::vec3(std::max({s.x, s.y, s.z}) * 0.5f);
        else if (b.shape == ShapeType::Cylinder) b.halfExtents = glm::vec3(std::max(s.x, s.z) * 0.5f, s.y * 0.5f, 0.0f);
        else b.halfExtents = s * 0.5f;
        b.position = t.position;
        b.rotation = t.rotation;
        b.mass = d.mass;
        b.friction = d.friction;
        b.restitution = d.restitution;
        b.continuousCollision = d.continuousCollision;
        b.userData = e;
        BodyMotion motion = BodyMotion::Static;
        switch (d.physics) {
            case SpawnPhysics::Dynamic: b.motion = MotionType::Dynamic; b.layer = ObjectLayer::DynamicProp; motion = BodyMotion::Dynamic; break;
            case SpawnPhysics::Kinematic: b.motion = MotionType::Kinematic; b.layer = ObjectLayer::DynamicProp; motion = BodyMotion::Kinematic; break;
            default: b.motion = MotionType::Static; b.layer = ObjectLayer::StaticWorld; break;
        }
        auto& rb = m_registry.Add<RigidBodyComponent>(e);
        rb.body = m_physics->CreateBody(b);
        rb.motion = motion;
        rb.prevPosition = rb.currPosition = t.position;
        rb.prevRotation = rb.currRotation = t.rotation;
    }
    if (!d.surface.empty() && m_environment) {
        const SurfaceId id = m_environment->FindMaterial(d.surface);
        if (id != kNoSurface) m_registry.Add<SurfaceComponent>(e).material = id;
        else Log::Warn("Unknown surface material '{}' on '{}'", d.surface, d.name);
    }
    if (!d.sound.empty()) {
        auto& a = m_registry.Add<AudioSourceComponent>(e);
        a.file = d.sound;
        a.volume = d.soundVolume;
        a.maxDistance = d.soundRange;
    }
    if (!d.script.empty()) AttachScript(e, d.script);
    return e;
}

Entity Engine::SpawnVehicle(const std::string& name, const VehicleDesc& desc, const glm::vec3& color,
                            const std::string& scriptClass) {
    const Entity e = CreateEntity(name);
    auto& t = m_registry.Add<TransformComponent>(e);
    t.position = desc.position;
    t.rotation = glm::normalize(desc.rotation);
    t.scale = desc.halfExtents * 2.0f;

    auto& m = m_registry.Add<MeshComponent>(e);
    m.mesh = m_renderer->Meshes().Find("cube");
    m.albedo = color;
    // Metallic-flake paint under a glossy clearcoat.
    m.metallic = 0.6f;
    m.roughness = 0.38f;
    m.clearcoat = 1.0f;
    m.clearcoatRoughness = 0.03f;

    BodyHandle body = InvalidBody;
    const VehicleHandle vh = m_physics->CreateRaycastVehicle(desc, e, body);
    auto& rb = m_registry.Add<RigidBodyComponent>(e);
    rb.body = body;
    rb.motion = BodyMotion::Dynamic;
    rb.prevPosition = rb.currPosition = t.position;
    rb.prevRotation = rb.currRotation = t.rotation;

    auto& v = m_registry.Add<VehicleComponent>(e);
    v.vehicle = vh;
    v.bodyHalfExtents = desc.halfExtents;

    if (!scriptClass.empty()) m_registry.Add<ScriptComponent>(e).className = scriptClass;
    return e;
}

bool Engine::GetEntityTransform(Entity e, glm::vec3& position, glm::quat& rotation) const {
    if (const auto* c = m_registry.TryGet<CharacterComponent>(e); c && c->character != InvalidCharacter) {
        position = c->currPosition + glm::vec3(0.0f, c->originHeight, 0.0f);
        rotation = HeadingRotation(c->heading);
        return true;
    }
    if (const auto* rb = m_registry.TryGet<RigidBodyComponent>(e); rb && rb->motion != BodyMotion::Static) {
        position = rb->currPosition; // latest simulated pose (not the render interpolation)
        rotation = rb->currRotation;
        return true;
    }
    if (const auto* t = m_registry.TryGet<TransformComponent>(e)) {
        position = t->position;
        rotation = t->rotation;
        return true;
    }
    return false;
}

void Engine::SetEntityTransform(Entity e, const glm::vec3& position, const glm::quat& rotation) {
    const glm::quat r = glm::normalize(rotation);
    if (auto* t = m_registry.TryGet<TransformComponent>(e)) {
        t->position = position;
        t->rotation = r;
    }
    if (auto* c = m_registry.TryGet<CharacterComponent>(e); c && c->character != InvalidCharacter) {
        c->prevPosition = c->currPosition = position - glm::vec3(0.0f, c->originHeight, 0.0f);
        c->heading = c->prevHeading = HeadingOf(r);
        m_physics->SetCharacterPosition(c->character, c->currPosition);
    }
    if (auto* rb = m_registry.TryGet<RigidBodyComponent>(e)) {
        m_physics->SetBodyTransform(rb->body, position, r, true);
        rb->prevPosition = rb->currPosition = position;
        rb->prevRotation = rb->currRotation = r;
    }
}

void Engine::StartScripts() {
    // Scripts may attach more scripts from OnCreate, so never hold a component across that call.
    std::vector<Entity> pending;
    m_registry.Each<ScriptComponent>([&](Entity e, ScriptComponent& s) { if (!s.instantiated) pending.push_back(e); });
    m_scriptsStarted = true;
    for (Entity e : pending)
        if (const auto* s = m_registry.TryGet<ScriptComponent>(e); s && !s->instantiated) AttachScript(e, std::string(s->className));
}

bool Engine::AttachScript(Entity e, const std::string& className) {
    if (!m_registry.Valid(e) || className.empty()) return false;
    if (const auto* old = m_registry.TryGet<ScriptComponent>(e); old && old->instantiated) m_scripts->DestroyInstance(e);
    m_registry.Add<ScriptComponent>(e).className = className;
    if (!m_scriptsStarted || !m_scripts->IsReady()) return false;
    const bool ok = m_scripts->CreateInstance(e, className);
    if (auto* s = m_registry.TryGet<ScriptComponent>(e)) s->instantiated = ok;
    return ok;
}

// ============================================================================ Streaming
void Engine::OnSectorLoaded(const SectorData& data) {
    MAGE_PROFILE_SCOPE(m_profiler, "Streaming.Integrate");
    auto& list = m_sectorEntities[SectorKey(data.coord.x, data.coord.z)];
    const glm::vec3 origin = m_streamer->SectorCenter(data.coord);
    for (const SectorEntityDesc& d : data.entities) {
        SpawnDesc s;
        s.name = d.name;
        s.mesh = d.mesh;
        s.position = origin + d.position;
        s.rotation = glm::quat(glm::radians(d.rotationDeg));
        s.scale = d.scale;
        s.albedo = d.color;
        s.emissive = d.emissive;
        s.metallic = d.metallic;
        s.roughness = d.roughness;
        s.clearcoat = d.clearcoat;
        s.transmission = d.transmission;
        s.ior = d.ior;
        s.model = d.model;
        s.texture = d.texture;
        s.script = d.script;
        s.animation = d.animation;
        s.animationFiles = d.animationFiles;
        s.mass = d.mass;
        s.surface = d.surface;
        s.sound = d.sound;
        s.soundVolume = d.soundVolume;
        s.soundRange = d.soundRange;
        s.physics = d.physics == SectorPhysics::Dynamic ? SpawnPhysics::Dynamic
                  : d.physics == SectorPhysics::Character ? SpawnPhysics::Character
                  : d.physics == SectorPhysics::Static  ? SpawnPhysics::Static
                                                        : SpawnPhysics::None;
        const Entity e = SpawnPrimitive(s);
        if (e == NullEntity) continue;
        m_registry.Add<SectorComponent>(e, SectorComponent{data.coord.x, data.coord.z});
        list.push_back(e);
    }
    // Sector environment: water, vegetation, fog, sounds, zones, particles (positions relative to the centre).
    if (!data.environment.empty() && m_environment) {
        EnvironmentConfig local;
        std::string error;
        if (!ParseEnvironmentConfig(data.environment, local, &error)) {
            Log::Error("Sector ({},{}) environment: {}", data.coord.x, data.coord.z, error);
            return;
        }
        const std::string prefix = std::format("sector:{}:{}/", data.coord.x, data.coord.z);
        const glm::vec2 o2(origin.x, origin.z);
        EnvironmentConfig& cfg = m_environment->Config();
        for (WaterBodyDesc w : local.water) { w.name = prefix + w.name; w.min += o2; w.max += o2; w.surfaceHeight += origin.y; w.bottomHeight += origin.y; cfg.water.push_back(w); }
        for (VegetationArea a : local.vegetationAreas) { a.layer = a.layer; a.min += o2; a.max += o2; cfg.vegetationAreas.push_back(a); }
        for (FogVolume f : local.fogVolumes) { f.name = prefix + f.name; f.min += origin; f.max += origin; cfg.fogVolumes.push_back(f); }
        for (WeatherVolume w : local.weatherVolumes) { w.name = prefix + w.name; w.min += origin; w.max += origin; cfg.weatherVolumes.push_back(w); }
        for (AudioEmitterConfig a : local.sounds) { a.name = prefix + a.name; a.position += origin; cfg.sounds.push_back(a); }
        for (AcousticZoneConfig z : local.acousticZones) { z.name = prefix + z.name; z.min += origin; z.max += origin; cfg.acousticZones.push_back(z); }
        for (ParticleEmitterDesc p : local.particles) { p.name = prefix + p.name; p.position += origin; cfg.particles.push_back(p); }
        for (const SurfaceMaterial& m : local.materials) cfg.materials.push_back(m);
        if (!local.vegetationAreas.empty()) m_sectorVegetation[SectorKey(data.coord.x, data.coord.z)] = local.vegetationAreas.size();
        if (!local.water.empty() || !local.vegetationAreas.empty() || !local.materials.empty()) m_environment->ConfigChanged();
        m_envAudio->ConfigChanged();
    }
}

void Engine::OnSectorUnloaded(const SectorCoord& coord) {
    auto it = m_sectorEntities.find(SectorKey(coord.x, coord.z));
    if (it == m_sectorEntities.end()) return;
    for (Entity e : it->second) DestroyEntity(e);
    m_sectorEntities.erase(it);
    if (m_environment) {
        const std::string prefix = std::format("sector:{}:{}/", coord.x, coord.z);
        auto own = [&](const std::string& name) { return name.rfind(prefix, 0) == 0; };
        EnvironmentConfig& cfg = m_environment->Config();
        const size_t before = cfg.water.size() + cfg.fogVolumes.size() + cfg.weatherVolumes.size() + cfg.sounds.size() + cfg.acousticZones.size() + cfg.particles.size();
        std::erase_if(cfg.water, [&](const WaterBodyDesc& w) { return own(w.name); });
        std::erase_if(cfg.fogVolumes, [&](const FogVolume& f) { return own(f.name); });
        std::erase_if(cfg.weatherVolumes, [&](const WeatherVolume& w) { return own(w.name); });
        std::erase_if(cfg.sounds, [&](const AudioEmitterConfig& a) { return own(a.name); });
        std::erase_if(cfg.acousticZones, [&](const AcousticZoneConfig& z) { return own(z.name); });
        std::erase_if(cfg.particles, [&](const ParticleEmitterDesc& p) { return own(p.name); });
        const glm::vec3 c = m_streamer->SectorCenter(coord);
        const float h = m_streamer->Config().sectorSize * 0.5f;
        const glm::vec2 mn(c.x - h - 0.01f, c.z - h - 0.01f), mx(c.x + h + 0.01f, c.z + h + 0.01f);
        const bool vegetation = m_sectorVegetation.erase(SectorKey(coord.x, coord.z)) > 0;
        const size_t after = cfg.water.size() + cfg.fogVolumes.size() + cfg.weatherVolumes.size() + cfg.sounds.size() + cfg.acousticZones.size() + cfg.particles.size();
        if (vegetation) m_environment->RemoveVegetationAreasIn(mn, mx);
        else if (after != before) m_environment->ConfigChanged();
        if (after != before) m_envAudio->ConfigChanged();
    }
}

} // namespace mage
