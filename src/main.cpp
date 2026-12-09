// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// =============================================================================
//  MAGE v1 Runtime - vertical slice boot scene
//
//  Checkerboard ground + ramps + props, a 4-wheel Jolt raycast vehicle driven from
//  C# (GameScripts.TestVehicleScript), streamed city sectors around the player, and
//  live ImGui sliders for suspension stiffness / damping / engine torque.
//
//  Command line:
//    --no-vsync           uncapped frame rate (also removes the --max-fps cap)
//    --max-fps <n>        frame cap, default 240 (0 = unlimited)
//    --no-scripts         skip .NET (native C++ controller drives the car)
//    --no-streaming       disable the sector streamer
//    --raster             skip the Vulkan path tracer (raster only; F3 toggles at runtime)
//    --vulkan             display through a Vulkan swapchain (raster path, no path tracing); falls back to OpenGL
//    --gl                 display through OpenGL (default)
//    --pedestrians <n>    wandering people;  --show-nav draws the navigation mesh (F4)
//    --on-foot            start beside the car;  --autowalk plays a short on-foot demo
//    --load-model <file>  spawn an imported model next to the car
//    --animation <clip>   clip it plays;  --load-animations <file> adds clips from another file
//    --model-count <n>    spawn it n times (performance tests)
//    --font <file>        draw a line of text with a font file
//    --background         do not take window focus; ignore the real keyboard (automated runs)
//    --sun-elevation <d>  time of day as sun elevation in degrees (-18 night .. 90 noon)
//    --autodrive          demo autopilot: injects W/D key presses (exercises C++ -> C# -> Jolt)
//    --quit-after <s>     exit after <s> seconds (smoke tests / CI)
//    --screenshot <file>  save a .bmp of the last frame before quitting
//    --resolution <WxH>   window size, e.g. 2560x1440
//    --environment <file> environment configuration (time, weather, materials, water, vegetation, ...)
//    --time <hours>       time of day;  --time-scale <x> game seconds per real second
//    --weather <name>     clear partly_cloudy overcast rain heavy_rain thunderstorm snow fog
//    --quality <q>        environment quality: low medium high ultra
//    --open-env-panel     start with the Environment panel (F11) open
//    --overlay-grass      path tracing: draw grass as a raster overlay instead of traced instances
//    --benchmark <s>      frame-time benchmark (3 s warm-up, then <s> s): avg FPS, percentiles, 1 % lows;  --bench-csv <file>, --bench-label <text>
//    --flythrough         the camera orbits fast around the player (stress / benchmark view)
//    --camera x y z tx ty tz  fixed camera position and look-at point (screenshots)
//    --no-environment     disable weather, time of day, water, vegetation and environment audio
//    --city               Project Metropolis (assets/city/metropolis.json): main menu, Explore, Cinematic Showcase, Benchmark, City Editor (F6)
//    --city-mode <m>      menu | explore | showcase | benchmark;  --city-file <f>, --city-vehicles <n>, --city-peds <n>, --city-hour <h>, --city-rain <0..1>, --city-seed <n>
//    --env-demo           the environment demonstration world (assets/demo/environment); --autoplay runs its timeline
//    --stream-test        soak test: teleports between distant places (sector unload / reload), changes the
//                         weather every few seconds and runs the clock fast; logs memory and counts
// =============================================================================
#include "core/Engine.h"
#include "environment/Environment.h"
#include "navigation/NavWorld.h"
#include "core/Log.h"
#include "physics/PhysicsWorld.h"
#include "raytracing/PathTracer.h"
#include "renderer/Renderer.h"
#include "scene/Testbed.h"
#include "scene/GameplayGround.h"
#include "scene/EnvironmentDemo.h"
#include "scene/CityDemo.h"
#include "tools/EnvironmentPanel.h"
#include "scene/Benchmark.h"
#include "scene/SoakTest.h"
#include "audio/AudioEngine.h"
#include "environment/EnvironmentAudio.h"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <fstream>
#include <windows.h>
#include <psapi.h>
#endif
#include "streaming/SectorStreamer.h"

#include <vector>
#include <algorithm>
#include <filesystem>
#include <format>
#include <GLFW/glfw3.h>
#include <imgui.h>

#include <cmath>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    mage::EngineConfig config;
    config.title = "MAGE v1 Runtime - Vehicle Testbed";
    config.vulkanDisplay = true; // the runtime presents through Vulkan (falls back to OpenGL by itself); --gl forces OpenGL
    double quitAfterSeconds = 0.0;
    float sunElevation = -1000.0f; // --sun-elevation <deg>: time of day for tests / screenshots
    int pedestrians = 0;                     // --pedestrians <n>
    bool showNav = false;                    // --show-nav
    bool autodrive = false, onFoot = false, autowalk = false;
    std::string animation;                   // --animation <clip>
    std::vector<std::string> animationFiles; // --load-animations <file>
    int modelCount = 1;                      // --model-count <n>
    std::string loadModel, fontPath; // --load-model <file>, --font <file>: preview imported assets
    std::string screenshotPath;
    double timeOfDay = -1.0;
    float timeScaleArg = -1.0f;
    std::string weather, quality;
    bool envDemo = false, autoplay = false, streamTest = false;
    std::string soakCsv;
    bool soakNoToggle = false, openEnvPanel = false, overlayGrass = false, flythrough = false;
    double benchSeconds = 0.0;               // --benchmark <s>: record frame times for <s> after a 3 s warm-up, print the summary
    std::string benchCsv, benchLabel = "run";
    bool fixedCamera = false;                // --camera x y z tx ty tz
    glm::vec3 fixedCameraPos{0.0f}, fixedCameraTarget{0.0f};
    bool gameplayGround = false;
    bool gameplayCheck = false;
    bool cityMode = false;                   // --city
    bool cityGameplayCheck = false, cityEditTest = false, cityOpenEditor = false, cityInCar = false;
    bool cityLineup = false, citySoak = false;
    std::string citySoakCsv, cityRecordDirectory;
    double citySoakRebuild = 600.0;
    bool cityClean = false, cityNoPost = false;
    bool cityNoLod = false;
    std::string recordDirectory;             // --record-frames <dir>: hidden video capture (BMP frames + ffmpeg concat list)
    double recordNext = 1.0, recordLast = 0.0;
    int recordFrame = 0;
    float cityStart = 0.0f, cityPlayerX = 0.0f, cityPlayerZ = 0.0f;
    bool cityHasPlayer = false;
    std::string cityModeArg = "menu", cityFile, cityShowcase;
    int cityVehicles = -1, cityPeds = -1;
    double cityHour = -1.0;
    float cityRain = -1.0f;
    long long citySeed = -1;
    int initShutdownCycles = 0;              // --init-shutdown <n>: create, run 30 frames and destroy the engine n times
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--quit-after" && i + 1 < argc) quitAfterSeconds = std::atof(argv[++i]);
        else if (arg == "--screenshot" && i + 1 < argc) screenshotPath = argv[++i];
        else if (arg == "--autodrive") autodrive = true;
        else if (arg == "--no-vsync") { config.vsync = false; config.maxFps = 0; }
        else if (arg == "--max-fps" && i + 1 < argc) config.maxFps = std::atoi(argv[++i]);
        else if (arg == "--no-scripts") config.enableScripting = false;
        else if (arg == "--no-streaming") config.enableStreaming = false;
        else if (arg == "--pedestrians" && i + 1 < argc) pedestrians = std::clamp(std::atoi(argv[++i]), 0, 400);
        else if (arg == "--show-nav") showNav = true;
        else if (arg == "--on-foot") onFoot = true;
        else if (arg == "--autowalk") onFoot = autowalk = true;
        else if (arg == "--load-model" && i + 1 < argc) loadModel = argv[++i];
        else if (arg == "--animation" && i + 1 < argc) animation = argv[++i];
        else if (arg == "--load-animations" && i + 1 < argc) animationFiles.emplace_back(argv[++i]);
        else if (arg == "--model-count" && i + 1 < argc) modelCount = std::clamp(std::atoi(argv[++i]), 1, 10000);
        else if (arg == "--font" && i + 1 < argc) fontPath = argv[++i];
        else if (arg == "--raster") config.enablePathTracing = false;
        else if (arg == "--vulkan") config.vulkanDisplay = true;
        else if (arg == "--gl") config.vulkanDisplay = false;
        else if (arg == "--background") config.background = true;
        else if (arg == "--sun-elevation" && i + 1 < argc) sunElevation = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--resolution" && i + 1 < argc) { const std::string r = argv[++i]; const auto x = r.find('x'); if (x != std::string::npos) { config.width = std::atoi(r.substr(0, x).c_str()); config.height = std::atoi(r.substr(x + 1).c_str()); } }
        else if (arg == "--environment" && i + 1 < argc) config.environmentFile = argv[++i];
        else if (arg == "--time" && i + 1 < argc) timeOfDay = std::atof(argv[++i]);
        else if (arg == "--time-scale" && i + 1 < argc) timeScaleArg = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--weather" && i + 1 < argc) weather = argv[++i];
        else if (arg == "--quality" && i + 1 < argc) quality = argv[++i];
        else if (arg == "--no-environment") config.enableEnvironment = false;
        else if (arg == "--env-demo") envDemo = true;
        else if (arg == "--autoplay") autoplay = true;
        else if (arg == "--stream-test") streamTest = true;
        else if (arg == "--init-shutdown" && i + 1 < argc) initShutdownCycles = std::atoi(argv[++i]);
        else if (arg == "--camera" && i + 6 < argc) {
            fixedCamera = true;
            fixedCameraPos = {std::atof(argv[i + 1]), std::atof(argv[i + 2]), std::atof(argv[i + 3])};
            fixedCameraTarget = {std::atof(argv[i + 4]), std::atof(argv[i + 5]), std::atof(argv[i + 6])};
            i += 6;
        }
        else if (arg == "--open-env-panel") openEnvPanel = true;
        else if (arg == "--overlay-grass") { overlayGrass = true; config.vulkanDisplay = false; } // the grass overlay is OpenGL only
        else if (arg == "--benchmark" && i + 1 < argc) { benchSeconds = std::atof(argv[++i]); quitAfterSeconds = benchSeconds + 3.0; }
        else if (arg == "--bench-csv" && i + 1 < argc) benchCsv = argv[++i];
        else if (arg == "--bench-label" && i + 1 < argc) benchLabel = argv[++i];
        else if (arg == "--flythrough") flythrough = true;
        else if (arg == "--gameplay-check") { gameplayGround = true; gameplayCheck = true; }
        else if (arg == "--gameplay-ground") gameplayGround = true;
        else if (arg == "--city") cityMode = true;
        else if (arg == "--city-mode" && i + 1 < argc) { cityMode = true; cityModeArg = argv[++i]; }
        else if (arg == "--city-showcase" && i + 1 < argc) cityShowcase = argv[++i];
        else if (arg == "--city-file" && i + 1 < argc) cityFile = argv[++i];
        else if (arg == "--city-gameplay-frames" && i + 1 < argc) cityRecordDirectory = argv[++i];
        else if (arg == "--city-gameplay-check") { cityMode = true; cityModeArg = "explore"; cityGameplayCheck = true; }
        else if (arg == "--city-edit-test") cityEditTest = true;
        else if (arg == "--city-editor") cityOpenEditor = true;
        else if (arg == "--city-in-car") cityInCar = true;
        else if (arg == "--city-lineup") cityLineup = true;
        else if (arg == "--city-soak") { citySoak = true; if (quitAfterSeconds <= 0.0) quitAfterSeconds = 3600.0; }
        else if (arg == "--city-soak-csv" && i + 1 < argc) citySoakCsv = argv[++i];
        else if (arg == "--city-clean") cityClean = true;
        else if (arg == "--city-no-post") cityNoPost = true;
        else if (arg == "--city-no-lod") cityNoLod = true;
        else if (arg == "--record-frames" && i + 1 < argc) recordDirectory = argv[++i];
        else if (arg == "--city-soak-rebuild" && i + 1 < argc) citySoakRebuild = std::atof(argv[++i]);
        else if (arg == "--city-player" && i + 2 < argc) { cityHasPlayer = true; cityPlayerX = static_cast<float>(std::atof(argv[i + 1])); cityPlayerZ = static_cast<float>(std::atof(argv[i + 2])); i += 2; }
        else if (arg == "--city-start" && i + 1 < argc) cityStart = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--city-vehicles" && i + 1 < argc) cityVehicles = std::clamp(std::atoi(argv[++i]), 0, 600);
        else if (arg == "--city-peds" && i + 1 < argc) cityPeds = std::clamp(std::atoi(argv[++i]), 0, 1200);
        else if (arg == "--city-hour" && i + 1 < argc) cityHour = std::atof(argv[++i]);
        else if (arg == "--city-rain" && i + 1 < argc) cityRain = static_cast<float>(std::atof(argv[++i]));
        else if (arg == "--city-seed" && i + 1 < argc) citySeed = std::atoll(argv[++i]);
        else if (arg == "--soak-no-toggle") soakNoToggle = true;
        else if (arg == "--soak-csv" && i + 1 < argc) soakCsv = argv[++i];
    }

    if (envDemo) {
        config.title = "MAGE - Environment demonstration";
        config.sectorDirectory = "demo/environment/sectors";
        if (config.environmentFile.empty()) config.environmentFile = "demo/environment/environment.json";
        config.proceduralSectors = false;
        onFoot = true;
    }
    if (cityMode) {
        config.title = "MAGE - Project Metropolis";
        config.enableStreaming = false;      // the city replaces the sector world
        config.proceduralSectors = false;
    }
    if (initShutdownCycles > 0) {
        // Repeated engine lifecycle: every cycle builds the whole engine (window, GL, Vulkan path tracer,
        // audio, streaming, scripting), renders a few frames and tears it down. Memory must not ratchet up.
        const mage::MemorySnapshot first = mage::TakeMemorySnapshot();
        for (int cycle = 1; cycle <= initShutdownCycles; ++cycle) {
            {
                mage::Engine e;
                if (!e.Init(config)) {
                    mage::Log::Error("init/shutdown cycle {}: Init failed", cycle);
                    return 1;
                }
                int frames = 0;
                e.OnUpdate = [&](float) { if (++frames >= 30) e.RequestQuit(); };
                e.Run();
                e.Shutdown();
            }
            const mage::MemorySnapshot m = mage::TakeMemorySnapshot();
            mage::Log::Info("[InitShutdown] cycle {}/{}: private {:.1f} MB, heap live {:.1f} MB in {} blocks", cycle, initShutdownCycles,
                            m.privateBytes / 1048576.0, m.heapAllocated / 1048576.0, m.heapBlocks);
        }
        const mage::MemorySnapshot last = mage::TakeMemorySnapshot();
        mage::Log::Info("[InitShutdown] {} cycles: private {:+.1f} MB, heap live {:+.1f} MB, blocks {:+d} vs. before the first cycle", initShutdownCycles,
                        (static_cast<double>(last.privateBytes) - first.privateBytes) / 1048576.0,
                        (static_cast<double>(last.heapAllocated) - first.heapAllocated) / 1048576.0,
                        static_cast<int>(last.heapBlocks) - static_cast<int>(first.heapBlocks));
        return 0;
    }
    if (gameplayGround) {
        if (cityMode || envDemo) {
            mage::Log::Error("--gameplay-ground is a separate scene from --city and --environment-demo");
            return 1;
        }
        config.enableStreaming = false;
    }
    if (!cityRecordDirectory.empty()) {
        std::error_code error;
        if (!cityGameplayCheck || !std::filesystem::create_directory(cityRecordDirectory, error)) {
            mage::Log::Error("Gameplay frame capture needs --city-gameplay-check and a fresh directory: {}", cityRecordDirectory);
            return 1;
        }
    }
    mage::Engine engine;
    if (!engine.Init(config)) {
        mage::Log::Error("Engine failed to initialize");
        return 1;
    }


    engine.GetRenderer().pathTracedGrass = !overlayGrass;
    mage::Testbed testbed;
    testbed.startOnFoot = onFoot;
    testbed.pedestrians = pedestrians;
    engine.drawNavMesh = showNav;
    testbed.environmentDemo = envDemo;
    mage::CityDemo city;
    if (cityMode) {
        mage::CityDemo::Options co;
        if (!cityFile.empty()) co.cityFile = cityFile;
        if (!cityShowcase.empty()) co.showcaseFile = cityShowcase;
        co.mode = cityModeArg == "explore" ? mage::CityDemo::Mode::Explore : cityModeArg == "showcase" ? mage::CityDemo::Mode::Showcase
                  : cityModeArg == "benchmark" ? mage::CityDemo::Mode::Benchmark : mage::CityDemo::Mode::Menu;
        if (cityVehicles >= 0) co.vehicles = cityVehicles;
        if (cityPeds >= 0) co.pedestrians = cityPeds;
        if (cityHour >= 0.0) co.startHour = cityHour;
        else if (timeOfDay >= 0.0) co.startHour = timeOfDay;
        if (cityRain >= 0.0f) co.rain = cityRain;
        co.editSelfTest = cityEditTest;
        co.gameplayCheck = cityGameplayCheck;
        if (cityGameplayCheck) co.gameplayCapture = screenshotPath;
        co.openEditor = cityOpenEditor;
        co.startInCar = cityInCar;
        co.vehicleLineup = cityLineup;
        co.soak = citySoak;
        co.soakCsv = citySoakCsv;
        co.soakRebuildSeconds = citySoakRebuild;
        co.hideStats = cityClean;
        co.postEffects = !cityNoPost;
        co.detailLod = !cityNoLod;
        if (citySoak) { co.mode = mage::CityDemo::Mode::Showcase; autodrive = false; }   // CityDemo::SoakGameplay drives
        co.hasPlayerStart = cityHasPlayer;
        co.playerStartX = cityPlayerX;
        co.playerStartZ = cityPlayerZ;
        co.showcaseStart = cityStart;
        if (citySeed >= 0) co.seed = static_cast<uint64_t>(citySeed);
        if (!city.Prepare(engine, testbed, co)) return 1;
        if (co.mode == mage::CityDemo::Mode::Benchmark && benchSeconds <= 0.0) { benchSeconds = 30.0; quitAfterSeconds = benchSeconds + 3.0; }
    }
    mage::GameplayGround ground;
    if (gameplayCheck) ground.EnableCheck(config.enableScripting);
    if (gameplayGround) ground.Build(engine);
    else testbed.Build(engine);
    if (cityMode && !city.Start(engine, testbed)) return 1;
    mage::EnvironmentDemo demo;
    mage::SoakTest soak;
    soak.csvPath = soakCsv;
    soak.toggleRenderer = !soakNoToggle;
    demo.autoplay = autoplay;
    if (autoplay && !screenshotPath.empty()) demo.screenshotPrefix = screenshotPath.substr(0, screenshotPath.rfind('.'));
    if (envDemo) demo.Start(engine, testbed);
    if (engine.EnvironmentEnabled()) {
        mage::EnvironmentSystem& env = engine.GetEnvironment();
        if (timeOfDay >= 0.0) env.SetTimeOfDay(timeOfDay);
        if (timeScaleArg >= 0.0f) env.SetTimeScale(timeScaleArg);
        if (!weather.empty()) env.SetWeather(mage::WeatherFromName(weather), 0.0f);
        if (!quality.empty()) env.SetQuality(quality == "low" ? mage::EnvironmentQuality::Low : quality == "medium" ? mage::EnvironmentQuality::Medium
                                             : quality == "ultra" ? mage::EnvironmentQuality::Ultra : mage::EnvironmentQuality::High);
    }
    if (!loadModel.empty()) {
        mage::SpawnDesc d;
        d.name = "ImportedModel";
        d.model = loadModel;
        d.position = glm::vec3(2.6f, 0.0f, -15.0f);
        d.animation = animation;
        d.animationFiles = animationFiles;
        d.physics = modelCount == 1 ? mage::SpawnPhysics::Static : mage::SpawnPhysics::None;
        for (int i = 0; i < modelCount; ++i) { // more than one: a grid in front of the car
            if (modelCount > 1) d.position = glm::vec3(static_cast<float>(i % 10) * 1.5f - 6.75f, 0.0f, -14.0f + static_cast<float>(i / 10) * 1.5f);
            if (engine.SpawnPrimitive(d) == mage::NullEntity) {
                mage::Log::Error("--load-model failed");
                break;
            }
        }
    }
    const int previewFont = fontPath.empty() ? 0 : engine.LoadFont(fontPath, 40.0f);
    if (sunElevation > -90.0f) {
        auto& sun = engine.GetRenderer().lighting.sunDirection;
        const float azimuth = std::atan2(sun.x, sun.z), e = sunElevation * 3.14159265f / 180.0f;
        sun = glm::vec3(std::cos(e) * std::sin(azimuth), std::sin(e), std::cos(e) * std::cos(azimuth));
    }

    bool showTuning = !cityMode && !gameplayGround;
    bool showEnvironment = openEnvPanel;   // F11
    // Interactive play keeps the path tracer at a playable frame time by lowering its resolution; benchmarks, captures and timed runs
    // stay at the resolution they ask for (MAGE_PT_DYNAMIC=0/1 overrides).
    if (mage::PathTracer* pt = engine.GetRenderer().GetPathTracer(); pt && !config.background && benchSeconds <= 0.0 && quitAfterSeconds <= 0.0 &&
                                                                  screenshotPath.empty() && !std::getenv("MAGE_PT_DYNAMIC"))
        pt->settings.dynamicResolution = true;
    bool showPathTracer = true;
    double elapsed = 0.0;
    mage::Benchmark bench;
    size_t benchStartPrivate = 0;
    double benchLastTracedFps = 0.0;
    bool quitting = false;
    float maxSpeedKmh = 0.0f;
    unsigned captureFrame = 0;
    double nextCapture = 0.0;

    engine.OnRender = [&] { if (cityMode) city.SubmitLights(engine, testbed); };
    engine.OnFixedUpdate = [&](float dt) {
        if (gameplayGround) ground.FixedUpdate(engine, dt);
        else if (cityMode) city.FixedGameplay(engine, dt);
        else testbed.FixedUpdate(engine, dt);
    };
    engine.OnUpdate = [&](float dt) {
        elapsed += dt;
        if (!cityRecordDirectory.empty() && elapsed >= nextCapture && captureFrame < 240) {
            nextCapture += 1.0 / 12.0;
            engine.RequestScreenshot(std::filesystem::path(cityRecordDirectory) / std::format("frame_{:04}.bmp", captureFrame++));
        }
        if (previewFont) engine.DrawLabel("MAGE font import \xC3\x9C \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD1\x96\xD1\x82", {430.0f, 20.0f}, 40.0f, {1, 1, 1, 1}, previewFont);
        mage::Input& input = engine.GetInput();

        if (autodrive) {
            // Accelerate, then sweep the steering: a figure of eight around the spawn plaza.
            const double t = elapsed;
            input.InjectKey(GLFW_KEY_W, t > 0.5);
            input.InjectKey(GLFW_KEY_D, t > 4.0 && std::fmod(t, 8.0) < 3.0);
            input.InjectKey(GLFW_KEY_A, t > 4.0 && std::fmod(t, 8.0) >= 5.0);
        }
        if (autowalk) {
            // Walk around, jump, then get into the car, drive, and get out again.
            const double t = elapsed;
            input.InjectKey(GLFW_KEY_W, (t > 0.5 && t < 3.0) || (t > 8.0 && t < 10.0));
            input.InjectKey(GLFW_KEY_S, (t > 3.5 && t < 6.9) || (t > 10.0 && t < 12.5));
            input.InjectKey(GLFW_KEY_LEFT_SHIFT, t > 2.0 && t < 3.0);
            input.InjectKey(GLFW_KEY_SPACE, (t > 1.2 && t < 1.3) || (t > 12.5 && t < 14.0));
            input.InjectKey(GLFW_KEY_F, (t > 7.0 && t < 7.1) || (t > 14.0 && t < 14.1));
            if (const auto* c = engine.GetRegistry().TryGet<mage::CharacterComponent>(testbed.Player()); c && std::floor(t * 4.0) != std::floor((t - dt) * 4.0))
                mage::Log::Info("Player t={:.2f} pos ({:.2f}, {:.2f}, {:.2f}) {:.2f} m/s {} target {}", t, c->currPosition.x, c->currPosition.y, c->currPosition.z,
                                glm::length(c->velocity), c->character == mage::InvalidCharacter ? "in car" : c->grounded ? "grounded" : "air", engine.GetCameraTarget());
        }
        if (const auto* v = engine.GetRegistry().TryGet<mage::VehicleComponent>(testbed.Vehicle()))
            maxSpeedKmh = std::max(maxSpeedKmh, engine.GetPhysics().GetVehicleTelemetry(v->vehicle).speedKmh);

        if (benchSeconds > 0.0 && elapsed > 3.0) {
            if (bench.Frames() == 0) benchStartPrivate = mage::TakeMemorySnapshot().privateBytes;
            const auto* pt = engine.GetRenderer().GetPathTracer();
            const bool traced = pt && engine.GetRenderer().Stats().pathTraced;
            bench.Add(engine.GetFrameStats().frameMs, traced ? pt->Stats().gpuMs : 0.0); if (traced && pt->Stats().tracedFps > 0.0) benchLastTracedFps = pt->Stats().tracedFps;
        }
        if (!recordDirectory.empty() && elapsed >= recordNext && !quitting) {
            // 20 frames per second of wall clock; the list keeps the real spacing so that motion plays at the right speed
            const std::filesystem::path dir(recordDirectory);
            if (recordFrame == 0) std::filesystem::create_directories(dir);
            const std::string name = std::format("frame_{:05}.bmp", recordFrame);
            if (std::ofstream list(dir / "frames.txt", recordFrame == 0 ? std::ios::trunc : std::ios::app); list) {
                if (recordFrame > 0) list << "duration " << (elapsed - recordLast) << "\n";
                list << "file '" << name << "'\n";
            }
            engine.RequestScreenshot(dir / name);
            recordLast = elapsed;
            recordNext = std::max(recordNext + 0.05, elapsed + 0.01);
            ++recordFrame;
        }
        if (streamTest) soak.Update(engine, elapsed);
        if (envDemo) {
            demo.Update(engine, testbed, dt);
            if (demo.Finished() && quitAfterSeconds <= 0.0) quitAfterSeconds = elapsed; // autoplay done: summary and quit
        }
        if (quitAfterSeconds > 0.0 && elapsed >= quitAfterSeconds && !quitting) {
            quitting = true;
            if (!screenshotPath.empty()) engine.RequestScreenshot(screenshotPath);
        } else if (quitting) {
            const auto& fs = engine.GetFrameStats();
            const auto& ss = engine.GetStreamer().Stats();
            const auto ps = engine.GetPhysics().GetStats();
            if (benchSeconds > 0.0 && bench.Frames() > 0) {
                const auto& as = engine.GetAudio().Stats();
                bench.extra.privateStartMB = benchStartPrivate >> 20;
                bench.extra.privateMB = mage::TakeMemorySnapshot().privateBytes >> 20;
                bench.extra.lateAudioCallbacks = as.lateCallbacks;
                bench.extra.tracedFps = benchLastTracedFps; // last value seen while path traced (the renderer may have been toggled before quit)
                const mage::BenchmarkSummary sum = bench.Summarize();
                mage::Log::Info("{}", mage::Benchmark::Format(sum, benchLabel));
                if (!benchCsv.empty()) bench.WriteCsv(benchCsv, benchLabel, sum);
            }
            if (cityMode) mage::Log::Info("{}", city.SummaryLine());
            mage::Log::Info("--quit-after: {} frames, {:.1f} s simulated, {:.0f} FPS, {} entities, {} bodies, {} sectors loaded",
                            fs.frameIndex, fs.simulationTime, fs.fps, engine.GetRegistry().AliveCount(), ps.numBodies, ss.loaded);
            if (const auto* v = engine.GetRegistry().TryGet<mage::VehicleComponent>(testbed.Vehicle())) {
                const auto tel = engine.GetPhysics().GetVehicleTelemetry(v->vehicle);
                const auto* t = engine.GetRegistry().TryGet<mage::TransformComponent>(testbed.Vehicle());
                mage::Log::Info("Vehicle: pos ({:.1f}, {:.2f}, {:.1f}), {:.1f} km/h (max {:.1f}), gear {}, {:.0f} rpm, wheels down {}/4, input thr {:+.2f} steer {:+.2f}",
                                t->position.x, t->position.y, t->position.z, tel.speedKmh, maxSpeedKmh, tel.gear, tel.engineRPM,
                                tel.wheelsInContact, v->throttle, v->steering);
            }
            if (const auto* pt = engine.GetRenderer().GetPathTracer(); pt && engine.GetRenderer().Stats().pathTraced) {
                const mage::PathTracerStats& p = pt->Stats();
                mage::Log::Info("Path tracer: {}x{} (scale {:.1f}), {} instances, {:.0f} traced FPS ({} frames), GPU {:.2f} ms, latency {:.1f} ms, "
                                "upload {:.2f} ms, static frames {}, restarts camera {} / scene {}",
                                p.width, p.height, p.renderScale, p.instances, p.tracedFps, p.framesCompleted, p.gpuMs, p.latencyMs, p.uploadMs,
                                p.staticFrames, p.cameraChanges, p.sceneChanges);
            }
            if (engine.EnvironmentEnabled()) {
                const mage::EnvironmentStats es = engine.GetEnvironment().Stats();
                const mage::AudioStats as = engine.GetAudio().Stats();
                const mage::EnvironmentRenderStats& rs = engine.GetRenderer().EnvironmentStats();
                mage::Log::Info("Environment: {} chunks ({} active), update {:.3f} ms, {} vegetation instances (drawn grass {} bushes {} trees {}), "
                                "{} particle slots ({} precipitation), path traced extras: {} trees {} water",
                                es.chunks, es.activeChunks, es.updateMs, es.vegetationInstances, rs.grassInstances, rs.bushInstances, rs.treeInstances,
                                rs.particles, rs.precipitation, rs.ptTrees, rs.ptWater);
                mage::Log::Info("Audio: {} Hz x {}, {} emitters ({} real, {} virtual), {} virtualizations, mix {:.3f} ms avg / {:.3f} ms peak per {:.1f} ms "
                                "callback, {} of {} callbacks late",
                                as.sampleRate, as.channels, as.emitters, as.realVoices, as.virtualVoices, as.virtualizations, as.mixMs, as.mixPeakMs,
                                as.periodMs, as.lateCallbacks, as.callbacks);
            }
            const mage::NavStats nav = engine.GetNavigation().Stats();
            int status[5] = {}, down = 0;
            engine.GetRegistry().Each<mage::NavAgentComponent, mage::CharacterComponent>([&](mage::Entity e, mage::NavAgentComponent&, mage::CharacterComponent& c) {
                if (const int st = engine.NavigationStatus(e); st >= 0 && st < 5) ++status[st];
                down += c.knockedDown > 0.0f;
            });
            mage::Log::Info("Navigation: {} tiles, {} pending, {} builds (last {:.1f} ms), {} agents: {} idle, {} moving, {} arrived, {} blocked, {} waiting, {} knocked down",
                            nav.tiles, nav.pending, nav.builds, nav.lastBuildMs, nav.agents, status[0], status[1], status[2], status[3], status[4], down);
            for (const auto& sample : engine.GetProfiler().Samples())
                mage::Log::Trace("  profile {:<22} avg {:7.3f} ms  peak {:7.3f} ms", sample.name, sample.avgMs, sample.maxMs);
            engine.RequestQuit();
        }

        if (!config.background && input.IsKeyPressedRaw(GLFW_KEY_ESCAPE)) {
            if (cityMode && city.GetMode() != mage::CityDemo::Mode::Menu) city.SetMode(engine, testbed, mage::CityDemo::Mode::Menu);
            else engine.RequestQuit();
        }
        if (input.IsKeyPressed(GLFW_KEY_TAB)) showTuning = !showTuning;
        if (input.IsKeyPressedRaw(GLFW_KEY_F11)) showEnvironment = !showEnvironment;
        if (gameplayGround) ground.Update(engine, dt, !ImGui::GetIO().WantCaptureMouse);
        else if (!cityMode) testbed.Update(engine, dt, !ImGui::GetIO().WantCaptureMouse);
        if (cityMode) {
            city.Update(engine, testbed, dt);
            if (city.WantsQuit()) engine.RequestQuit();
        }
        if (flythrough) { // fast orbit around the player: the camera turns 1.1 rad/s, bobs and changes distance
            glm::vec3 centre(0.0f);
            glm::quat q;
            engine.GetEntityTransform(engine.GetCameraTarget(), centre, q);
            const float a = static_cast<float>(elapsed) * 1.1f;
            const float r = 14.0f + 8.0f * std::sin(static_cast<float>(elapsed) * 0.4f);
            engine.GetCamera().position = centre + glm::vec3(std::cos(a) * r, 2.2f + 1.6f * std::sin(static_cast<float>(elapsed) * 0.9f), std::sin(a) * r);
            engine.GetCamera().target = centre + glm::vec3(0.0f, 1.2f, 0.0f);
        }
        if (fixedCamera) { // --camera: a fixed viewpoint for screenshots and inspection
            engine.GetCamera().position = fixedCameraPos;
            engine.GetCamera().target = fixedCameraTarget;
        }
    };
    engine.OnImGui = [&] {
        if (gameplayGround) ground.Draw(engine);
        else if (!cityMode) testbed.DrawHud(engine);
        if (cityMode) city.DrawUI(engine, testbed);
        if (envDemo) demo.DrawHud(engine);
        if (showEnvironment) mage::DrawEnvironmentPanel(engine, &showEnvironment, engine.GetCamera().target);
        if (showTuning) testbed.DrawTuningWindow(engine, &showTuning);
        if (showTuning && showPathTracer) testbed.DrawPathTracerWindow(engine, &showPathTracer);
    };

    engine.Run();
    engine.Shutdown();
    return (gameplayCheck && !ground.CheckPassed()) || (cityGameplayCheck && !city.GameplayCheckPassed()) ||
           (cityEditTest && !city.EditorCheckPassed()) ? 1 : 0;
}
