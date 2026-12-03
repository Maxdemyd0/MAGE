// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "audio/SoundBank.h"
#include "audio/AudioEngine.h"
#include "core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

namespace mage {

namespace {

constexpr float kTau = 6.28318530718f;

struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t Next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float Uniform() { return static_cast<float>(Next() >> 8) / 16777216.0f; }   // 0..1
    float Noise() { return Uniform() * 2.0f - 1.0f; }                             // -1..1
};

struct OnePole {
    float a = 1.0f, y = 0.0f;
    OnePole(float hz, float sr) { a = 1.0f - std::exp(-kTau * hz / sr); }
    float Lp(float x) { y += a * (x - y); return y; }
    float Hp(float x) { y += a * (x - y); return x - y; }
};

// RBJ band-pass (constant 0 dB peak).
struct Biquad {
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    static Biquad BandPass(float hz, float q, float sr) {
        Biquad f;
        const float w = kTau * hz / sr, alpha = std::sin(w) / (2.0f * q), a0 = 1.0f + alpha;
        f.b0 = alpha / a0; f.b1 = 0.0f; f.b2 = -alpha / a0;
        f.a1 = -2.0f * std::cos(w) / a0; f.a2 = (1.0f - alpha) / a0;
        return f;
    }
    float Process(float x) {
        const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        return y;
    }
};

void Normalize(std::vector<float>& s, float peak) {
    float m = 0.0f;
    for (float v : s) m = std::max(m, std::fabs(v));
    if (m > 1e-6f) for (float& v : s) v *= peak / m;
}

// Seamless loop: crossfade the tail into the head, then drop the tail.
void MakeLoop(std::vector<float>& s, size_t fade) {
    fade = std::min(fade, s.size() / 3);
    const size_t n = s.size() - fade;
    for (size_t i = 0; i < fade; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(fade);
        s[i] = s[i] * std::sqrt(t) + s[n + i] * std::sqrt(1.0f - t);
    }
    s.resize(n);
}

float Env(float t, float attack, float decay) { // attack then exponential decay
    if (t < attack) return t / attack;
    return std::exp(-(t - attack) / decay);
}

std::vector<float> Footstep(const std::string& surface, int variant, float sr) {
    Rng rng(static_cast<uint32_t>(std::hash<std::string>{}(surface) * 31u + static_cast<uint32_t>(variant) * 7919u + 17u));
    const float len = surface == "grass" || surface == "snow" || surface == "water" ? 0.32f : 0.22f;
    std::vector<float> s(static_cast<size_t>(len * sr));
    const float pitchVar = 1.0f + (rng.Uniform() - 0.5f) * 0.12f;
    OnePole lp(surface == "carpet" ? 900.0f : surface == "snow" ? 2500.0f : 6000.0f, sr);
    OnePole hp(surface == "grass" ? 900.0f : 120.0f, sr);
    Biquad body = Biquad::BandPass((surface == "wood" ? 260.0f : surface == "metal" ? 520.0f : 140.0f) * pitchVar, 2.0f, sr);
    // Two impacts: heel, then toe ~45 ms later.
    const float toe = 0.035f + rng.Uniform() * 0.02f;
    float bubblePhase = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        const float hit = Env(t, 0.002f, 0.018f) + 0.7f * (t > toe ? Env(t - toe, 0.002f, 0.022f) : 0.0f);
        const float n = rng.Noise();
        float v = 0.0f;
        if (surface == "concrete" || surface == "asphalt" || surface == "glass") {
            v = lp.Lp(n) * hit * 0.9f + body.Process(n) * hit * 3.0f;
            if (surface == "asphalt") v *= 0.8f;
            if (surface == "glass") v += std::sin(kTau * 3100.0f * pitchVar * t) * Env(t, 0.001f, 0.03f) * 0.25f;
        } else if (surface == "wood") {
            v = body.Process(n) * hit * 5.0f + std::sin(kTau * 180.0f * pitchVar * t) * Env(t, 0.003f, 0.05f) * 0.6f + lp.Lp(n) * hit * 0.3f;
        } else if (surface == "metal") {
            const float ring = std::sin(kTau * 410.0f * pitchVar * t) + 0.6f * std::sin(kTau * 1130.0f * pitchVar * t) + 0.4f * std::sin(kTau * 2270.0f * pitchVar * t);
            v = ring * Env(t, 0.001f, 0.09f) * 0.45f + body.Process(n) * hit * 2.0f;
        } else if (surface == "grass") {
            const float swish = Env(t, 0.03f, 0.08f);
            v = hp.Hp(lp.Lp(n)) * swish * 0.8f + body.Process(n) * hit * 1.2f;
        } else if (surface == "dirt" || surface == "gravel") {
            const float density = surface == "gravel" ? 0.05f : 0.015f;
            const float grain = rng.Uniform() < density ? rng.Noise() * 2.0f : 0.0f;
            v = lp.Lp(grain) * Env(t, 0.004f, 0.06f) * 1.6f + body.Process(n) * hit * 2.2f;
        } else if (surface == "snow") {
            const float grain = rng.Uniform() < 0.08f ? rng.Noise() : 0.0f;
            v = lp.Lp(grain) * Env(t, 0.03f, 0.09f) * 2.5f + body.Process(n) * hit * 1.0f;
        } else if (surface == "water") {
            bubblePhase += kTau * (600.0f + 2600.0f * t) * pitchVar / sr; // rising bubble chirp
            v = hp.Hp(n) * Env(t, 0.004f, 0.07f) * 0.9f + std::sin(bubblePhase) * Env(t, 0.02f, 0.05f) * 0.35f;
        } else { // carpet / default
            v = lp.Lp(n) * hit * 1.2f + body.Process(n) * hit * 1.5f;
        }
        s[i] = v;
    }
    Normalize(s, 0.8f);
    return s;
}

std::vector<float> WetLayer(int variant, float sr) {
    Rng rng(9001u + static_cast<uint32_t>(variant));
    std::vector<float> s(static_cast<size_t>(0.25f * sr));
    OnePole hp(1800.0f, sr);
    float phase = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        phase += kTau * (900.0f + 2000.0f * t) / sr;
        s[i] = hp.Hp(rng.Noise()) * Env(t, 0.003f, 0.05f) + std::sin(phase) * Env(t, 0.015f, 0.04f) * 0.3f;
    }
    Normalize(s, 0.6f);
    return s;
}

std::vector<float> Rain(float sr) {
    Rng rng(4242);
    std::vector<float> s(static_cast<size_t>(5.0f * sr));
    OnePole lp(5000.0f, sr), hp(400.0f, sr), dropLp(3000.0f, sr);
    float pink = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        pink = 0.97f * pink + 0.03f * rng.Noise();
        const float bed = hp.Hp(lp.Lp(rng.Noise() * 0.6f + pink * 2.0f));
        const float drop = rng.Uniform() < 0.004f ? rng.Noise() * 3.0f : 0.0f;
        s[i] = bed * 0.5f + dropLp.Lp(drop);
    }
    MakeLoop(s, static_cast<size_t>(0.4f * sr));
    Normalize(s, 0.7f);
    return s;
}

std::vector<float> Wind(float sr) {
    Rng rng(777);
    std::vector<float> s(static_cast<size_t>(8.0f * sr));
    float brown = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        brown = std::clamp(brown + rng.Noise() * 0.02f, -1.0f, 1.0f) * 0.998f;
        const float gust = 0.55f + 0.45f * std::sin(kTau * 0.17f * t) * std::sin(kTau * 0.06f * t + 1.0f);
        s[i] = brown * gust;
    }
    // Moving resonance: band-pass sweeping with the gusts (filter state carried across blocks).
    std::vector<float> out(s.size());
    Biquad bp = Biquad::BandPass(400.0f, 1.2f, sr);
    for (size_t i = 0, block = 256; i < s.size(); i += block) {
        const float t = static_cast<float>(i) / sr;
        const Biquad c = Biquad::BandPass(250.0f + 350.0f * (0.5f + 0.5f * std::sin(kTau * 0.11f * t)), 1.2f, sr);
        bp.b0 = c.b0; bp.b1 = c.b1; bp.b2 = c.b2; bp.a1 = c.a1; bp.a2 = c.a2;
        for (size_t j = i; j < std::min(s.size(), i + block); ++j) out[j] = s[j] * 0.6f + bp.Process(s[j]) * 1.4f;
    }
    MakeLoop(out, static_cast<size_t>(1.0f * sr));
    Normalize(out, 0.7f);
    return out;
}

std::vector<float> Thunder(int variant, float sr) {
    Rng rng(31337u + static_cast<uint32_t>(variant) * 101u);
    const float len = 7.0f;
    std::vector<float> s(static_cast<size_t>(len * sr));
    OnePole crackLp(4000.0f, sr), rumbleLp(160.0f, sr), rumbleLp2(90.0f, sr);
    float amp = 1.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        if (i % 2400 == 0) amp = 0.4f + 0.6f * rng.Uniform(); // rolling peals
        const float crack = crackLp.Lp(rng.Noise()) * Env(t, 0.005f, 0.25f) * (variant == 0 ? 1.0f : 0.5f);
        const float rumble = rumbleLp2.Lp(rumbleLp.Lp(rng.Noise())) * Env(t, 0.3f, 2.2f) * amp * 14.0f;
        s[i] = crack + rumble;
    }
    Normalize(s, 0.95f);
    return s;
}

std::vector<float> City(float sr) {
    Rng rng(2024);
    std::vector<float> s(static_cast<size_t>(10.0f * sr));
    float brown = 0.0f;
    OnePole lp(700.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        brown = std::clamp(brown + rng.Noise() * 0.03f, -1.0f, 1.0f) * 0.997f;
        const float pass = 0.6f + 0.4f * std::sin(kTau * 0.09f * t) * std::sin(kTau * 0.23f * t);
        s[i] = lp.Lp(brown) * pass + rng.Noise() * 0.01f;
    }
    MakeLoop(s, static_cast<size_t>(1.0f * sr));
    Normalize(s, 0.6f);
    return s;
}

std::vector<float> Birds(float sr) {
    Rng rng(555);
    std::vector<float> s(static_cast<size_t>(9.0f * sr), 0.0f);
    for (int call = 0; call < 14; ++call) {
        const float start = rng.Uniform() * 8.2f, base = 2600.0f + rng.Uniform() * 2200.0f;
        const int notes = 2 + static_cast<int>(rng.Uniform() * 4.0f);
        float phase = 0.0f;
        for (int n = 0; n < notes; ++n) {
            const float ns = start + n * 0.11f, nl = 0.07f + rng.Uniform() * 0.04f, sweep = (rng.Uniform() - 0.3f) * 1800.0f;
            for (size_t i = static_cast<size_t>(ns * sr); i < std::min(s.size(), static_cast<size_t>((ns + nl) * sr)); ++i) {
                const float t = static_cast<float>(i) / sr - ns, u = t / nl;
                phase += kTau * (base + sweep * u + 300.0f * std::sin(kTau * 40.0f * t)) / sr;
                s[i] += std::sin(phase) * std::sin(3.14159f * u) * 0.3f;
            }
        }
    }
    MakeLoop(s, static_cast<size_t>(0.3f * sr));
    Normalize(s, 0.5f);
    return s;
}

std::vector<float> Crickets(float sr) {
    Rng rng(99);
    std::vector<float> s(static_cast<size_t>(6.0f * sr), 0.0f);
    for (int c = 0; c < 3; ++c) {
        const float f = 4300.0f + c * 350.0f, rate = 2.6f + c * 0.7f, offset = rng.Uniform();
        for (size_t i = 0; i < s.size(); ++i) {
            const float t = static_cast<float>(i) / sr;
            const float chirp = std::fmod(t * rate + offset, 1.0f) < 0.18f ? 1.0f : 0.0f;
            const float pulse = 0.5f + 0.5f * std::sin(kTau * 45.0f * t);
            s[i] += std::sin(kTau * f * t) * chirp * pulse * 0.25f;
        }
    }
    MakeLoop(s, static_cast<size_t>(0.2f * sr));
    Normalize(s, 0.4f);
    return s;
}

std::vector<float> WaterLap(float sr) {
    Rng rng(123);
    std::vector<float> s(static_cast<size_t>(7.0f * sr));
    OnePole lp(900.0f, sr), hp(150.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        const float wave = std::pow(0.5f + 0.5f * std::sin(kTau * 0.45f * t + std::sin(kTau * 0.13f * t)), 3.0f);
        s[i] = hp.Hp(lp.Lp(rng.Noise())) * (0.2f + wave);
    }
    MakeLoop(s, static_cast<size_t>(0.8f * sr));
    Normalize(s, 0.55f);
    return s;
}

std::vector<float> Underwater(float sr) {
    Rng rng(321);
    std::vector<float> s(static_cast<size_t>(6.0f * sr));
    OnePole lp(220.0f, sr), lp2(220.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        s[i] = lp2.Lp(lp.Lp(rng.Noise())) * (0.7f + 0.3f * std::sin(kTau * 0.3f * t));
        if (rng.Uniform() < 0.0003f) { // bubbles
            for (size_t k = 0; k < static_cast<size_t>(0.03f * sr) && i + k < s.size(); ++k)
                s[i + k] += std::sin(kTau * (500.0f + 9000.0f * k / sr) * k / sr) * 0.05f;
        }
    }
    MakeLoop(s, static_cast<size_t>(0.6f * sr));
    Normalize(s, 0.6f);
    return s;
}

std::vector<float> Splash(int variant, float sr) {
    Rng rng(808u + static_cast<uint32_t>(variant));
    std::vector<float> s(static_cast<size_t>(1.1f * sr));
    OnePole hp(700.0f, sr), lp(5000.0f, sr);
    float phase = 0.0f;
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        phase += kTau * (400.0f + 1500.0f * std::fmod(t * 7.0f, 1.0f)) / sr;
        s[i] = lp.Lp(hp.Hp(rng.Noise())) * Env(t, 0.01f, 0.25f) + std::sin(phase) * Env(t, 0.05f, 0.2f) * 0.2f;
    }
    Normalize(s, 0.85f);
    return s;
}

std::vector<float> Engine(float sr) {
    // 4-cylinder at 1800 rpm fires at 60 Hz: an integer number of cycles keeps the loop sample accurate.
    const float f0 = 60.0f;
    const size_t cycle = static_cast<size_t>(sr / f0);
    std::vector<float> s(cycle * 120);
    Rng rng(66);
    OnePole lp(1800.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        float v = 0.0f;
        for (int h = 1; h <= 12; ++h) v += std::sin(kTau * f0 * h * t + h * 0.7f) / (h * 0.8f);
        v += std::sin(kTau * f0 * 0.5f * t) * 0.6f; // half-order (crank) rumble
        const float pulse = std::pow(0.5f + 0.5f * std::cos(kTau * f0 * t), 6.0f);
        s[i] = lp.Lp(v * (0.6f + 0.4f * pulse) + rng.Noise() * 0.15f * pulse);
    }
    Normalize(s, 0.7f);
    return s;
}

std::vector<float> TireLoop(int kind, float sr) { // 0 roll, 1 wet hiss, 2 skid squeal
    Rng rng(4000u + static_cast<uint32_t>(kind));
    std::vector<float> s(static_cast<size_t>(3.0f * sr));
    OnePole lp(kind == 0 ? 400.0f : 9000.0f, sr), hp(kind == 1 ? 1500.0f : 60.0f, sr);
    Biquad squeal = Biquad::BandPass(1150.0f, 12.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        const float n = rng.Noise();
        if (kind == 0) s[i] = lp.Lp(n) * (0.8f + 0.2f * std::sin(kTau * 7.0f * t));
        else if (kind == 1) s[i] = hp.Hp(lp.Lp(n));
        else s[i] = squeal.Process(n) * (0.7f + 0.3f * std::sin(kTau * 13.0f * t)) + std::sin(kTau * (1150.0f + 40.0f * std::sin(kTau * 6.0f * t)) * t) * 0.05f;
    }
    MakeLoop(s, static_cast<size_t>(0.3f * sr));
    Normalize(s, 0.7f);
    return s;
}

std::vector<float> Radio(float sr) {
    // Four bars of a simple chord progression with a beat: a recognizable positional source.
    const float bpm = 100.0f, beat = 60.0f / bpm;
    std::vector<float> s(static_cast<size_t>(16.0f * beat * sr), 0.0f);
    const float chords[4][3] = {{261.6f, 329.6f, 392.0f}, {220.0f, 261.6f, 329.6f}, {174.6f, 220.0f, 261.6f}, {196.0f, 246.9f, 293.7f}};
    Rng rng(1);
    OnePole lp(2500.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        const int bar = static_cast<int>(t / (4.0f * beat)) % 4;
        const float bt = std::fmod(t, beat);
        float v = 0.0f;
        for (float f : chords[bar]) v += std::sin(kTau * f * t) * 0.18f + std::sin(kTau * f * 2.0f * t) * 0.04f;
        v *= 0.6f + 0.4f * Env(bt, 0.01f, 0.4f);
        v += std::sin(kTau * 55.0f * t * (1.0f + 2.0f * std::exp(-bt * 30.0f))) * Env(bt, 0.002f, 0.12f) * 0.7f; // kick
        if (std::fmod(t + beat * 0.5f, beat) < 0.05f) v += rng.Noise() * 0.12f * Env(std::fmod(t + beat * 0.5f, beat), 0.001f, 0.02f);
        s[i] = lp.Lp(v);
    }
    Normalize(s, 0.6f);
    return s;
}

std::vector<float> Impact(int variant, float sr) {
    Rng rng(600u + static_cast<uint32_t>(variant));
    std::vector<float> s(static_cast<size_t>(0.5f * sr));
    Biquad body = Biquad::BandPass(120.0f + variant * 90.0f, 1.5f, sr);
    OnePole lp(3000.0f, sr);
    for (size_t i = 0; i < s.size(); ++i) {
        const float t = static_cast<float>(i) / sr;
        const float n = rng.Noise();
        s[i] = body.Process(n) * Env(t, 0.001f, 0.08f) * 6.0f + lp.Lp(n) * Env(t, 0.001f, 0.02f);
    }
    Normalize(s, 0.9f);
    return s;
}

} // namespace

const std::vector<std::string>& FootstepSurfaces() {
    static const std::vector<std::string> s = {"concrete", "asphalt", "wood", "metal", "grass", "dirt", "gravel", "water", "snow", "carpet", "glass"};
    return s;
}

std::vector<SynthSound> SynthesizeSoundBank(uint32_t sampleRate) {
    const float sr = static_cast<float>(sampleRate);
    std::vector<SynthSound> bank;
    for (const std::string& surface : FootstepSurfaces())
        for (int i = 0; i < 4; ++i) bank.push_back({std::format("mage://footstep/{}/{}", surface, i), Footstep(surface, i, sr), false});
    for (int i = 0; i < 4; ++i) bank.push_back({std::format("mage://footstep/wet/{}", i), WetLayer(i, sr), false});
    bank.push_back({"mage://rain_loop", Rain(sr), true});
    bank.push_back({"mage://wind_loop", Wind(sr), true});
    for (int i = 0; i < 3; ++i) bank.push_back({std::format("mage://thunder/{}", i), Thunder(i, sr), false});
    bank.push_back({"mage://city_loop", City(sr), true});
    bank.push_back({"mage://birds_loop", Birds(sr), true});
    bank.push_back({"mage://crickets_loop", Crickets(sr), true});
    bank.push_back({"mage://water_lap_loop", WaterLap(sr), true});
    bank.push_back({"mage://underwater_loop", Underwater(sr), true});
    for (int i = 0; i < 3; ++i) bank.push_back({std::format("mage://splash/{}", i), Splash(i, sr), false});
    bank.push_back({"mage://engine_loop", Engine(sr), true});
    bank.push_back({"mage://tire_roll_loop", TireLoop(0, sr), true});
    bank.push_back({"mage://tire_wet_loop", TireLoop(1, sr), true});
    bank.push_back({"mage://tire_skid_loop", TireLoop(2, sr), true});
    bank.push_back({"mage://radio_loop", Radio(sr), true});
    for (int i = 0; i < 3; ++i) bank.push_back({std::format("mage://impact/{}", i), Impact(i, sr), false});
    {
        std::vector<float> tone(static_cast<size_t>(sr)); // exactly 1000 cycles
        for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.5f * std::sin(kTau * 1000.0f * static_cast<float>(i) / sr);
        bank.push_back({"mage://tone_loop", std::move(tone), true});
    }
    return bank;
}

int RegisterBuiltinSounds(AudioEngine& audio) {
    if (!audio.Ready()) return 0;
    int n = 0;
    for (SynthSound& s : SynthesizeSoundBank(audio.SampleRate()))
        if (!audio.HasSound(s.name) && audio.RegisterSound(s.name, std::move(s.samples), 1, audio.SampleRate())) ++n;
    return n;
}

bool WriteWav(const std::filesystem::path& file, const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate) {
    FILE* f = nullptr;
#if defined(_WIN32)
    if (_wfopen_s(&f, file.c_str(), L"wb") != 0) f = nullptr;
#else
    f = std::fopen(file.c_str(), "wb");
#endif
    if (!f) return false;
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * 2), riff = 36 + dataBytes, fmtLen = 16, byteRate = sampleRate * channels * 2;
    const uint16_t pcm = 1, ch = static_cast<uint16_t>(channels), align = static_cast<uint16_t>(channels * 2), bits = 16;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtLen, 4, 1, f); std::fwrite(&pcm, 2, 1, f); std::fwrite(&ch, 2, 1, f); std::fwrite(&sampleRate, 4, 1, f);
    std::fwrite(&byteRate, 4, 1, f); std::fwrite(&align, 2, 1, f); std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&dataBytes, 4, 1, f);
    std::vector<int16_t> pcm16(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) pcm16[i] = static_cast<int16_t>(std::lround(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f));
    std::fwrite(pcm16.data(), 2, pcm16.size(), f);
    std::fclose(f);
    return true;
}

} // namespace mage
