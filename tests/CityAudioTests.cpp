// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// City audio rendered offline through the real AudioEngine: level, left/right direction, distance
// attenuation, surfaces, voice limits and virtualization. `--capture <dir>` also writes WAV samples
// for a human listening check (these tests measure signals, they do not judge how it sounds).

#include "audio/AudioEngine.h"
#include "audio/SoundBank.h"
#include "scene/CityAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

using namespace mage;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

constexpr uint32_t kRate = 48000;
constexpr float kDt = 1.0f / 100.0f;

struct Render {
    std::vector<float> samples; // stereo
    float Rms(int channel) const {
        double sum = 0.0; size_t n = 0;
        for (size_t i = static_cast<size_t>(channel); i < samples.size(); i += 2) { sum += static_cast<double>(samples[i]) * samples[i]; ++n; }
        return n ? static_cast<float>(std::sqrt(sum / static_cast<double>(n))) : 0.0f;
    }
    float Level() const { return std::sqrt(0.5f * (Rms(0) * Rms(0) + Rms(1) * Rms(1))); }
    float Peak() const { float p = 0.0f; for (float s : samples) p = std::max(p, std::abs(s)); return p; }
};

// Listener at the origin looking down -z (so +x is on the right).
Render Run(float seconds, const std::function<void(AudioEngine&, CityAudio&, float)>& frame, AudioStats* stats = nullptr, CityAudioStats* city = nullptr) {
    AudioEngine audio;
    Render out;
    if (!audio.Init(AudioOutput::Offline, kRate, 2)) { std::printf("offline audio init failed\n"); ++g_failed; return out; }
    RegisterBuiltinSounds(audio);
    audio.SetSpatialMode(SpatialMode::Speakers);
    CityAudio ca;
    CHECK(ca.Init(audio));
    const uint32_t chunk = static_cast<uint32_t>(kRate * kDt);
    std::vector<float> buf(chunk * 2);
    for (float t = 0.0f; t < seconds; t += kDt) {
        audio.SetListener({0, 1.7f, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
        frame(audio, ca, t);
        audio.Update(kDt);
        audio.RenderOffline(buf.data(), chunk);
        out.samples.insert(out.samples.end(), buf.begin(), buf.end());
    }
    if (stats) *stats = audio.Stats();
    if (city) *city = ca.Stats();
    ca.Shutdown(audio);
    return out;
}

CityVehicleSound Car(uint64_t id, glm::vec3 pos, float speed) {
    CityVehicleSound v;
    v.id = id;
    v.position = pos;
    v.velocity = {speed, 0, 0};
    v.speed = speed;
    return v;
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path capture;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--capture") capture = argv[i + 1];
    auto save = [&](const char* name, const Render& r) {
        if (capture.empty()) return;
        std::filesystem::create_directories(capture);
        WriteWav(capture / name, r.samples, 2, kRate);
    };
    auto steady = [](glm::vec3 pos, float speed, float rain) {
        return [=](AudioEngine& a, CityAudio& ca, float) { ca.Update(a, {0, 1.7f, 0}, {Car(1, pos, speed)}, rain, kDt); };
    };

    // direction and distance
    const Render right = Run(1.5f, steady({6, 0.5f, 0}, 14.0f, 0.0f));
    const Render left = Run(1.5f, steady({-6, 0.5f, 0}, 14.0f, 0.0f));
    const Render far = Run(1.5f, steady({30, 0.5f, 0}, 14.0f, 0.0f));
    CHECK(right.Level() > 0.002f);
    CHECK(right.Rms(1) > right.Rms(0) * 1.15f);
    CHECK(left.Rms(0) > left.Rms(1) * 1.15f);
    CHECK(far.Level() < right.Level() * 0.8f);
    CHECK(right.Peak() < 1.0f);

    // wet tyres are a different (here: audible) layer
    const Render wet = Run(1.5f, steady({6, 0.5f, 0}, 14.0f, 0.8f));
    CHECK(wet.Level() > 0.002f);
    CHECK(wet.samples != right.samples);

    // pass-by with braking: one squeal, tyres follow the car
    CityAudioStats passStats;
    const Render pass = Run(6.0f, [](AudioEngine& a, CityAudio& ca, float t) {
        const float speed = t < 3.0f ? 14.0f : std::max(0.0f, 14.0f - (t - 3.0f) * 7.0f);
        const float x = t < 3.0f ? -42.0f + 14.0f * t : (t - 3.0f) * (14.0f - 3.5f * (t - 3.0f));
        ca.Update(a, {0, 1.7f, 0}, {Car(2, {std::min(x, 14.0f), 0.5f, -5.0f}, speed)}, 0.0f, kDt);
    }, nullptr, &passStats);
    CHECK(passStats.squeals == 1);

    // many vehicles: tyre emitters are capped and the engine keeps within its voice budget
    AudioStats many;
    CityAudioStats manyCity;
    Run(0.6f, [](AudioEngine& a, CityAudio& ca, float) {
        std::vector<CityVehicleSound> v;
        for (int i = 0; i < 100; ++i) v.push_back(Car(static_cast<uint64_t>(i + 10), {static_cast<float>(i % 10) * 4.0f - 18.0f, 0.5f, -static_cast<float>(i / 10) * 4.0f}, 9.0f));
        ca.Update(a, {0, 1.7f, 0}, v, 0.0f, kDt);
        a.maxRealVoices = 8;
    }, &many, &manyCity);
    CHECK(manyCity.tyreEmitters == CityAudio::kMaxTyreEmitters);
    CHECK(manyCity.nearbyVehicles == 100);
    CHECK(many.realVoices <= 8);
    CHECK(many.virtualVoices > 0);

    // footsteps per surface, horn
    const CitySurface surfaces[] = {CitySurface::Asphalt, CitySurface::Concrete, CitySurface::Grass, CitySurface::Gravel};
    const char* names[] = {"asphalt", "concrete", "grass", "gravel"};
    for (int s = 0; s < 4; ++s) {
        int next = 0;
        CityAudioStats st;
        const Render steps = Run(2.0f, [&](AudioEngine& a, CityAudio& ca, float t) {
            if (t >= 0.1f + 0.45f * static_cast<float>(next) && next < 4) { ca.Footstep(a, {1.5f, 0.0f, -1.5f}, surfaces[s], 0.0f); ++next; }
        }, nullptr, &st);
        CHECK(st.footsteps == 4);
        CHECK(steps.Peak() > 0.001f);
        save((std::string("footsteps_") + names[s] + ".wav").c_str(), steps);
    }
    bool honked = false;
    const Render horn = Run(1.2f, [&](AudioEngine& a, CityAudio& ca, float) {
        if (!honked) { ca.Horn(a, {-8, 1.0f, -6}); honked = true; }
    });
    CHECK(horn.Peak() > 0.01f);
    CHECK(horn.Rms(0) > horn.Rms(1));

    save("tyres_right_dry.wav", right);
    save("tyres_right_wet.wav", wet);
    save("pass_by_and_brake.wav", pass);
    save("horn_front_left.wav", horn);
    std::printf("levels: right %.4f far %.4f wet %.4f\n%d checks, %d failed\n", right.Level(), far.Level(), wet.Level(), g_checks, g_failed);
    return g_failed ? 1 : 0;
}
