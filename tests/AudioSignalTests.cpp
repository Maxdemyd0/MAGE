// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Objective signal-level audio tests on the real mixer (offline render, then signal analysis):
// interaural level and time differences for every direction, elevation and rear cues, impulse
// responses and reverb decay indoors / outdoors, attenuation sweeps, cones, Doppler frequency,
// limiter / clipping, underwater filter spectrum, occlusion through real collision geometry,
// real-time callback stability and repeated initialization.
//
//   MAGE_AudioSignalTests                 run the tests
//   MAGE_AudioSignalTests --capture <dir> also write the listening-test scenarios as stereo WAV files
//                                         (see docs/AUDIO_LISTENING_TEST.md)
#include "audio/AudioEngine.h"
#include "audio/SoundBank.h"
#include "environment/AcousticTracing.h"
#include "environment/Environment.h"
#include "environment/EnvironmentAudio.h"
#include "physics/PhysicsWorld.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace mage;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, tol) do { ++g_checks; const double _a = (a), _b = (b); if (std::fabs(_a - _b) > (tol)) { ++g_failed; std::printf("FAILED %s:%d  %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, _a, _b, (double)(tol)); } } while (0)
#define REPORT(...) std::printf("  " __VA_ARGS__)

constexpr uint32_t kRate = 48000;
constexpr float kPi = 3.14159265f;
static std::filesystem::path g_capture;

// ------------------------------------------------------------------------------------- signals
struct Stereo {
    std::vector<float> l, r;
    void Append(const float* frames, uint32_t n, uint32_t channels) {
        for (uint32_t i = 0; i < n; ++i) { l.push_back(frames[i * channels]); r.push_back(frames[i * channels + (channels > 1 ? 1 : 0)]); }
    }
};
double Rms(const std::vector<float>& x, size_t from = 0, size_t to = ~size_t(0)) {
    to = std::min(to, x.size());
    double s = 0;
    for (size_t i = from; i < to; ++i) s += double(x[i]) * x[i];
    return to > from ? std::sqrt(s / double(to - from)) : 0.0;
}
double Db(double a, double b) { return 20.0 * std::log10(std::max(a, 1e-12) / std::max(b, 1e-12)); }
std::vector<float> HighPass(const std::vector<float>& x, float hz) {
    std::vector<float> y(x.size());
    const float a = std::exp(-2.0f * kPi * hz / kRate);
    float lp = 0;
    for (size_t i = 0; i < x.size(); ++i) { lp = (1 - a) * x[i] + a * lp; y[i] = x[i] - lp; }
    return y;
}
std::vector<float> LowPass(const std::vector<float>& x, float hz) {
    std::vector<float> y(x.size());
    const float a = std::exp(-2.0f * kPi * hz / kRate);
    float lp = 0;
    for (size_t i = 0; i < x.size(); ++i) { lp = (1 - a) * x[i] + a * lp; y[i] = lp; }
    return y;
}
// Lag (samples) of the cross-correlation peak: positive = the right channel arrives later.
int CrossCorrelationLag(const Stereo& s, int maxLag) {
    double best = -1e30;
    int bestLag = 0;
    const size_t n = s.l.size();
    for (int lag = -maxLag; lag <= maxLag; ++lag) {
        double c = 0;
        for (size_t i = size_t(maxLag); i + size_t(maxLag) < n; ++i) c += double(s.l[i]) * s.r[size_t(int(i) + lag)];
        if (c > best) { best = c; bestLag = lag; }
    }
    return bestLag;
}
double ZeroCrossingFrequency(const std::vector<float>& x) {
    int crossings = 0;
    size_t first = 0, last = 0;
    for (size_t i = 1; i < x.size(); ++i)
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) { if (!crossings) first = i; last = i; ++crossings; }
    return crossings > 1 ? double(crossings - 1) * kRate / double(last - first) : 0.0;
}
float Peak(const Stereo& s) {
    float p = 0;
    for (float v : s.l) p = std::max(p, std::fabs(v));
    for (float v : s.r) p = std::max(p, std::fabs(v));
    return p;
}

// ------------------------------------------------------------------------------------- engine
struct Rig {
    AudioEngine audio;
    Rig(uint32_t channels = 2) {
        audio.Init(AudioOutput::Offline, kRate, channels);
        RegisterBuiltinSounds(audio);
        std::vector<float> noise(kRate * 2), impulse(kRate * 3, 0.0f);
        uint32_t s = 12345;
        for (float& v : noise) { s = s * 1664525u + 1013904223u; v = (float((s >> 8) & 0xFFFF) / 32768.0f - 1.0f) * 0.3f; }
        impulse[0] = 1.0f;
        audio.RegisterSound("test://noise", noise, 1, kRate);
        audio.RegisterSound("test://impulse", impulse, 1, kRate);
        audio.SetListener({0, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
    }
    // Renders in 10 ms blocks with Update() between them (a 100 Hz game loop). 'each' moves things per block.
    Stereo Run(float seconds, const std::function<void(float)>& each = nullptr) {
        Stereo out;
        const uint32_t block = kRate / 100, ch = audio.Channels();
        std::vector<float> buf(block * ch);
        for (float t = 0; t < seconds - 1e-4f; t += 0.01f) {
            if (each) each(t);
            audio.Update(0.01f);
            audio.RenderOffline(buf.data(), block);
            out.Append(buf.data(), block, ch);
        }
        return out;
    }
    EmitterHandle Source(const char* file, const glm::vec3& p, bool loop = true, Attenuation model = Attenuation::None) {
        EmitterDesc d;
        d.file = file;
        d.loop = loop;
        d.position = p;
        d.occlusion = false;
        d.reverbSend = 0.0f;
        d.attenuation.model = model;
        d.attenuation.minDistance = 2.0f;
        d.attenuation.maxDistance = 200.0f;
        return audio.CreateEmitter(d);
    }
};

void Capture(const char* name, const Stereo& s) {
    if (g_capture.empty()) return;
    std::vector<float> inter(s.l.size() * 2);
    for (size_t i = 0; i < s.l.size(); ++i) { inter[i * 2] = s.l[i]; inter[i * 2 + 1] = s.r[i]; }
    WriteWav(g_capture / name, inter, 2, kRate);
}

// ------------------------------------------------------------------------------------- tests
void TestDirections() {
    struct Case { const char* name; glm::vec3 p; };
    const Case cases[] = {{"front", {0, 0, -3}}, {"rear", {0, 0, 3}}, {"left", {-3, 0, 0}}, {"right", {3, 0, 0}}, {"above", {0, 3, 0.01f}}, {"below", {0, -3, 0.01f}}};
    double ild[6], hf[6];
    int itd[6];
    Stereo outputs[6];
    for (int i = 0; i < 6; ++i) {
        Rig rig;
        rig.Source("test://noise", cases[i].p);
        rig.Run(0.1f);
        outputs[i] = rig.Run(1.0f);
        ild[i] = Db(Rms(outputs[i].r), Rms(outputs[i].l));
        itd[i] = CrossCorrelationLag(outputs[i], 48);
        std::vector<float> mono(outputs[i].l.size());
        for (size_t k = 0; k < mono.size(); ++k) mono[k] = 0.5f * (outputs[i].l[k] + outputs[i].r[k]);
        hf[i] = Rms(HighPass(mono, 5000.0f)) / std::max(Rms(mono), 1e-9);
        REPORT("%-6s ILD %+6.2f dB  ITD %+3d samples (%+.0f us)  high-band share %.3f\n", cases[i].name, ild[i], itd[i], itd[i] * 1e6 / kRate, hf[i]);
    }
    CHECK(ild[3] > 6.0);                    // right: louder right ear
    CHECK(ild[2] < -6.0);                   // left: mirrored
    CHECK_NEAR(ild[2], -ild[3], 0.5);       // symmetric
    CHECK(itd[3] < -20 && itd[3] > -40);    // right ear leads by ~0.66 ms (31 samples)
    CHECK(itd[2] > 20 && itd[2] < 40);
    CHECK(std::abs(ild[0]) < 0.5 && std::abs(itd[0]) <= 1); // front centred
    CHECK(std::abs(ild[1]) < 0.5 && std::abs(itd[1]) <= 1); // rear centred
    CHECK(hf[1] < hf[0] * 0.9);             // rear: duller than front (pinna shadow)
    CHECK(std::abs(ild[4]) < 0.5 && std::abs(ild[5]) < 0.5);
    CHECK(hf[5] < hf[4] * 0.95);           // below: torso shadow takes treble away
    // Elevation: the pinna reflection changes with height, so above and below must differ.
    double num = 0, da = 0, db = 0;
    for (size_t k = 0; k < outputs[4].l.size(); ++k) { num += double(outputs[4].l[k]) * outputs[5].l[k]; da += double(outputs[4].l[k]) * outputs[4].l[k]; db += double(outputs[5].l[k]) * outputs[5].l[k]; }
    const double corr = num / std::sqrt(da * db + 1e-20);
    REPORT("above / below correlation %.4f\n", corr);
    CHECK(corr < 0.995);
}

void TestImpulseAndReverb() {
    auto measure = [](bool room, double& tailDb, double& rt60) {
        Rig rig;
        if (room) {
            AcousticZoneDesc z;
            z.name = "room";
            z.min = {-6, -2, -6};
            z.max = {6, 4, 6};
            z.reverb = ReverbPreset("room");
            z.fade = 0.5f;
            rig.audio.AddZone(z);
        }
        rig.Run(1.5f); // zone parameters settle
        EmitterDesc d;
        d.file = "test://impulse";
        d.position = {0, 0, -3};
        d.attenuation.model = Attenuation::None;
        d.occlusion = false;
        d.reverbSend = 1.0f;
        rig.audio.CreateEmitter(d);
        Stereo s = rig.Run(2.0f);
        std::vector<float> e(s.l.size());
        for (size_t i = 0; i < e.size(); ++i) e[i] = s.l[i] * s.l[i] + s.r[i] * s.r[i];
        size_t peak = std::max_element(e.begin(), e.end()) - e.begin();
        double direct = 0, tail = 0;
        for (size_t i = 0; i < e.size(); ++i) (i < peak + 240 ? direct : tail) += e[i];
        tailDb = 10.0 * std::log10(tail / std::max(direct, 1e-20));
        // Schroeder backward integration of the tail -> time to fall 30 dB, x2 = RT60.
        std::vector<double> sch(e.size() + 1, 0.0);
        for (size_t i = e.size(); i-- > 0;) sch[i] = sch[i + 1] + e[i];
        const size_t start = peak + 240;
        rt60 = 0;
        for (size_t i = start; i < e.size(); ++i)
            if (10.0 * std::log10(sch[i] / std::max(sch[start], 1e-30)) < -30.0) { rt60 = 2.0 * double(i - start) / kRate; break; }
        Capture(room ? "07_impulse_room.wav" : "07_impulse_outdoor.wav", s);
        return peak;
    };
    double outTail, outRt, roomTail, roomRt;
    const size_t latency = measure(false, outTail, outRt);
    measure(true, roomTail, roomRt);
    REPORT("impulse: arrival %zu samples; reverb energy vs direct: outdoor %.1f dB, room %.1f dB; RT60 outdoor %.2f s, room %.2f s\n",
           latency, outTail, roomTail, outRt, roomRt);
    CHECK(latency < kRate / 50);            // under 20 ms of engine latency
    CHECK(roomTail > outTail + 6.0);        // a room is much more reverberant
    CHECK(roomRt > outRt);
    CHECK(roomRt > 0.2 && roomRt < 4.0);
}

void TestAttenuationSweep() {
    AttenuationCurve curve{Attenuation::Inverse, 2.0f, 200.0f, 1.0f, {}};
    double ref = 0;
    double worst = 0;
    for (float d : {2.0f, 4.0f, 8.0f, 16.0f, 32.0f}) {
        Rig rig;
        EmitterDesc e;
        e.file = "test://noise";
        e.loop = true;
        e.position = {0, 0, -d};
        e.attenuation = curve;
        e.occlusion = false;
        e.reverbSend = 0;
        rig.audio.CreateEmitter(e);
        rig.Run(0.1f);
        const Stereo s = rig.Run(0.5f);
        const double level = Rms(LowPass(s.l, 2000.0f)); // below the air-absorption cut
        if (d == 2.0f) ref = level;
        const double measured = Db(level, ref), expected = 20.0 * std::log10(EvaluateAttenuation(curve, d));
        worst = std::max(worst, std::fabs(measured - expected));
        REPORT("distance %5.1f m: %6.2f dB (curve %6.2f dB)\n", d, measured, expected);
    }
    CHECK(worst < 1.0);
}

void TestConeAndDoppler() {
    {
        Rig rig;
        EmitterDesc d;
        d.file = "test://noise";
        d.loop = true;
        d.position = {0, 0, -5};
        d.forward = {0, 0, 1}; // facing the listener
        d.attenuation.model = Attenuation::None;
        d.cone = SoundCone{60, 120, 0.2f, 20000};
        d.occlusion = false;
        d.reverbSend = 0;
        const EmitterHandle h = rig.audio.CreateEmitter(d);
        rig.Run(0.1f);
        const double facing = Rms(rig.Run(0.4f).l);
        rig.audio.SetEmitterTransform(h, {0, 0, -5}, {0, 0, -1}); // facing away
        rig.Run(0.1f);
        const double away = Rms(rig.Run(0.4f).l);
        REPORT("cone: facing away %.2f dB (outer gain -13.98 dB)\n", Db(away, facing));
        CHECK_NEAR(Db(away, facing), 20.0 * std::log10(0.2), 1.0);
    }
    {
        Rig rig;
        EmitterDesc d;
        d.file = "mage://tone_loop";
        d.loop = true;
        d.position = {0, 0, -300};
        d.velocity = {0, 0, 30};
        d.attenuation.model = Attenuation::None;
        d.occlusion = false;
        d.reverbSend = 0;
        rig.audio.CreateEmitter(d);
        rig.Run(0.2f);
        const double f = ZeroCrossingFrequency(rig.Run(0.5f).l);
        REPORT("Doppler: 1000 Hz source approaching at 30 m/s heard at %.1f Hz (expected %.1f)\n", f, 1000.0 * 343.0 / 313.0);
        CHECK_NEAR(f, 1000.0 * 343.0 / 313.0, 1000.0 * 343.0 / 313.0 * 0.005);
    }
}

void TestLimiterAndUnderwater() {
    {
        Rig rig;
        for (int i = 0; i < 48; ++i) {
            EmitterDesc d;
            d.file = i % 2 ? "test://noise" : "mage://tone_loop";
            d.loop = true;
            d.volume = 2.0f;
            d.position = {float(i % 7) - 3.0f, 0, -1.0f};
            d.attenuation.model = Attenuation::None;
            d.occlusion = false;
            rig.audio.CreateEmitter(d);
        }
        rig.audio.maxRealVoices = 64;
        rig.Run(0.1f);
        const Stereo s = rig.Run(1.0f);
        const AudioStats st = rig.audio.Stats();
        REPORT("48 loud emitters: output peak %.3f, limiter reduction %.1f dB, samples above full scale %llu\n", Peak(s), st.limiterReductionDb,
               (unsigned long long)st.clippedSamples);
        CHECK(Peak(s) <= 0.892f);
        CHECK(st.clippedSamples == 0);
        CHECK(st.limiterReductionDb > 6.0f);
        Capture("12_many_emitters_limited.wav", s);
    }
    {
        Rig rig;
        rig.Source("test://noise", {0, 0, -2});
        rig.Run(0.1f);
        const Stereo dry = rig.Run(0.5f);
        rig.audio.SetMasterLowpass(520.0f);
        rig.Run(0.2f);
        const Stereo wet = rig.Run(0.5f);
        const double hfDrop = Db(Rms(HighPass(wet.l, 4000.0f)), Rms(HighPass(dry.l, 4000.0f)));
        const double lfDrop = Db(Rms(LowPass(wet.l, 150.0f)), Rms(LowPass(dry.l, 150.0f)));
        REPORT("underwater filter: above 4 kHz %.1f dB, below 150 Hz %.1f dB\n", hfDrop, lfDrop);
        CHECK(hfDrop < -20.0);
        CHECK(lfDrop > -3.0);
    }
}

void TestOcclusionGeometry() {
    PhysicsWorld physics;
    physics.Init(256, 1);
    BodyDesc wall; // concrete wall 4 m tall, 6 m wide, between listener and source
    wall.position = {0, 2, -3};
    wall.halfExtents = {3, 2, 0.15f};
    wall.userData = 1;
    physics.CreateBody(wall);
    EnvironmentSystem env;
    env.Init(nullptr, {}, 0);
    AcousticContext ctx;
    ctx.physics = &physics;
    ctx.environment = &env;
    const SurfaceId concrete = env.FindMaterial("concrete"), glass = env.FindMaterial("glass");
    SurfaceId wallMaterial = concrete;
    ctx.surfaceOf = [&](uint64_t u) { return u == 1 ? wallMaterial : kNoSurface; };
    const OcclusionResult clear = TraceOcclusion(ctx, {10, 1.5f, 0}, {10, 1.5f, -6});
    const OcclusionResult behind = TraceOcclusion(ctx, {0, 1.5f, 0}, {0, 1.5f, -6});
    wallMaterial = glass;
    const OcclusionResult glassWall = TraceOcclusion(ctx, {0, 1.5f, 0}, {0, 1.5f, -6});
    REPORT("occlusion: clear %.2f, behind 6 m concrete wall %.2f (low-pass %.0f Hz), glass %.2f\n", clear.gain, behind.gain, behind.lowpassHz, glassWall.gain);
    CHECK(clear.gain == 1.0f);
    CHECK(behind.gain < 0.7f && behind.gain > 0.0f); // diffraction over / around the 6 m wall lets some through
    CHECK(behind.lowpassHz < 6000.0f);
    CHECK(glassWall.gain >= behind.gain);
    // A closed box (no way around): only transmission.
    for (const glm::vec3& p : {glm::vec3(0, 2, -9), glm::vec3(3, 2, -6), glm::vec3(-3, 2, -6), glm::vec3(0, 4.2f, -6), glm::vec3(0, -0.2f, -6)}) {
        BodyDesc b;
        b.position = p;
        b.halfExtents = (p.x != 0.0f) ? glm::vec3(0.15f, 2.2f, 3.2f) : (p.z == -9.0f ? glm::vec3(3.2f, 2.2f, 0.15f) : glm::vec3(3.2f, 0.15f, 3.2f));
        b.userData = 1;
        physics.CreateBody(b);
    }
    wallMaterial = concrete;
    const OcclusionResult boxed = TraceOcclusion(ctx, {0, 1.5f, 0}, {0, 1.5f, -6});
    REPORT("source inside a closed concrete box: %.3f\n", boxed.gain);
    CHECK(boxed.gain < 0.1f);
    // Auto zone measure: concrete box -> reverberant, low damping.
    const ReverbParams p = MeasureZone(ctx, {0, 2, -6}, {2.8f, 1.9f, 2.8f});
    REPORT("measured room: size %.2f, damping %.2f, wet %.2f\n", p.roomSize, p.damping, p.wet);
    CHECK(p.wet > 0.3f && p.damping < 0.3f);
}

void TestRealtimeAndLifetime() {
    // Null device: real-time mixing on the audio thread with 64 voices for 3 s.
    {
        AudioEngine a;
        CHECK(a.Init(AudioOutput::Null, kRate, 2));
        RegisterBuiltinSounds(a);
        a.maxRealVoices = 64;
        for (int i = 0; i < 64; ++i) {
            EmitterDesc d;
            d.file = i % 3 ? "mage://rain_loop" : "mage://engine_loop";
            d.loop = true;
            d.position = {float(i % 8) * 3.0f - 12.0f, 0, -float(i / 8) * 3.0f};
            a.CreateEmitter(d);
        }
        for (int i = 0; i < 300; ++i) {
            a.Update(0.01f);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const AudioStats st = a.Stats();
        REPORT("real time, 64 voices: %llu callbacks of %.1f ms, mix avg %.3f ms, peak %.3f ms, late %llu\n", (unsigned long long)st.callbacks,
               st.periodMs, st.mixMs, st.mixPeakMs, (unsigned long long)st.lateCallbacks);
        CHECK(st.callbacks > 200);
        CHECK(st.lateCallbacks == 0);
        CHECK(st.mixPeakMs < st.periodMs);
        a.Shutdown();
    }
    // Repeated initialization / shutdown (null device), and the real device if this machine has one.
    for (int i = 0; i < 10; ++i) {
        AudioEngine a;
        CHECK(a.Init(AudioOutput::Null, kRate, 2));
        RegisterBuiltinSounds(a);
        a.Play("mage://impact/0");
        a.Update(0.01f);
        a.Shutdown();
        CHECK(!a.Ready());
    }
    int deviceOk = 0;
    for (int i = 0; i < 3; ++i) {
        AudioEngine a;
        if (a.Init(AudioOutput::Device)) {
            ++deviceOk;
            a.SetMasterVolume(0.0f); // silent
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            a.Shutdown();
        }
    }
    REPORT("playback device: initialized %d of 3 times\n", deviceOk);
}

// ------------------------------------------------------------------------------------- listening scenarios
void CaptureScenarios() {
    if (g_capture.empty()) return;
    std::filesystem::create_directories(g_capture);
    { // 01: a voice-like source circling the head once in 8 s
        Rig rig;
        const EmitterHandle h = rig.Source("mage://radio_loop", {0, 0, -3});
        Capture("01_circle_horizontal.wav", rig.Run(8.0f, [&](float t) {
            const float a = t / 8.0f * 2.0f * kPi;
            rig.audio.SetEmitterTransform(h, {3.0f * std::sin(a), 0, -3.0f * std::cos(a)}, {0, 0, 1});
        }));
    }
    { // 02: rising from below to above, in front
        Rig rig;
        const EmitterHandle h = rig.Source("test://noise", {0, -3, -1});
        Capture("02_elevation_sweep.wav", rig.Run(6.0f, [&](float t) {
            const float a = (t / 6.0f - 0.5f) * kPi;
            rig.audio.SetEmitterTransform(h, {0, 3.0f * std::sin(a), -3.0f * std::cos(a)}, {0, 0, 1});
        }));
    }
    { // 03: walking away from 2 m to 60 m
        Rig rig;
        const EmitterHandle h = rig.Source("mage://radio_loop", {1, 0, -2}, true, Attenuation::Inverse);
        Capture("03_distance_walk_away.wav", rig.Run(10.0f, [&](float t) { rig.audio.SetEmitterTransform(h, {1, 0, -2.0f - t * 5.8f}, {0, 0, 1}); }));
    }
    { // 04: a car passing at 25 m/s, 4 m to the right (Doppler)
        Rig rig;
        EnvironmentSystem env;
        env.Init(nullptr, {}, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        Capture("04_car_pass_doppler.wav", rig.Run(8.0f, [&](float t) {
            VehicleAudioInput in;
            in.position = {4, 0, -100.0f + t * 25.0f};
            in.velocity = {0, 0, 25};
            in.forward = {0, 0, 1};
            in.rpm = 3800;
            in.throttle = 0.7f;
            in.speedKmh = 90;
            ea.UpdateVehicle(1, in);
            env.Update(0.01f, {});
            ea.Update(0.01f, {0, 0, 0}, false);
        }));
    }
    { // 05: walking behind a wall: clear -> occluded -> clear (real geometry)
        Rig rig;
        PhysicsWorld physics;
        physics.Init(64, 1);
        BodyDesc wall;
        wall.position = {0, 2, -4};
        wall.halfExtents = {2.5f, 2, 0.15f};
        physics.CreateBody(wall);
        EnvironmentSystem env;
        env.Init(nullptr, {}, 0);
        AcousticContext ctx{&physics, &env, nullptr, nullptr};
        rig.audio.SetOcclusionQuery([&](const glm::vec3& a, const glm::vec3& b) { return TraceOcclusion(ctx, a, b); });
        EmitterDesc d;
        d.file = "mage://radio_loop";
        d.loop = true;
        d.position = {0, 1.5f, -8};
        d.attenuation.model = Attenuation::None;
        rig.audio.CreateEmitter(d);
        Capture("05_wall_occlusion_walk.wav", rig.Run(9.0f, [&](float t) { rig.audio.SetListener({-6.0f + t * 1.33f, 1.5f, 0}, {0, 0, -1}, {0, 1, 0}, {1.33f, 0, 0}); }));
    }
    { // 06: rain outside, walk into a room (indoor zone muffles the rain, adds room reverb to a radio)
        Rig rig;
        EnvironmentConfig cfg;
        cfg.weather = WeatherType::HeavyRain;
        EnvironmentSystem env;
        env.Init(nullptr, cfg, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        AcousticZoneDesc z;
        z.name = "room";
        z.min = {-4, 0, -14};
        z.max = {4, 3, -6};
        z.reverb = ReverbPreset("room");
        z.fade = 1.0f;
        rig.audio.AddZone(z);
        EmitterDesc d;
        d.file = "mage://radio_loop";
        d.loop = true;
        d.position = {2, 1.2f, -12};
        d.volume = 0.6f;
        rig.audio.CreateEmitter(d);
        Capture("06_rain_outdoor_to_indoor.wav", rig.Run(12.0f, [&](float t) {
            const glm::vec3 p(0, 1.6f, -t);
            rig.audio.SetListener(p, {0, 0, -1}, {0, 1, 0}, {0, 0, -1});
            env.Update(0.01f, p);
            ea.Update(0.01f, p, false);
        }));
    }
    { // 08: footsteps on every surface, dry then wet
        Rig rig;
        EnvironmentSystem env;
        env.Init(nullptr, {}, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        const char* surfaces[] = {"concrete", "asphalt", "wood", "metal", "grass", "gravel", "snow", "carpet"};
        int step = 0;
        Capture("08_footsteps_materials.wav", rig.Run(17.0f, [&](float t) {
            if (t >= step * 0.5f && step < 32) {
                FootstepEvent f;
                f.position = {(step % 2) ? 0.15f : -0.15f, -1.6f, -0.2f};
                f.surface = surfaces[step / 4];
                f.speed = 1.4f;
                ea.PlayFootstep(f);
                ++step;
            }
        }));
    }
    { // 09: lightning 1.3 km away: a click marks the flash, thunder follows ~3.8 s later
        Rig rig;
        EnvironmentSystem env;
        env.Init(nullptr, {}, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        bool struck = false;
        Capture("09_flash_then_thunder.wav", rig.Run(12.0f, [&](float t) {
            if (!struck && t > 0.5f) {
                struck = true;
                env.TriggerLightning({800, 0, -1000});
                rig.audio.Play("mage://impact/2", 0.4f); // marks the moment of the flash
            }
            env.Update(0.01f, {});
            ea.Update(0.01f, {0, 1.6f, 0}, false);
        }));
    }
    { // 10: tires at 60 km/h, dry road then wet road
        Rig rig;
        EnvironmentSystem env;
        env.Init(nullptr, {}, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        Capture("10_tires_dry_then_wet.wav", rig.Run(10.0f, [&](float t) {
            VehicleAudioInput in;
            in.position = {3, 0, -2};
            in.velocity = {0, 0, 0.1f};
            in.rpm = 2400;
            in.throttle = 0.3f;
            in.speedKmh = 60;
            in.wetness = t > 5.0f ? 1.0f : 0.0f;
            in.puddle = t > 5.0f ? 2.0f : 0.0f;
            ea.UpdateVehicle(1, in);
            ea.Update(0.01f, {0, 0, 0}, false);
        }));
    }
    { // 11: a loudspeaker turning away (sound cone with treble loss)
        Rig rig;
        EmitterDesc d;
        d.file = "mage://radio_loop";
        d.loop = true;
        d.position = {0, 0, -4};
        d.attenuation.model = Attenuation::None;
        d.cone = SoundCone{60, 180, 0.25f, 2500};
        const EmitterHandle h = rig.audio.CreateEmitter(d);
        Capture("11_cone_rotation.wav", rig.Run(8.0f, [&](float t) {
            const float a = t / 8.0f * 2.0f * kPi;
            rig.audio.SetEmitterTransform(h, {0, 0, -4}, {std::sin(a), 0, std::cos(a)});
        }));
    }
    { // 13: diving under water and back up
        Rig rig;
        EnvironmentConfig cfg;
        WaterBodyDesc w;
        w.min = {-50, -50};
        w.max = {50, 50};
        w.surfaceHeight = 0;
        w.bottomHeight = -10;
        cfg.water.push_back(w);
        EnvironmentSystem env;
        env.Init(nullptr, cfg, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        rig.Source("mage://radio_loop", {2, 0.5f, -3});
        Capture("13_underwater_dip.wav", rig.Run(9.0f, [&](float t) {
            const float y = t > 3.0f && t < 6.0f ? -1.5f : 1.0f;
            rig.audio.SetListener({0, y, 0}, {0, 0, -1}, {0, 1, 0}, {0, 0, 0});
            env.Update(0.01f, {});
            ea.Update(0.01f, {0, y, 0}, false);
        }));
    }
    { // 14: wind rising from calm to a gale (weather volumes)
        Rig rig;
        EnvironmentConfig cfg;
        cfg.clock.timeScale = 1.0f;
        EnvironmentSystem env;
        env.Init(nullptr, cfg, 0);
        EnvironmentAudio ea;
        ea.Init(rig.audio, env);
        WeatherState gale = WeatherPreset(WeatherType::Clear);
        gale.windSpeed = 22.0f;
        gale.gustiness = 0.8f;
        env.SetWeatherState(gale, 8.0f);
        Capture("14_wind_rising.wav", rig.Run(10.0f, [&](float) {
            env.Update(0.01f, {});
            ea.Update(0.01f, {0, 0, 0}, false);
        }));
    }
    std::printf("  listening scenarios written to %s\n", g_capture.string().c_str());
}

int main(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--capture") g_capture = argv[i + 1];
    TestDirections();
    TestImpulseAndReverb();
    TestAttenuationSweep();
    TestConeAndDoppler();
    TestLimiterAndUnderwater();
    TestOcclusionGeometry();
    TestRealtimeAndLifetime();
    CaptureScenarios();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
