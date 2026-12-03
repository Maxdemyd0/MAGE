// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Headless audio tests: the spatial math, and the real mixer rendered offline (no device).
// These check signal levels and timing; they say nothing about how good anything sounds.
#include "audio/AudioEngine.h"
#include "audio/SoundBank.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

using namespace mage;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, tol) do { ++g_checks; const double _a = (a), _b = (b); if (std::fabs(_a - _b) > (tol)) { ++g_failed; std::printf("FAILED %s:%d  %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, _a, _b, (double)(tol)); } } while (0)

constexpr uint32_t kRate = 48000;

struct Render {
    std::vector<float> data;
    uint32_t channels = 2;
    double Rms(uint32_t channel) const {
        double s = 0;
        size_t n = 0;
        for (size_t i = channel; i < data.size(); i += channels, ++n) s += data[i] * data[i];
        return n ? std::sqrt(s / n) : 0.0;
    }
    double Total() const { double t = 0; for (uint32_t c = 0; c < channels; ++c) t += Rms(c) * Rms(c); return std::sqrt(t); }
    float MaxStep() const {
        float m = 0;
        for (size_t i = channels; i < data.size(); ++i) m = std::max(m, std::fabs(data[i] - data[i - channels]));
        return m;
    }
};

// Runs Update + render in 10 ms blocks, like a 100 Hz game loop.
Render Run(AudioEngine& a, float seconds) {
    Render r;
    r.channels = a.Channels();
    const uint32_t block = kRate / 100;
    std::vector<float> buf(block * r.channels);
    for (float t = 0; t < seconds - 1e-4f; t += 0.01f) {
        a.Update(0.01f);
        a.RenderOffline(buf.data(), block);
        r.data.insert(r.data.end(), buf.begin(), buf.end());
    }
    return r;
}

EmitterDesc Tone(const glm::vec3& p, bool spatial = true) {
    EmitterDesc d;
    d.file = "mage://tone_loop";
    d.loop = true;
    d.position = p;
    d.spatial = spatial;
    d.occlusion = false;
    d.reverbSend = 0.0f;
    return d;
}

void TestMath() {
    AttenuationCurve c;
    c.model = Attenuation::Inverse; c.minDistance = 2; c.maxDistance = 100; c.rolloff = 1;
    CHECK_NEAR(EvaluateAttenuation(c, 1), 1.0, 1e-6);
    CHECK_NEAR(EvaluateAttenuation(c, 4), 0.5, 1e-5);
    CHECK_NEAR(EvaluateAttenuation(c, 20), 0.1, 1e-5);
    CHECK(EvaluateAttenuation(c, 100) == 0.0f);
    CHECK(EvaluateAttenuation(c, 95) > 0.0f && EvaluateAttenuation(c, 95) < EvaluateAttenuation(c, 89));
    c.model = Attenuation::Linear; c.minDistance = 0; c.maxDistance = 10;
    CHECK_NEAR(EvaluateAttenuation(c, 5), 0.5, 0.02);
    c.model = Attenuation::Exponential; c.minDistance = 1; c.maxDistance = 1000; c.rolloff = 2;
    CHECK_NEAR(EvaluateAttenuation(c, 10), 0.01, 1e-4);
    c.model = Attenuation::Custom; c.points = {{0, 1}, {10, 0.2f}, {20, 0}};
    CHECK_NEAR(EvaluateAttenuation(c, 5), 0.6, 1e-5);
    CHECK_NEAR(EvaluateAttenuation(c, 15), 0.1, 1e-5);
    c.model = Attenuation::None;
    CHECK(EvaluateAttenuation(c, 1e6f) == 1.0f);

    SoundCone cone{90, 180, 0.25f, 2000};
    float lp = 0;
    CHECK_NEAR(EvaluateCone(cone, {0, 0, 1}, {0, 0, 5}, &lp), 1.0, 1e-6);
    CHECK_NEAR(lp, 20000.0, 1.0);
    CHECK_NEAR(EvaluateCone(cone, {0, 0, 1}, {0, 0, -5}, &lp), 0.25, 1e-6);
    CHECK_NEAR(lp, 2000.0, 1.0);
    CHECK_NEAR(EvaluateCone(cone, {0, 0, 1}, {1, 0, 1}, nullptr), 1.0, 1e-5);          // 45 deg = inner edge
    CHECK_NEAR(EvaluateCone(cone, {0, 0, 1}, {1, 0, 0}, nullptr), 0.25, 1e-5);         // 90 deg = outer edge

    const float c0 = 343.0f;
    CHECK_NEAR(DopplerFactor({0, 0, 0}, {0, 0, 0}, {0, 0, 100}, {0, 0, -30}), c0 / (c0 - 30.0f), 1e-4);   // approaching
    CHECK_NEAR(DopplerFactor({0, 0, 0}, {0, 0, 0}, {0, 0, 100}, {0, 0, 30}), c0 / (c0 + 30.0f), 1e-4);    // receding
    CHECK_NEAR(DopplerFactor({0, 0, 0}, {0, 0, 20}, {0, 0, 100}, {0, 0, 0}), (c0 + 20.0f) / c0, 1e-4);    // listener approaching
    CHECK_NEAR(DopplerFactor({0, 0, 0}, {0, 0, 0}, {0, 0, 100}, {30, 0, 0}), 1.0, 1e-5);                 // crossing
    CHECK_NEAR(DopplerFactor({0, 0, 0}, {0, 0, 0}, {0, 0, 100}, {0, 0, -30}, c0, 0.0f), 1.0, 1e-6);      // disabled

    const BinauralCues front = ComputeBinauralCues({0, 0, -1});
    CHECK_NEAR(front.delayLeft, front.delayRight, 1e-7);
    CHECK_NEAR(front.alphaLeft, front.alphaRight, 1e-5);
    CHECK_NEAR(front.azimuth, 0.0, 1e-3);
    const BinauralCues right = ComputeBinauralCues({1, 0, 0});
    CHECK(right.delayRight < right.delayLeft);
    CHECK_NEAR(right.delayLeft - right.delayRight, 0.0875 / 343.0 * (1.0 + 3.14159265 / 2.0), 2e-6); // Woodworth maximum
    CHECK_NEAR(right.alphaRight, 2.0, 1e-4);
    CHECK(right.alphaLeft < 0.5f);
    CHECK_NEAR(right.azimuth, 90.0, 1e-3);
    const BinauralCues up = ComputeBinauralCues({0, 1, 0});
    CHECK_NEAR(up.elevation, 90.0, 1e-3);
    CHECK_NEAR(up.delayLeft, up.delayRight, 1e-7);

    const ReverbParams a = ReverbPreset("outdoor"), b = ReverbPreset("hall");
    const ReverbParams mid = LerpReverb(a, b, 0.5f);
    CHECK_NEAR(mid.roomSize, 0.5 * (a.roomSize + b.roomSize), 1e-6);
    CHECK(mid.outdoorLowpassHz < 20000.0f && mid.outdoorLowpassHz > b.outdoorLowpassHz);
}

void TestSpatialRender() {
    AudioEngine a;
    CHECK(a.Init(AudioOutput::Offline, kRate, 2));
    CHECK(a.Channels() == 2 && a.SampleRate() == kRate);
    CHECK(a.Binaural());
    CHECK(RegisterBuiltinSounds(a) > 50);
    CHECK(a.HasSound("mage://rain_loop") && a.SoundLength("mage://tone_loop") > 0.99f);
    a.SetListener({0, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});

    // Right of the listener: louder right ear.
    EmitterHandle e = a.CreateEmitter(Tone({4, 0, 0}));
    CHECK(e != 0);
    Render r = Run(a, 0.5f);
    CHECK(r.Rms(1) > r.Rms(0) * 1.6);
    CHECK(r.Rms(1) > 0.05);
    // In front: balanced.
    a.SetEmitterTransform(e, {0, 0, -4}, {0, 0, 1});
    r = Run(a, 0.5f);
    CHECK_NEAR(r.Rms(0) / std::max(r.Rms(1), 1e-9), 1.0, 0.05);
    // Distance: inverse law (min 1.5): 2 m -> 0.75, 16 m -> 0.09375.
    a.EditEmitter(e)->attenuation = AttenuationCurve{Attenuation::Inverse, 1.5f, 500.0f, 1.0f, {}};
    a.SetEmitterTransform(e, {0, 0, -2}, {0, 0, 1});
    Run(a, 0.1f);
    const double nearRms = Run(a, 0.4f).Total();
    a.SetEmitterTransform(e, {0, 0, -16}, {0, 0, 1});
    Run(a, 0.1f);
    const double farRms = Run(a, 0.4f).Total();
    CHECK_NEAR(nearRms / farRms, 0.75 / 0.09375, 0.75 / 0.09375 * 0.12); // air absorption is mild at 16 m

    // Occlusion: half the energy through a wall, low-passed.
    a.SetEmitterTransform(e, {0, 0, -2}, {0, 0, 1});
    a.EditEmitter(e)->occlusion = true;
    a.SetOcclusionQuery([](const glm::vec3&, const glm::vec3&) { return OcclusionResult{0.2f, 600.0f}; });
    Run(a, 1.0f); // smoothing settles
    const double occluded = Run(a, 0.4f).Total();
    CHECK(occluded < nearRms * 0.2 && occluded > nearRms * 0.01);
    a.SetOcclusionQuery(nullptr);
    a.DestroyEmitter(e);

    // Master low-pass (underwater) removes most of a 1 kHz tone.
    e = a.CreateEmitter(Tone({0, 0, -2}));
    a.EditEmitter(e)->attenuation = AttenuationCurve{Attenuation::None};
    const double open = Run(a, 0.3f).Total();
    a.SetMasterLowpass(200.0f);
    Run(a, 0.1f);
    const double muffled = Run(a, 0.3f).Total();
    CHECK(muffled < open * 0.3);
    a.SetMasterLowpass(20000.0f);
    // Bus volume / mute.
    a.SetBusMuted(AudioBus::Effects, true);
    Run(a, 0.05f);
    CHECK(Run(a, 0.2f).Total() < 1e-4);
    a.SetBusMuted(AudioBus::Effects, false);
    CHECK(Run(a, 0.2f).Total() > 0.05);
    a.Shutdown();
    CHECK(!a.Ready());
}

void TestTiming() {
    AudioEngine a;
    a.Init(AudioOutput::Offline, kRate, 2);
    RegisterBuiltinSounds(a);
    // Sample-accurate loop: 1 kHz tone with exactly 1000 cycles; the seam must not click.
    EmitterHandle e = a.CreateEmitter(Tone({0, 0, 0}, false));
    Render r = Run(a, 2.5f);
    const float sineStep = 2.0f * 3.14159265f * 1000.0f / kRate * 0.5f;
    CHECK(r.MaxStep() < sineStep * 1.15f);
    CHECK_NEAR(a.EmitterTime(e), 0.5, 0.02);
    // Loop region (frames 12000..24000 = 0.25..0.5 s).
    a.DestroyEmitter(e);
    EmitterDesc d = Tone({0, 0, 0}, false);
    d.loopStartFrame = 12000;
    d.loopEndFrame = 24000;
    e = a.CreateEmitter(d);
    Run(a, 1.0f);
    const float t = a.EmitterTime(e);
    CHECK(t >= 0.25f - 0.01f && t <= 0.5f + 0.01f);
    a.DestroyEmitter(e);

    // Pitch = playback speed.
    d = Tone({0, 0, 0}, false);
    d.pitch = 2.0f;
    e = a.CreateEmitter(d);
    Run(a, 0.3f);
    CHECK_NEAR(a.EmitterTime(e), 0.6, 0.03);
    a.DestroyEmitter(e);

    // Delayed start (thunder): silent for the delay, then audible.
    d = Tone({0, 0, 0}, false);
    d.startDelay = 0.5f;
    e = a.CreateEmitter(d);
    Run(a, 0.05f); // the previous test's last mixed block
    CHECK(Run(a, 0.4f).Total() < 1e-5);
    Run(a, 0.1f);
    CHECK(Run(a, 0.2f).Total() > 0.05);
    a.DestroyEmitter(e);

    // Doppler: an approaching source plays faster than real time.
    d = Tone({0, 0, -200}, true);
    d.attenuation.model = Attenuation::None;
    d.velocity = {0, 0, 40};
    e = a.CreateEmitter(d);
    Run(a, 0.5f);
    CHECK_NEAR(a.EmitterTime(e), 0.5 * 343.0 / (343.0 - 40.0), 0.02); // the tone loops every second
    a.DestroyEmitter(e);

    // One-shots destroy themselves when done.
    const SoundHandle shot = a.Play("mage://impact/0");
    CHECK(shot != 0 && a.IsValid(shot));
    Run(a, 0.7f);
    CHECK(!a.IsValid(shot));
    CHECK(a.ActiveCount() == 0);
    a.Shutdown();
}

void TestVirtualization() {
    AudioEngine a;
    a.Init(AudioOutput::Offline, kRate, 2);
    RegisterBuiltinSounds(a);
    a.maxRealVoices = 4;
    std::vector<EmitterHandle> es;
    for (int i = 0; i < 10; ++i) {
        EmitterDesc d = Tone({0, 0, -2.0f - i * 5.0f});
        d.attenuation.maxDistance = 200;
        es.push_back(a.CreateEmitter(d));
    }
    Run(a, 0.2f);
    AudioStats st = a.Stats();
    CHECK(st.realVoices == 4);
    CHECK(st.virtualVoices == 6);
    CHECK(!a.IsVirtual(es[0]) && a.IsVirtual(es[9]));
    // The far one keeps time while virtual, and resumes at its virtual cursor when it becomes real.
    const float before = a.EmitterTime(es[9]);
    Run(a, 0.5f);
    CHECK_NEAR(std::fmod(a.EmitterTime(es[9]) - before + 1.0f, 1.0f), 0.5, 0.03);
    a.SetListener({0, 0, -47}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0}); // next to the far ones
    Run(a, 0.1f);
    CHECK(!a.IsVirtual(es[9]));
    CHECK(a.IsVirtual(es[0]));
    st = a.Stats();
    CHECK(st.devirtualizations >= 1 && st.virtualizations >= 1);
    const float resumed = a.EmitterTime(es[9]);
    Run(a, 0.3f);
    CHECK_NEAR(std::fmod(a.EmitterTime(es[9]) - resumed + 1.0f, 1.0f), 0.3, 0.04); // 1 s loop
    // Priority beats loudness.
    a.EditEmitter(es[0])->priority = 255;
    Run(a, 0.05f);
    CHECK(!a.IsVirtual(es[0]));
    // Silent beyond max distance: virtual even with free voices.
    a.maxRealVoices = 64;
    a.SetListener({0, 0, 5000}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    Run(a, 0.05f);
    CHECK(a.Stats().realVoices == 0);

    // Lifetime: many create/destroy cycles leave nothing behind.
    for (EmitterHandle h : es) a.DestroyEmitter(h);
    a.SetListener({0, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    for (int i = 0; i < 400; ++i) {
        EmitterDesc d = Tone({static_cast<float>(i % 7), 0, -3});
        d.file = i % 2 ? "mage://rain_loop" : "mage://footstep/wood/1";
        const EmitterHandle h = a.CreateEmitter(d);
        if (i % 3 == 0) Run(a, 0.01f);
        a.DestroyEmitter(h);
    }
    CHECK(a.ActiveCount() == 0);
    CHECK(a.Stats().realVoices == 0);
    CHECK(a.CreateEmitter(Tone({0, 0, 0}, false)) != 0);
    EmitterDesc bad;
    bad.file = "does/not/exist.wav";
    CHECK(a.CreateEmitter(bad) == 0);
    a.Unload("mage://tone_loop");
    CHECK(!a.HasSound("mage://tone_loop"));
    a.Shutdown();
}

void TestZonesAndStreaming() {
    AudioEngine a;
    a.Init(AudioOutput::Offline, kRate, 2);
    RegisterBuiltinSounds(a);
    AcousticZoneDesc room;
    room.name = "room";
    room.min = {-5, 0, -5};
    room.max = {5, 3, 5};
    room.reverb = ReverbPreset("room");
    room.fade = 1.0f;
    a.AddZone(room);
    EmitterDesc rain = Tone({20, 5, 0});
    rain.file = "mage://rain_loop";
    rain.outdoor = true;
    rain.areaHalfExtents = {200, 1, 200};
    rain.occlusion = false;
    const EmitterHandle r = a.CreateEmitter(rain);
    a.SetListener({30, 1.7f, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    Run(a, 1.5f);
    CHECK(!a.ListenerIndoor());
    const float outside = a.EmitterAudibility(r);
    CHECK(a.Stats().zone.empty());
    a.SetListener({0, 1.5f, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    Run(a, 1.5f);
    CHECK(a.ListenerIndoor());
    CHECK(a.Stats().zone == "room");
    CHECK_NEAR(a.CurrentReverb().roomSize, ReverbPreset("room").roomSize, 0.02);
    CHECK(a.EmitterAudibility(r) < outside * 0.5f);
    // Edge of the zone blends (fade 1 m): half way.
    a.SetListener({4.5f, 1.5f, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    Run(a, 2.0f);
    const float mid = a.CurrentReverb().wet;
    CHECK(mid > ReverbPreset("outdoor").wet && mid < ReverbPreset("room").wet);

    // Streaming: a 30 s file (bigger than the 2 MB threshold) streams from disk.
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "mage_stream_test.wav";
    std::vector<float> big(static_cast<size_t>(kRate) * 30);
    for (size_t i = 0; i < big.size(); ++i) big[i] = 0.3f * std::sin(2.0f * 3.14159265f * 440.0f * i / kRate);
    CHECK(WriteWav(file, big, 1, kRate));
    EmitterDesc s;
    s.file = file.string();
    s.spatial = false;
    s.async = true;
    const EmitterHandle h = a.CreateEmitter(s);
    CHECK(h != 0);
    Run(a, 0.05f);
    CHECK(a.Stats().streaming == 1);
    Run(a, 1.0f);
    const float time = a.EmitterTime(h);
    CHECK(time > 0.85f && time < 1.1f);
    CHECK(Run(a, 0.2f).Total() > 0.05);
    a.DestroyEmitter(h);
    std::string error;
    CHECK(AudioEngine::Validate(file, error));
    a.Shutdown();
    std::filesystem::remove(file);
}

void TestSpeakers() {
    AudioEngine a;
    CHECK(a.Init(AudioOutput::Offline, kRate, 6)); // 5.1: FL FR FC LFE SL SR (miniaudio default map)
    CHECK(!a.Binaural());
    RegisterBuiltinSounds(a);
    a.SetListener({0, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    const EmitterHandle e = a.CreateEmitter(Tone({5, 0, 0})); // hard right
    Render r = Run(a, 0.4f);
    double best = 0;
    uint32_t bestC = 0;
    for (uint32_t c = 0; c < 6; ++c) if (r.Rms(c) > best) { best = r.Rms(c); bestC = c; }
    CHECK(bestC == 1 || bestC == 5);   // a right speaker
    CHECK(r.Rms(0) < best * 0.1);      // nothing on front left
    CHECK(r.Rms(3) < 1e-6);            // LFE untouched
    a.SetEmitterTransform(e, {0, 0, -5}, {0, 0, 1});
    r = Run(a, 0.4f);
    CHECK(r.Rms(2) > r.Rms(4) * 5.0);  // centre speaker for a source straight ahead
    a.Shutdown();
}

void TestSoundBank() {
    const auto bank = SynthesizeSoundBank(kRate);
    CHECK(bank.size() >= 70);
    bool allFinite = true, allAudible = true;
    for (const SynthSound& s : bank) {
        float peak = 0;
        for (float v : s.samples) { if (!std::isfinite(v)) allFinite = false; peak = std::max(peak, std::fabs(v)); }
        if (peak < 0.05f || peak > 1.0f) { allAudible = false; std::printf("  bad level %s %f\n", s.name.c_str(), peak); }
    }
    CHECK(allFinite);
    CHECK(allAudible);
}

int main() {
    TestMath();
    TestSoundBank();
    TestSpatialRender();
    TestTiming();
    TestVirtualization();
    TestZonesAndStreaming();
    TestSpeakers();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
