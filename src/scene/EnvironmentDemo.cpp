// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/EnvironmentDemo.h"
#include "audio/AudioEngine.h"
#include "core/Engine.h"
#include "core/Log.h"
#include "environment/EnvironmentAudio.h"
#include "physics/PhysicsWorld.h"
#include "renderer/Renderer.h"
#include "scene/Testbed.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <format>

namespace mage {

namespace {
constexpr WeatherType kCycle[] = {WeatherType::Clear, WeatherType::PartlyCloudy, WeatherType::Overcast, WeatherType::Rain,
                                  WeatherType::HeavyRain, WeatherType::Thunderstorm, WeatherType::Snow, WeatherType::Fog};
}

void EnvironmentDemo::Start(Engine& engine, Testbed& testbed) {
    EnvironmentSystem& env = engine.GetEnvironment();
    env.SetTimeOfDay(12.0);
    env.SetWeather(WeatherType::Clear, 0.0f);
    env.SetTimeScale(30.0f);
    // The player hears with their own ears (indoors / outdoors follows the character, not the camera).
    if (testbed.Player() != NullEntity) engine.GetRegistry().Add<AudioListenerComponent>(testbed.Player());
    // A C# script that exercises the environment / audio API from managed code.
    SpawnDesc probe;
    probe.name = "EnvironmentProbe";
    probe.mesh = "sphere";
    probe.scale = glm::vec3(0.2f);
    probe.position = glm::vec3(-8.0f, 1.0f, -20.0f);
    probe.script = "GameScripts.EnvironmentProbe";
    engine.SpawnPrimitive(probe);
    Log::Info("Environment demo: F5 weather, F6 +2 h, F7 time speed, F8 lightning, F9 audio debug, F10 surface debug{}",
              autoplay ? " (autoplay: about 2 minutes)" : "");
}

void EnvironmentDemo::Phase(Engine& engine, Testbed&, const char* name) {
    m_phaseName = name;
    const EnvironmentState& st = engine.GetEnvironment().State();
    Log::Info("[Demo {:6.1f} s] {} (game time {:05.2f} h, {})", m_time, name, st.timeOfDay, WeatherName(st.targetWeather));
}

void EnvironmentDemo::Measure(Engine& engine, Testbed& testbed, const char* label) {
    EnvironmentSystem& env = engine.GetEnvironment();
    const EnvironmentState& st = env.State();
    glm::vec3 p(0.0f);
    glm::quat q;
    const Entity focus = engine.GetCameraTarget();
    engine.GetEntityTransform(focus, p, q);
    if (const auto* c = engine.GetRegistry().TryGet<CharacterComponent>(focus)) p = c->currPosition;
    const SurfaceSample s = env.SampleSurface(p + glm::vec3(0, 0.3f, 0));
    const AudioStats as = engine.GetAudio().Stats();
    const EnvironmentAudioStats& es = engine.GetEnvironmentAudio().Stats();
    std::string wheels;
    if (const auto* v = engine.GetRegistry().TryGet<VehicleComponent>(testbed.Vehicle())) {
        float grip = 0.0f;
        for (int i = 0; i < 4; ++i) grip += engine.GetPhysics().GetWheelState(v->vehicle, i).frictionScale * 0.25f;
        const VehicleTelemetry t = engine.GetPhysics().GetVehicleTelemetry(v->vehicle);
        wheels = std::format(", car {:.0f} km/h, tire grip x{:.2f}", t.speedKmh, grip);
    }
    const std::string line = std::format(
        "{}: {:05.2f} h, sun {:+.0f} deg, {} -> {}, rain {:.2f}, snow {:.2f}, wind {:.1f} m/s, air {:.1f} C, visibility {:.0f} m | "
        "here: {} wet {:.2f}, puddle {:.1f} mm, snow {:.1f} mm, grip x{:.2f}, under a roof {} | area wetness {:.2f}, puddles {:.2f} mm{} | "
        "audio: zone '{}', indoor {}, rain bed {:.2f} heard {:.2f}, wind {:.2f}, birds {:.2f}, crickets {:.2f}, voices {}/{} real/virtual, thunder {}, footsteps {} | "
        "flash max {:.2f}, strikes {}",
        label, st.timeOfDay, st.sunElevation, WeatherName(st.currentWeather), WeatherName(st.targetWeather), st.rain, st.snow, glm::length(st.wind),
        st.airTemperature, st.visibility, s.valid ? env.Material(s.material).name : std::string("?"), s.wetness, s.puddle, s.snow, s.friction,
        !s.exposed, st.averageWetness, st.averagePuddle, wheels, as.zone, engine.GetAudio().ListenerIndoor(), es.rainVolume, es.rainAudible, es.windVolume,
        es.birdsVolume, es.cricketsVolume, as.realVoices, as.virtualVoices, es.thunderScheduled, es.footsteps, m_maxFlash, st.strikes);
    Log::Info("[Demo] {}", line);
    m_report.push_back(line);
    if (!screenshotPrefix.empty()) engine.RequestScreenshot(std::format("{}_{:02}.bmp", screenshotPrefix, m_report.size()));
}

void EnvironmentDemo::Update(Engine& engine, Testbed& testbed, float dt) {
    EnvironmentSystem& env = engine.GetEnvironment();
    Input& input = engine.GetInput();
    m_time += dt;
    m_maxFlash = std::max(m_maxFlash, env.State().lightningFlash);

    if (!autoplay) {
        if (input.IsKeyPressedRaw(GLFW_KEY_F5)) {
            const WeatherType now = env.State().targetWeather;
            size_t i = 0;
            while (i < std::size(kCycle) && kCycle[i] != now) ++i;
            env.SetWeather(kCycle[(i + 1) % std::size(kCycle)], 120.0f);
        }
        if (input.IsKeyPressedRaw(GLFW_KEY_F6)) env.SetTimeOfDay(env.State().timeOfDay + 2.0);
        if (input.IsKeyPressedRaw(GLFW_KEY_F7)) {
            m_speed = (m_speed + 1) % 3;
            env.SetTimeScale(m_speed == 0 ? 1.0f : m_speed == 1 ? 60.0f : 600.0f);
        }
        if (input.IsKeyPressedRaw(GLFW_KEY_F8)) env.TriggerLightning(engine.GetCamera().position + glm::vec3(600.0f, 0.0f, 900.0f));
        if (input.IsKeyPressedRaw(GLFW_KEY_F9)) engine.drawAudioDebug = !engine.drawAudioDebug;
        if (input.IsKeyPressedRaw(GLFW_KEY_F10)) engine.drawEnvironmentDebug = !engine.drawEnvironmentDebug;
        return;
    }

    // ---- Autoplay timeline -------------------------------------------------------------------
    const Entity player = testbed.Player();
    const double t = m_time;
    auto at = [&](double when) { return t >= when && t - dt < when; };
    auto walk = [&](const glm::vec3& target, float speed) { engine.NavigateTo(player, target, speed, 0.4f); };

    if (at(0.5)) { Phase(engine, testbed, "1. dry street at noon"); walk({-3.0f, 0.0f, -14.0f}, 1.5f); }
    if (at(9.0)) Measure(engine, testbed, "dry street");
    if (at(10.0)) { Phase(engine, testbed, "2. clouds gather"); env.SetTimeScale(60.0f); env.SetWeather(WeatherType::Overcast, 300.0f); walk({0.0f, 0.0f, -32.0f}, 1.6f); }
    if (at(16.0)) { Phase(engine, testbed, "3. rain begins"); env.SetWeather(WeatherType::Rain, 240.0f); }
    if (at(20.0)) { Phase(engine, testbed, "4. roads get wet, puddles form (time x240)"); env.SetTimeScale(240.0f); }
    if (at(26.0)) {
        Phase(engine, testbed, "5. the wind picks up");
        WeatherState windy = WeatherPreset(WeatherType::HeavyRain);
        windy.windSpeed = 12.0f;
        windy.gustiness = 0.6f;
        env.SetWeatherState(windy, 240.0f);
    }
    if (at(33.0)) Measure(engine, testbed, "wet street");
    // Drive on the wet road.
    if (at(34.0)) { Phase(engine, testbed, "6. driving on wet asphalt"); env.SetTimeScale(30.0f); }
    // Enter, accelerate, brake on the wet road (longer stopping distance), get out once stopped (F retried).
    input.InjectKey(GLFW_KEY_F, (t > 34.0 && t < 34.1) || (t > 46.0 && t < 46.1) || (t > 47.0 && t < 47.1) || (t > 48.0 && t < 48.1));
    input.InjectKey(GLFW_KEY_W, t > 35.0 && t < 38.5);
    input.InjectKey(GLFW_KEY_S, t > 38.5 && t < 40.5);           // brake (held longer, S would start reversing)
    input.InjectKey(GLFW_KEY_SPACE, t > 40.5 && t < 46.05);      // handbrake until the driver gets out
    if (at(38.2)) Measure(engine, testbed, "driving");
    if (at(45.0)) { Phase(engine, testbed, "7. thunderstorm"); env.SetWeather(WeatherType::Thunderstorm, 60.0f); }
    if (at(48.0)) {
        glm::vec3 p;
        glm::quat q;
        engine.GetEntityTransform(engine.GetCameraTarget(), p, q);
        env.TriggerLightning(p + glm::vec3(700.0f, 0.0f, 700.0f)); // ~990 m: thunder 2.9 s after the flash
        Log::Info("[Demo {:6.1f} s] lightning 990 m away: flash now, thunder due in {:.1f} s", m_time, 990.0f / engine.GetAudio().speedOfSound);
    }
    if (at(49.0)) { Phase(engine, testbed, "8. into the shop"); walk({12.0f, 0.15f, 0.0f}, 1.8f); }
    if (at(60.0)) walk({20.0f, 0.15f, 0.0f}, 1.4f);
    if (at(58.0)) Measure(engine, testbed, "outside the shop in the storm");
    if (at(68.0)) Measure(engine, testbed, "inside the shop");
    if (at(70.0)) { Phase(engine, testbed, "9. the rain stops"); env.SetTimeScale(60.0f); env.SetWeather(WeatherType::Clear, 300.0f); }
    if (at(76.0)) { Phase(engine, testbed, "10. back outside, water evaporates (time x900)"); walk({-2.0f, 0.0f, 2.0f}, 1.6f); }
    if (at(80.0)) { Measure(engine, testbed, "after the rain"); env.SetTimeScale(900.0f); }
    if (at(96.0)) Measure(engine, testbed, "evening, drying");
    if (at(97.0)) { Phase(engine, testbed, "11. night falls"); env.SetTimeScale(1200.0f); }
    if (at(112.0)) Measure(engine, testbed, "night");
    if (at(114.0)) {
        Phase(engine, testbed, "demo finished");
        m_finished = true;
    }
}

void EnvironmentDemo::DrawHud(Engine& engine) {
    const EnvironmentState& st = engine.GetEnvironment().State();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("Environment demo", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing);
    const int h = static_cast<int>(st.timeOfDay), m = static_cast<int>((st.timeOfDay - h) * 60.0);
    ImGui::Text("%02d:%02d  %s -> %s  %.0f C  wind %.0f m/s", h, m, WeatherName(st.currentWeather), WeatherName(st.targetWeather),
                st.airTemperature, glm::length(st.wind));
    ImGui::Text("wet %.2f  puddles %.1f mm  snow %.1f mm  visibility %.0f m", st.averageWetness, st.averagePuddle, st.averageSnow, st.visibility);
    ImGui::Text("%s", m_phaseName.c_str());
    if (!autoplay) ImGui::TextDisabled("F5 weather  F6 +2h  F7 speed  F8 lightning  F9/F10 debug");
    ImGui::End();
}

} // namespace mage
