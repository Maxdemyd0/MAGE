// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "audio/AudioEngine.h"
#include "core/Log.h"

#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <unordered_map>

namespace mage {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr uint32_t kMaxChannels = 8;
constexpr uint32_t kDelayRing = 128;     // > max ITD + pinna delay at 96 kHz

float OnePoleCoefficient(float hz, float sampleRate) {
    hz = std::clamp(hz, 20.0f, sampleRate * 0.49f);
    return 1.0f - std::exp(-2.0f * kPi * hz / sampleRate);
}

// Angle of a speaker on the horizontal plane (degrees, 0 front, positive right), < -900 = no direction.
float SpeakerAngle(ma_channel c) {
    switch (c) {
        case MA_CHANNEL_FRONT_LEFT: return -30.0f;
        case MA_CHANNEL_FRONT_RIGHT: return 30.0f;
        case MA_CHANNEL_FRONT_CENTER: return 0.0f;
        case MA_CHANNEL_SIDE_LEFT: return -90.0f;
        case MA_CHANNEL_SIDE_RIGHT: return 90.0f;
        case MA_CHANNEL_BACK_LEFT: return -145.0f;
        case MA_CHANNEL_BACK_RIGHT: return 145.0f;
        case MA_CHANNEL_BACK_CENTER: return 180.0f;
        case MA_CHANNEL_MONO: return 0.0f;
        default: return -1000.0f; // LFE and the rest
    }
}

// ============================================================================ Voice node
// One mono input (the emitter), two outputs: dry (to its bus) and the reverb send.
struct VoiceNode {
    ma_node_base base; // must stay first
    uint32_t channels = 2;
    float sampleRate = 48000.0f;
    bool binaural = true;
    float speakerAngles[kMaxChannels]{};
    // Targets written by the main thread.
    std::atomic<float> gain{0.0f}, send{0.0f}, spread{0.0f}, lowpassHz{20000.0f};
    std::atomic<float> delayL{0.0f}, delayR{0.0f}, alphaL{1.0f}, alphaR{1.0f}; // samples / Brown-Duda alpha
    std::atomic<float> pinnaDelay{2.0f}, pinnaGain{0.0f}, rear{0.0f};
    std::atomic<float> azimuth{0.0f};                                         // degrees, speakers mode
    // Audio thread state.
    bool primed = false;
    float cGain = 0, cSend = 0, cSpread = 0, cLp = 1, cDL = 0, cDR = 0, cAL = 1, cAR = 1, cPinD = 2, cPinG = 0, cRear = 0;
    float cSpk[kMaxChannels]{};
    float lpState = 0, lpState2 = 0;
    float ring[kDelayRing]{};
    uint32_t writePos = 0;
    float hsXL = 0, hsYL = 0, hsXR = 0, hsYR = 0, rearL = 0, rearR = 0;
};

void SpeakerGains(const VoiceNode& n, float azimuthDeg, float* out) {
    // Pairwise constant-power panning between the two speakers that enclose the direction.
    int best = -1, second = -1;
    float bestD = 1e9f, secondD = 1e9f;
    for (uint32_t c = 0; c < n.channels; ++c) {
        out[c] = 0.0f;
        if (n.speakerAngles[c] < -900.0f) continue;
        float d = std::fabs(std::remainder(azimuthDeg - n.speakerAngles[c], 360.0f));
        if (d < bestD) { second = best; secondD = bestD; best = static_cast<int>(c); bestD = d; }
        else if (d < secondD) { second = static_cast<int>(c); secondD = d; }
    }
    if (best < 0) return;
    if (second < 0 || bestD < 0.01f) { out[best] = 1.0f; return; }
    const float t = bestD / std::max(bestD + secondD, 1e-3f); // 0 at best
    out[best] = std::cos(t * kPi * 0.5f);
    out[second] = std::sin(t * kPi * 0.5f);
}

void VoiceProcess(ma_node* node, const float** ppIn, ma_uint32* pFrameCountIn, float** ppOut, ma_uint32* pFrameCountOut) {
    VoiceNode& n = *reinterpret_cast<VoiceNode*>(node);
    const uint32_t frames = *pFrameCountOut;
    const uint32_t C = n.channels;
    const float* in = ppIn ? ppIn[0] : nullptr;
    float* dry = ppOut[0];
    float* wet = ppOut[1];
    (void)pFrameCountIn;

    const float tGain = n.gain.load(std::memory_order_relaxed), tSend = n.send.load(std::memory_order_relaxed);
    const float tSpread = n.spread.load(std::memory_order_relaxed);
    const float tLp = OnePoleCoefficient(n.lowpassHz.load(std::memory_order_relaxed), n.sampleRate);
    const float tDL = n.delayL.load(std::memory_order_relaxed), tDR = n.delayR.load(std::memory_order_relaxed);
    const float tAL = n.alphaL.load(std::memory_order_relaxed), tAR = n.alphaR.load(std::memory_order_relaxed);
    const float tPinD = n.pinnaDelay.load(std::memory_order_relaxed), tPinG = n.pinnaGain.load(std::memory_order_relaxed);
    const float tRear = n.rear.load(std::memory_order_relaxed);
    float tSpk[kMaxChannels]{};
    if (!n.binaural) SpeakerGains(n, n.azimuth.load(std::memory_order_relaxed), tSpk);
    if (!n.primed) { // first block: no ramp from silence-state values
        n.cGain = tGain; n.cSend = tSend; n.cSpread = tSpread; n.cLp = tLp; n.cDL = tDL; n.cDR = tDR;
        n.cAL = tAL; n.cAR = tAR; n.cPinD = tPinD; n.cPinG = tPinG; n.cRear = tRear;
        std::copy(tSpk, tSpk + kMaxChannels, n.cSpk);
        n.primed = true;
    }
    const float inv = frames ? 1.0f / static_cast<float>(frames) : 0.0f;
    const float dGain = (tGain - n.cGain) * inv, dSend = (tSend - n.cSend) * inv, dSpread = (tSpread - n.cSpread) * inv;
    const float dLp = (tLp - n.cLp) * inv, dDL = (tDL - n.cDL) * inv, dDR = (tDR - n.cDR) * inv;
    const float dPinD = (tPinD - n.cPinD) * inv, dPinG = (tPinG - n.cPinG) * inv, dRear = (tRear - n.cRear) * inv;

    // Head-shadow filters (Brown-Duda one-pole/one-zero, bilinear): coefficients at the block's end.
    const float K = n.sampleRate / (343.0f / 0.0875f);
    auto shadow = [K](float alpha, float& b0, float& b1, float& a1) {
        b0 = (1.0f + alpha * K) / (1.0f + K);
        b1 = (1.0f - alpha * K) / (1.0f + K);
        a1 = (1.0f - K) / (1.0f + K);
    };
    float b0L, b1L, a1L, b0R, b1R, a1R;
    shadow(0.5f * (n.cAL + tAL), b0L, b1L, a1L);
    shadow(0.5f * (n.cAR + tAR), b0R, b1R, a1R);
    const float rearCoef = OnePoleCoefficient(3500.0f, n.sampleRate);

    auto readRing = [&n](float delay) {
        float pos = static_cast<float>(n.writePos) - delay;
        while (pos < 0.0f) pos += static_cast<float>(kDelayRing);
        const uint32_t i0 = static_cast<uint32_t>(pos) % kDelayRing;
        const uint32_t i1 = (i0 + 1) % kDelayRing;
        const float f = pos - std::floor(pos);
        return n.ring[i0] + (n.ring[i1] - n.ring[i0]) * f;
    };

    for (uint32_t i = 0; i < frames; ++i) {
        float x = in ? in[i] : 0.0f;
        // Occlusion + air absorption + cone: two cascaded one-pole low-passes.
        n.lpState += n.cLp * (x - n.lpState);
        n.lpState2 += n.cLp * (n.lpState - n.lpState2);
        x = n.lpState2;
        const float g = n.cGain;
        for (uint32_t c = 0; c < C; ++c) wet[i * C + c] = (c < 2 || C == 1) ? x * g * n.cSend : 0.0f;

        if (n.binaural && C >= 2) {
            n.ring[n.writePos] = x;
            float l = readRing(n.cDL), r = readRing(n.cDR);
            // Pinna reflection (elevation / front-back cue).
            l += n.cPinG * readRing(n.cDL + n.cPinD);
            r += n.cPinG * readRing(n.cDR + n.cPinD);
            n.writePos = (n.writePos + 1) % kDelayRing;
            const float yl = b0L * l + b1L * n.hsXL - a1L * n.hsYL;
            n.hsXL = l; n.hsYL = yl;
            const float yr = b0R * r + b1R * n.hsXR - a1R * n.hsYR;
            n.hsXR = r; n.hsYR = yr;
            // Sources behind the head lose some treble (pinna shadow).
            n.rearL += rearCoef * (yl - n.rearL);
            n.rearR += rearCoef * (yr - n.rearR);
            const float el = yl + n.cRear * (n.rearL - yl);
            const float er = yr + n.cRear * (n.rearR - yr);
            const float omni = x * 0.7071f;
            dry[i * C + 0] = g * (omni * n.cSpread + el * (1.0f - n.cSpread));
            dry[i * C + 1] = g * (omni * n.cSpread + er * (1.0f - n.cSpread));
            for (uint32_t c = 2; c < C; ++c) dry[i * C + c] = 0.0f;
        } else {
            const float omni = x / std::sqrt(static_cast<float>(std::max(C, 1u)));
            for (uint32_t c = 0; c < C; ++c) {
                const float spk = n.cSpk[c] + (tSpk[c] - n.cSpk[c]) * (static_cast<float>(i) * inv);
                dry[i * C + c] = g * (omni * n.cSpread + x * spk * (1.0f - n.cSpread));
            }
        }
        n.cGain += dGain; n.cSend += dSend; n.cSpread += dSpread; n.cLp += dLp; n.cDL += dDL; n.cDR += dDR;
        n.cPinD += dPinD; n.cPinG += dPinG; n.cRear += dRear;
    }
    n.cAL = tAL; n.cAR = tAR;
    std::copy(tSpk, tSpk + kMaxChannels, n.cSpk);
    n.cGain = tGain; n.cSend = tSend; n.cSpread = tSpread; n.cLp = tLp; n.cDL = tDL; n.cDR = tDR;
    n.cPinD = tPinD; n.cPinG = tPinG; n.cRear = tRear;
}

ma_node_vtable kVoiceVtable = {VoiceProcess, nullptr, 1, 2, 0};

// ============================================================================ Reverb node (Freeverb)
struct Comb {
    std::vector<float> buf;
    size_t pos = 0;
    float store = 0;
    float Process(float x, float feedback, float damp) {
        const float y = buf[pos];
        store = y * (1.0f - damp) + store * damp;
        buf[pos] = x + store * feedback;
        if (++pos >= buf.size()) pos = 0;
        return y;
    }
};
struct Allpass {
    std::vector<float> buf;
    size_t pos = 0;
    float Process(float x) {
        const float b = buf[pos];
        buf[pos] = x + b * 0.5f;
        if (++pos >= buf.size()) pos = 0;
        return b - x;
    }
};

struct ReverbNode {
    ma_node_base base;
    uint32_t channels = 2;
    float sampleRate = 48000.0f;
    std::atomic<float> roomSize{0.3f}, damping{0.5f}, wet{0.1f}, width{1.0f}, preDelayMs{8.0f};
    float cRoom = 0.3f, cDamp = 0.5f, cWet = 0.1f, cWidth = 1.0f;
    Comb combs[2][8];
    Allpass allpasses[2][4];
    std::vector<float> pre;  // stereo interleaved pre-delay line
    size_t prePos = 0;
};

void ReverbProcess(ma_node* node, const float** ppIn, ma_uint32*, float** ppOut, ma_uint32* pFrameCountOut) {
    ReverbNode& n = *reinterpret_cast<ReverbNode*>(node);
    const uint32_t frames = *pFrameCountOut, C = n.channels;
    const float* in = ppIn ? ppIn[0] : nullptr;
    float* out = ppOut[0];
    const float tRoom = n.roomSize.load(std::memory_order_relaxed), tDamp = n.damping.load(std::memory_order_relaxed);
    const float tWet = n.wet.load(std::memory_order_relaxed), tWidth = n.width.load(std::memory_order_relaxed);
    const size_t preFrames = n.pre.size() / 2;
    const size_t delay = std::min(preFrames - 1, static_cast<size_t>(std::max(0.0f, n.preDelayMs.load(std::memory_order_relaxed)) * 0.001f * n.sampleRate));
    const float inv = frames ? 1.0f / static_cast<float>(frames) : 0.0f;
    for (uint32_t i = 0; i < frames; ++i) {
        const float t = static_cast<float>(i) * inv;
        const float room = n.cRoom + (tRoom - n.cRoom) * t, damp = n.cDamp + (tDamp - n.cDamp) * t;
        const float wet = n.cWet + (tWet - n.cWet) * t, width = n.cWidth + (tWidth - n.cWidth) * t;
        const float feedback = room * 0.28f + 0.7f, d = damp * 0.4f;
        float inL = in ? in[i * C] : 0.0f, inR = in ? in[i * C + (C > 1 ? 1 : 0)] : 0.0f;
        // Pre-delay.
        n.pre[n.prePos * 2] = inL;
        n.pre[n.prePos * 2 + 1] = inR;
        const size_t rp = (n.prePos + preFrames - delay) % preFrames;
        inL = n.pre[rp * 2];
        inR = n.pre[rp * 2 + 1];
        n.prePos = (n.prePos + 1) % preFrames;
        const float input = (inL + inR) * 0.015f;
        float outL = 0, outR = 0;
        for (int k = 0; k < 8; ++k) {
            outL += n.combs[0][k].Process(input, feedback, d);
            outR += n.combs[1][k].Process(input, feedback, d);
        }
        for (int k = 0; k < 4; ++k) {
            outL = n.allpasses[0][k].Process(outL);
            outR = n.allpasses[1][k].Process(outR);
        }
        const float wet1 = wet * (width * 0.5f + 0.5f) * 3.0f, wet2 = wet * ((1.0f - width) * 0.5f) * 3.0f;
        const float l = outL * wet1 + outR * wet2, r = outR * wet1 + outL * wet2;
        for (uint32_t c = 0; c < C; ++c) out[i * C + c] = c == 0 ? l : c == 1 ? r : (c >= 4 ? (c % 2 ? r : l) * 0.7f : 0.0f);
        if (C == 1) out[i] = 0.5f * (l + r);
    }
    n.cRoom = tRoom; n.cDamp = tDamp; n.cWet = tWet; n.cWidth = tWidth;
}
ma_node_vtable kReverbVtable = {ReverbProcess, nullptr, 1, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT};

// ============================================================================ Master node (low-pass)
struct MasterNode {
    ma_node_base base;
    uint32_t channels = 2;
    float sampleRate = 48000.0f;
    std::atomic<float> lowpassHz{20000.0f};
    float cCoef = 1.0f;
    float s1[kMaxChannels]{}, s2[kMaxChannels]{};
    // Peak limiter (-1 dBFS): instant attack, 80 ms release, so the output never clips.
    float envelope = 0.0f;
    std::atomic<float> minGain{1.0f};          // lowest gain since the last Stats() read
    std::atomic<uint64_t> overs{0};            // output samples above full scale (should stay 0)
};
void MasterProcess(ma_node* node, const float** ppIn, ma_uint32*, float** ppOut, ma_uint32* pFrameCountOut) {
    MasterNode& n = *reinterpret_cast<MasterNode*>(node);
    const uint32_t frames = *pFrameCountOut, C = n.channels;
    const float hz = n.lowpassHz.load(std::memory_order_relaxed);
    const float target = hz >= 19999.0f ? 1.0f : OnePoleCoefficient(hz, n.sampleRate);
    const float inv = frames ? 1.0f / static_cast<float>(frames) : 0.0f;
    const float* in = ppIn[0];
    float* out = ppOut[0];
    const float threshold = 0.891f;
    const float release = std::exp(-1.0f / (0.08f * n.sampleRate));
    float minGain = 1.0f;
    uint64_t overs = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        const float a = n.cCoef + (target - n.cCoef) * (static_cast<float>(i) * inv);
        float peak = 0.0f;
        for (uint32_t c = 0; c < C; ++c) {
            float x = in[i * C + c];
            n.s1[c] += a * (x - n.s1[c]);
            n.s2[c] += a * (n.s1[c] - n.s2[c]);
            const float y = a >= 0.999f ? x : n.s2[c];
            out[i * C + c] = y;
            peak = std::max(peak, std::fabs(y));
        }
        n.envelope = std::max(peak, n.envelope * release);
        const float g = n.envelope > threshold ? threshold / n.envelope : 1.0f;
        minGain = std::min(minGain, g);
        for (uint32_t c = 0; c < C; ++c) {
            out[i * C + c] *= g;
            if (std::fabs(out[i * C + c]) > 1.0f) ++overs;
        }
    }
    n.cCoef = target;
    float prev = n.minGain.load(std::memory_order_relaxed);
    while (minGain < prev && !n.minGain.compare_exchange_weak(prev, minGain)) {}
    if (overs) n.overs.fetch_add(overs, std::memory_order_relaxed);
}
ma_node_vtable kMasterVtable = {MasterProcess, nullptr, 1, 1, 0};

std::filesystem::path Utf8Path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

float ZoneWeight(const AcousticZoneDesc& z, const glm::vec3& p) {
    const glm::vec3 inside = glm::min(p - z.min, z.max - p);
    const float depth = std::min({inside.x, inside.y, inside.z});
    if (depth <= 0.0f) return 0.0f;
    return z.fade > 0.0f ? std::clamp(depth / z.fade, 0.0f, 1.0f) : 1.0f;
}

} // namespace

// ============================================================================ Public math
const char* AudioBusName(AudioBus bus) {
    static const char* names[] = {"Music", "Effects", "Ambience", "Voice", "UI", "Vehicles", "Footsteps"};
    const auto i = static_cast<size_t>(bus);
    return i < std::size(names) ? names[i] : "?";
}

float EvaluateAttenuation(const AttenuationCurve& c, float distance) {
    const float d = std::max(distance, 0.0f);
    const float mn = std::max(c.minDistance, 0.01f), mx = std::max(c.maxDistance, mn + 0.01f);
    float g = 1.0f;
    switch (c.model) {
        case Attenuation::None: return 1.0f;
        case Attenuation::Inverse:
            g = d <= mn ? 1.0f : mn / (mn + c.rolloff * (std::min(d, mx) - mn));
            break;
        case Attenuation::Linear:
            g = 1.0f - c.rolloff * (std::clamp(d, mn, mx) - mn) / (mx - mn);
            break;
        case Attenuation::Exponential:
            g = d <= mn ? 1.0f : std::pow(std::min(d, mx) / mn, -c.rolloff);
            break;
        case Attenuation::Custom: {
            if (c.points.empty()) return 1.0f;
            if (d <= c.points.front().x) return c.points.front().y;
            for (size_t i = 1; i < c.points.size(); ++i)
                if (d <= c.points[i].x) {
                    const glm::vec2 a = c.points[i - 1], b = c.points[i];
                    return a.y + (b.y - a.y) * (d - a.x) / std::max(b.x - a.x, 1e-4f);
                }
            return c.points.back().y;
        }
    }
    // Every model reaches silence at maxDistance (soft fade over its last 10 %), so far emitters cull.
    const float fadeStart = mx * 0.9f;
    if (d > fadeStart) g *= std::clamp((mx - d) / (mx - fadeStart), 0.0f, 1.0f);
    return std::clamp(g, 0.0f, 1.0f);
}

float EvaluateCone(const SoundCone& cone, const glm::vec3& forward, const glm::vec3& toListener, float* lowpassHz) {
    if (lowpassHz) *lowpassHz = 20000.0f;
    if (cone.innerAngleDeg >= 360.0f) return 1.0f;
    const float fl = glm::length(forward), tl = glm::length(toListener);
    if (fl < 1e-5f || tl < 1e-5f) return 1.0f;
    const float angle = glm::degrees(std::acos(std::clamp(glm::dot(forward / fl, toListener / tl), -1.0f, 1.0f)));
    const float inner = cone.innerAngleDeg * 0.5f, outer = std::max(cone.outerAngleDeg * 0.5f, inner + 1e-3f);
    const float t = std::clamp((angle - inner) / (outer - inner), 0.0f, 1.0f);
    if (lowpassHz) *lowpassHz = 20000.0f + (cone.outerLowpassHz - 20000.0f) * t;
    return 1.0f + (cone.outerGain - 1.0f) * t;
}

float DopplerFactor(const glm::vec3& listener, const glm::vec3& listenerVelocity, const glm::vec3& source,
                    const glm::vec3& sourceVelocity, float c, float scale) {
    const glm::vec3 d = listener - source;
    const float len = glm::length(d);
    if (len < 1e-4f || scale <= 0.0f) return 1.0f;
    const glm::vec3 u = d / len; // source -> listener
    const float vl = std::clamp(glm::dot(listenerVelocity, u) * scale, -0.9f * c, 0.9f * c);
    const float vs = std::clamp(glm::dot(sourceVelocity, u) * scale, -0.9f * c, 0.9f * c);
    return std::clamp((c - vl) / (c - vs), 0.25f, 4.0f);
}

BinauralCues ComputeBinauralCues(const glm::vec3& dirIn, float a) {
    BinauralCues cues{};
    const float len = glm::length(dirIn);
    const glm::vec3 dir = len > 1e-5f ? dirIn / len : glm::vec3(0, 0, -1);
    cues.azimuth = glm::degrees(std::atan2(dir.x, -dir.z));
    cues.elevation = glm::degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f)));
    const float c = 343.0f;
    auto ear = [&](const glm::vec3& axis, float& delay, float& alpha) {
        const float theta = std::acos(std::clamp(glm::dot(dir, axis), -1.0f, 1.0f)); // 0 = at the ear
        const float t = theta < kPi * 0.5f ? -(a / c) * std::cos(theta) : (a / c) * (theta - kPi * 0.5f);
        delay = t + a / c;
        const float amin = 0.1f, thetaMin = glm::radians(150.0f);
        alpha = (1.0f + amin * 0.5f) + (1.0f - amin * 0.5f) * std::cos(theta / thetaMin * kPi);
    };
    ear(glm::vec3(-1, 0, 0), cues.delayLeft, cues.alphaLeft);
    ear(glm::vec3(1, 0, 0), cues.delayRight, cues.alphaRight);
    return cues;
}

ReverbParams ReverbPreset(const std::string& name) {
    ReverbParams p;
    if (name == "outdoor") { p.roomSize = 0.15f; p.damping = 0.7f; p.wet = 0.05f; p.preDelayMs = 20.0f; }
    else if (name == "street") { p.roomSize = 0.45f; p.damping = 0.55f; p.wet = 0.14f; p.preDelayMs = 25.0f; }
    else if (name == "room") { p.roomSize = 0.45f; p.damping = 0.45f; p.wet = 0.22f; p.preDelayMs = 4.0f; p.outdoorGain = 0.35f; p.outdoorLowpassHz = 900.0f; }
    else if (name == "hall") { p.roomSize = 0.82f; p.damping = 0.3f; p.wet = 0.3f; p.preDelayMs = 18.0f; p.outdoorGain = 0.3f; p.outdoorLowpassHz = 700.0f; }
    else if (name == "garage") { p.roomSize = 0.7f; p.damping = 0.15f; p.wet = 0.34f; p.preDelayMs = 10.0f; p.outdoorGain = 0.45f; p.outdoorLowpassHz = 1400.0f; }
    else if (name == "tunnel") { p.roomSize = 0.9f; p.damping = 0.2f; p.wet = 0.4f; p.preDelayMs = 30.0f; p.outdoorGain = 0.6f; p.outdoorLowpassHz = 2500.0f; }
    else if (name == "underwater") { p.roomSize = 0.6f; p.damping = 0.9f; p.wet = 0.35f; p.preDelayMs = 2.0f; p.outdoorGain = 0.15f; p.outdoorLowpassHz = 500.0f; }
    return p;
}

ReverbParams LerpReverb(const ReverbParams& a, const ReverbParams& b, float t) {
    auto l = [t](float x, float y) { return x + (y - x) * t; };
    ReverbParams r;
    r.roomSize = l(a.roomSize, b.roomSize);
    r.damping = l(a.damping, b.damping);
    r.wet = l(a.wet, b.wet);
    r.width = l(a.width, b.width);
    r.preDelayMs = l(a.preDelayMs, b.preDelayMs);
    r.outdoorGain = l(a.outdoorGain, b.outdoorGain);
    // Interpolate the cutoff in the log domain (perceptual).
    r.outdoorLowpassHz = std::exp(l(std::log(std::max(a.outdoorLowpassHz, 20.0f)), std::log(std::max(b.outdoorLowpassHz, 20.0f))));
    return r;
}

// ============================================================================ Impl
struct Emitter {
    EmitterDesc desc;
    std::filesystem::path resolved; // file on disk (empty for registered sounds)
    bool registered = false;
    bool streaming = false;
    bool playing = false, paused = false, finished = false;
    bool real = false;
    std::unique_ptr<ma_sound> sound;
    std::unique_ptr<VoiceNode> node;
    bool started = false;           // sound started on the audio thread
    bool pendingSeek = false;
    uint64_t seekFrame = 0;
    double cursor = 0.0;            // source frames (virtual cursor)
    uint64_t lengthFrames = 0;      // 0 = unknown yet
    float sourceRate = 0.0f;
    float audibility = 0.0f;
    float occlusionGain = 1.0f, occlusionLp = 20000.0f;   // smoothed
    float targetOcclusionGain = 1.0f, targetOcclusionLp = 20000.0f;
    bool occlusionKnown = false;
    float extraLowpass = 20000.0f;
    float doppler = 1.0f;
    float virtualSeconds = 0.0f;
    uint64_t startAtFrame = 0;      // engine time for delayed starts
};

struct RegisteredSound {
    std::vector<float> samples;
    uint32_t channels = 1, sampleRate = 48000;
};

struct AudioEngine::Impl {
    AudioOutput output = AudioOutput::Device;
    ma_context context{};
    bool contextInit = false;
    ma_device device{};
    bool deviceInit = false;
    ma_engine engine{};
    bool ready = false;
    std::array<ma_sound_group, static_cast<size_t>(AudioBus::Count)> buses{};
    std::array<float, static_cast<size_t>(AudioBus::Count)> busVolume{};
    std::array<bool, static_cast<size_t>(AudioBus::Count)> busMuted{};
    float masterVolume = 1.0f;
    ReverbNode reverb;
    MasterNode master;
    bool reverbInit = false, masterInit = false;
    SpatialMode spatialMode = SpatialMode::Auto;
    bool binaural = true;
    uint32_t channels = 2;
    float sampleRate = 48000.0f;
    std::vector<ma_channel> channelMap;

    std::filesystem::path assetDir;
    std::map<std::string, std::unique_ptr<RegisteredSound>> registered;
    std::unordered_map<EmitterHandle, std::unique_ptr<Emitter>> emitters;
    EmitterHandle next = 1;
    std::map<ZoneHandle, AcousticZoneDesc> zones;
    ZoneHandle nextZone = 1;
    OcclusionQuery occlusion;
    size_t occlusionCursor = 0;

    glm::vec3 listenerPos{0.0f}, listenerFwd{0, 0, -1}, listenerUp{0, 1, 0}, listenerVel{0.0f};
    ReverbParams currentReverb;
    std::string currentZone;
    bool indoor = false;
    std::chrono::steady_clock::time_point lastV1Update{};
    bool haveV1 = false;

    // Stats (audio thread writes).
    std::atomic<uint64_t> mixNs{0}, mixCount{0}, mixPeakNs{0}, late{0};
    std::atomic<uint32_t> periodFrames{0};
    uint64_t virtualizations = 0, devirtualizations = 0;
    uint32_t occlusionThisFrame = 0;

    static void DataCallback(ma_device* device, void* out, const void*, ma_uint32 frames) {
        auto* self = static_cast<Impl*>(device->pUserData);
        const auto t0 = std::chrono::steady_clock::now();
        ma_engine_read_pcm_frames(&self->engine, out, frames, nullptr);
        const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        self->mixNs.fetch_add(ns, std::memory_order_relaxed);
        self->mixCount.fetch_add(1, std::memory_order_relaxed);
        self->periodFrames.store(frames, std::memory_order_relaxed);
        uint64_t peak = self->mixPeakNs.load(std::memory_order_relaxed);
        while (ns > peak && !self->mixPeakNs.compare_exchange_weak(peak, ns)) {}
        const double budgetNs = 1e9 * frames / std::max(1.0f, self->sampleRate);
        if (static_cast<double>(ns) > budgetNs) self->late.fetch_add(1, std::memory_order_relaxed);
    }

    std::filesystem::path Resolve(const std::string& file) const {
        std::filesystem::path p = Utf8Path(file);
        std::error_code ec;
        if (p.is_relative() && !assetDir.empty() && std::filesystem::exists(assetDir / p, ec)) return assetDir / p;
        return p;
    }

    void ReleaseVoice(Emitter& e) {
        if (e.sound) {
            if (e.real) {
                ma_uint64 c = 0;
                if (ma_sound_get_cursor_in_pcm_frames(e.sound.get(), &c) == MA_SUCCESS && e.started) e.cursor = static_cast<double>(c);
            }
            ma_sound_uninit(e.sound.get());
            e.sound.reset();
        }
        if (e.node) {
            ma_node_uninit(&e.node->base, nullptr);
            e.node.reset();
        }
        e.real = false;
        e.started = false;
    }

    bool CreateVoice(Emitter& e, bool resume) {
        const EmitterDesc& d = e.desc;
        ma_sound_group* bus = &buses[static_cast<size_t>(d.bus)];
        if (d.spatial) {
            e.node = std::make_unique<VoiceNode>();
            VoiceNode& n = *e.node;
            n.channels = channels;
            n.sampleRate = sampleRate;
            n.binaural = binaural && channels >= 2;
            for (uint32_t c = 0; c < channels && c < kMaxChannels; ++c) n.speakerAngles[c] = SpeakerAngle(channelMap[c]);
            ma_uint32 inCh[1] = {1};
            ma_uint32 outCh[2] = {channels, channels};
            ma_node_config nc = ma_node_config_init();
            nc.vtable = &kVoiceVtable;
            nc.pInputChannels = inCh;
            nc.pOutputChannels = outCh;
            if (ma_node_init(ma_engine_get_node_graph(&engine), &nc, nullptr, &n.base) != MA_SUCCESS) {
                e.node.reset();
                return false;
            }
            ma_node_attach_output_bus(&n.base, 0, bus, 0);
            ma_node_attach_output_bus(&n.base, 1, &reverb.base, 0);
            WriteVoiceParams(e);
        }
        e.sound = std::make_unique<ma_sound>();
        ma_sound_config sc = ma_sound_config_init_2(&engine);
        std::wstring wpath;
        const std::string name = e.registered ? d.file : std::string();
#if defined(_WIN32)
        if (!e.registered) { wpath = e.resolved.wstring(); sc.pFilePathW = wpath.c_str(); }
        else sc.pFilePath = name.c_str();
#else
        const std::string upath = e.registered ? name : e.resolved.string();
        sc.pFilePath = upath.c_str();
#endif
        sc.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | (e.streaming ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE);
        if (d.async && !e.registered) sc.flags |= MA_SOUND_FLAG_ASYNC;
        if (d.spatial) { sc.flags |= MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT; sc.channelsOut = 1; }
        else sc.pInitialAttachment = bus;
        if (d.loop) sc.flags |= MA_SOUND_FLAG_LOOPING;
        sc.loopPointBegInPCMFrames = d.loopStartFrame;
        sc.loopPointEndInPCMFrames = d.loopEndFrame ? d.loopEndFrame : ~static_cast<ma_uint64>(0);
        const ma_result r = ma_sound_init_ex(&engine, &sc, e.sound.get());
        if (r != MA_SUCCESS) {
            Log::Error("Audio: cannot open '{}': {}", d.file, ma_result_description(r));
            e.sound.reset();
            if (e.node) { ma_node_uninit(&e.node->base, nullptr); e.node.reset(); }
            return false;
        }
        if (d.spatial) ma_node_attach_output_bus(e.sound.get(), 0, &e.node->base, 0);
        ma_sound_set_looping(e.sound.get(), d.loop ? MA_TRUE : MA_FALSE);
        if (d.loop && (d.loopStartFrame || d.loopEndFrame))
            ma_data_source_set_loop_point_in_pcm_frames(ma_sound_get_data_source(e.sound.get()), d.loopStartFrame,
                                                        d.loopEndFrame ? d.loopEndFrame : ~static_cast<ma_uint64>(0));
        ApplyPitchVolume(e);
        e.real = true;
        e.started = false;
        e.pendingSeek = resume && e.cursor > 0.5;
        e.seekFrame = static_cast<uint64_t>(e.cursor);
        TryStart(e, resume);
        return true;
    }

    void ApplyPitchVolume(Emitter& e) {
        if (!e.sound) return;
        ma_sound_set_pitch(e.sound.get(), std::clamp(e.desc.pitch * e.doppler, 0.05f, 8.0f));
        // Spatial voices take their gain in the voice node; flat sounds use the sound's volume.
        if (!e.desc.spatial) ma_sound_set_volume(e.sound.get(), std::max(e.desc.volume, 0.0f));
    }

    void TryStart(Emitter& e, bool resume) {
        if (!e.sound || e.started || e.paused || !e.playing) return;
        if (e.sourceRate <= 0.0f || !e.lengthFrames) {
            ma_uint32 rate = 0;
            if (ma_sound_get_data_format(e.sound.get(), nullptr, nullptr, &rate, nullptr, 0) == MA_SUCCESS && rate) e.sourceRate = static_cast<float>(rate);
            ma_uint64 len = 0;
            if (ma_sound_get_length_in_pcm_frames(e.sound.get(), &len) == MA_SUCCESS && len) e.lengthFrames = len;
        }
        if (e.pendingSeek) {
            if (!e.lengthFrames) return; // still loading: seek once the data is there
            uint64_t frame = e.seekFrame;
            if (e.desc.loop && e.lengthFrames) {
                const uint64_t a = e.desc.loopStartFrame, b = e.desc.loopEndFrame ? std::min<uint64_t>(e.desc.loopEndFrame, e.lengthFrames) : e.lengthFrames;
                if (frame >= b && b > a) frame = a + (frame - a) % (b - a);
            }
            if (frame >= e.lengthFrames) { e.finished = true; return; }
            if (ma_sound_seek_to_pcm_frame(e.sound.get(), frame) != MA_SUCCESS) return;
            e.pendingSeek = false;
        }
        const uint64_t now = ma_engine_get_time_in_pcm_frames(&engine);
        if (e.startAtFrame > now) ma_sound_set_start_time_in_pcm_frames(e.sound.get(), e.startAtFrame);
        const float fade = resume ? 0.06f : e.desc.fadeIn;
        if (fade > 0.0f) ma_sound_set_fade_in_milliseconds(e.sound.get(), 0.0f, 1.0f, static_cast<ma_uint64>(fade * 1000.0f));
        ma_sound_start(e.sound.get());
        e.started = true;
    }

    void WriteVoiceParams(Emitter& e) {
        if (!e.node) return;
        VoiceNode& n = *e.node;
        const EmitterDesc& d = e.desc;
        glm::vec3 src = d.position;
        float spread = std::clamp(d.spread, 0.0f, 1.0f);
        if (glm::any(glm::greaterThan(d.areaHalfExtents, glm::vec3(0.0f)))) {
            src = glm::clamp(listenerPos, d.position - d.areaHalfExtents, d.position + d.areaHalfExtents);
            const float size = std::max(glm::length(d.areaHalfExtents), 0.5f);
            spread = std::max(spread, std::clamp(1.0f - glm::distance(src, listenerPos) / size, 0.0f, 1.0f));
        }
        const glm::vec3 toSrc = src - listenerPos;
        const float dist = glm::length(toSrc);
        // Listener space: x right, y up, -z forward.
        const glm::vec3 f = glm::normalize(listenerFwd), right = glm::normalize(glm::cross(f, listenerUp)), up = glm::cross(right, f);
        const glm::vec3 local = dist > 1e-4f ? glm::vec3(glm::dot(toSrc, right), glm::dot(toSrc, up), -glm::dot(toSrc, f)) / dist : glm::vec3(0, 0, -1);
        const BinauralCues cues = ComputeBinauralCues(local);
        n.delayL.store(cues.delayLeft * sampleRate, std::memory_order_relaxed);
        n.delayR.store(cues.delayRight * sampleRate, std::memory_order_relaxed);
        n.alphaL.store(cues.alphaLeft, std::memory_order_relaxed);
        n.alphaR.store(cues.alphaRight, std::memory_order_relaxed);
        n.azimuth.store(cues.azimuth, std::memory_order_relaxed);
        // Pinna reflection (Brown-Duda: A cos(az/2) sin(D (90 - el)) + B with D = 0.5, so the delay
        // grows monotonically from above (2 samples) to below (6 samples) and the notch moves with height).
        const float az = glm::radians(cues.azimuth), el = glm::radians(cues.elevation);
        const float pinna = (4.0f * std::cos(az * 0.5f) * std::sin(0.5f * (kPi * 0.5f - el)) + 2.0f) * sampleRate / 44100.0f;
        n.pinnaDelay.store(std::max(pinna, 0.5f), std::memory_order_relaxed);
        n.pinnaGain.store(0.3f, std::memory_order_relaxed);
        // Treble loss behind the head (pinna) and below it (torso shadow).
        const float behind = std::clamp(local.z, 0.0f, 1.0f), below = std::clamp(-local.y, 0.0f, 1.0f);
        n.rear.store(std::max(behind * 0.55f, below * 0.4f), std::memory_order_relaxed);
        n.spread.store(dist < 0.5f ? std::max(spread, 1.0f - dist / 0.5f) : spread, std::memory_order_relaxed);

        float coneLp = 20000.0f;
        const float cone = EvaluateCone(d.cone, d.forward, listenerPos - src, &coneLp);
        const float att = EvaluateAttenuation(d.attenuation, dist);
        float outdoorGain = 1.0f, outdoorLp = 20000.0f;
        if (d.outdoor) { outdoorGain = currentReverb.outdoorGain; outdoorLp = currentReverb.outdoorLowpassHz; }
        const float air = 20000.0f / (1.0f + dist / 120.0f); // high frequencies fade with distance
        const float lp = std::min({e.occlusionLp, coneLp, air, outdoorLp, e.extraLowpass});
        const float gain = std::max(d.volume, 0.0f) * att * cone * e.occlusionGain * outdoorGain;
        n.gain.store(gain, std::memory_order_relaxed);
        n.lowpassHz.store(lp, std::memory_order_relaxed);
        n.send.store(std::clamp(d.reverbSend, 0.0f, 2.0f) * (0.6f + 0.4f * (1.0f - att)), std::memory_order_relaxed);
    }

    float Audibility(Emitter& e) const {
        const EmitterDesc& d = e.desc;
        const float bus = busMuted[static_cast<size_t>(d.bus)] ? 0.0f : busVolume[static_cast<size_t>(d.bus)];
        if (!d.spatial) return std::max(d.volume, 0.0f) * bus * masterVolume;
        glm::vec3 src = d.position;
        if (glm::any(glm::greaterThan(d.areaHalfExtents, glm::vec3(0.0f))))
            src = glm::clamp(listenerPos, d.position - d.areaHalfExtents, d.position + d.areaHalfExtents);
        const float dist = glm::distance(src, listenerPos);
        const float cone = EvaluateCone(d.cone, d.forward, listenerPos - src);
        const float outdoor = d.outdoor ? currentReverb.outdoorGain : 1.0f;
        return std::max(d.volume, 0.0f) * EvaluateAttenuation(d.attenuation, dist) * cone * e.occlusionGain * outdoor * bus * masterVolume;
    }
};

// ============================================================================ Lifetime
AudioEngine::AudioEngine() : m(std::make_unique<Impl>()) {
    m->busVolume.fill(1.0f);
    m->busMuted.fill(false);
    m->currentReverb = outdoorReverb;
}
AudioEngine::~AudioEngine() { Shutdown(); }

bool AudioEngine::Init(AudioOutput output, uint32_t sampleRate, uint32_t channels) {
    if (m->ready) return true;
    m->output = output;
    ma_engine_config ec = ma_engine_config_init();
    ec.listenerCount = 1;
    if (output == AudioOutput::Offline) {
        ec.noDevice = MA_TRUE;
        ec.channels = channels ? channels : 2;
        ec.sampleRate = sampleRate;
    } else {
        ma_device_config dc = ma_device_config_init(ma_device_type_playback);
        dc.playback.format = ma_format_f32;
        dc.playback.channels = output == AudioOutput::Null ? (channels ? channels : 2) : channels;
        dc.sampleRate = sampleRate;
        dc.periodSizeInMilliseconds = 10;
        dc.dataCallback = &Impl::DataCallback;
        dc.pUserData = m.get();
        ma_context* ctx = nullptr;
        if (output == AudioOutput::Null) {
            const ma_backend backends[] = {ma_backend_null};
            if (ma_context_init(backends, 1, nullptr, &m->context) != MA_SUCCESS) { Log::Warn("Audio: null backend unavailable"); return false; }
            m->contextInit = true;
            ctx = &m->context;
        }
        const ma_result r = ma_device_init(ctx, &dc, &m->device);
        if (r != MA_SUCCESS) {
            Log::Warn("Audio unavailable: {}", ma_result_description(r));
            if (m->contextInit) { ma_context_uninit(&m->context); m->contextInit = false; }
            return false;
        }
        m->deviceInit = true;
        ec.pDevice = &m->device;
    }
    if (ma_engine_init(&ec, &m->engine) != MA_SUCCESS) {
        Log::Warn("Audio engine initialization failed");
        if (m->deviceInit) { ma_device_uninit(&m->device); m->deviceInit = false; }
        if (m->contextInit) { ma_context_uninit(&m->context); m->contextInit = false; }
        return false;
    }
    m->channels = ma_engine_get_channels(&m->engine);
    m->sampleRate = static_cast<float>(ma_engine_get_sample_rate(&m->engine));
    m->channelMap.assign(m->channels, MA_CHANNEL_NONE);
    if (m->deviceInit) std::copy(m->device.playback.channelMap, m->device.playback.channelMap + m->channels, m->channelMap.begin());
    else ma_channel_map_init_standard(ma_standard_channel_map_default, m->channelMap.data(), m->channelMap.size(), m->channels);
    m->binaural = m->spatialMode == SpatialMode::Binaural || (m->spatialMode == SpatialMode::Auto && m->channels == 2);

    ma_node_graph* graph = ma_engine_get_node_graph(&m->engine);
    // Master low-pass -> endpoint.
    {
        MasterNode& n = m->master;
        n.channels = m->channels;
        n.sampleRate = m->sampleRate;
        ma_uint32 ch[1] = {m->channels};
        ma_node_config nc = ma_node_config_init();
        nc.vtable = &kMasterVtable;
        nc.pInputChannels = ch;
        nc.pOutputChannels = ch;
        ma_node_init(graph, &nc, nullptr, &n.base);
        ma_node_attach_output_bus(&n.base, 0, ma_engine_get_endpoint(&m->engine), 0);
        m->masterInit = true;
    }
    // Reverb -> master.
    {
        ReverbNode& n = m->reverb;
        n.channels = m->channels;
        n.sampleRate = m->sampleRate;
        const float scale = m->sampleRate / 44100.0f;
        const int combLen[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        const int apLen[4] = {556, 441, 341, 225};
        for (int s = 0; s < 2; ++s) {
            for (int k = 0; k < 8; ++k) n.combs[s][k].buf.assign(static_cast<size_t>((combLen[k] + s * 23) * scale), 0.0f);
            for (int k = 0; k < 4; ++k) n.allpasses[s][k].buf.assign(static_cast<size_t>((apLen[k] + s * 23) * scale), 0.0f);
        }
        n.pre.assign(static_cast<size_t>(m->sampleRate * 0.12f) * 2, 0.0f);
        ma_uint32 ch[1] = {m->channels};
        ma_node_config nc = ma_node_config_init();
        nc.vtable = &kReverbVtable;
        nc.pInputChannels = ch;
        nc.pOutputChannels = ch;
        ma_node_init(graph, &nc, nullptr, &n.base);
        ma_node_attach_output_bus(&n.base, 0, &m->master.base, 0);
        m->reverbInit = true;
    }
    for (size_t i = 0; i < m->buses.size(); ++i) {
        ma_sound_group_init(&m->engine, 0, nullptr, &m->buses[i]);
        ma_node_attach_output_bus(&m->buses[i], 0, &m->master.base, 0);
        ma_sound_group_set_volume(&m->buses[i], m->busMuted[i] ? 0.0f : m->busVolume[i]);
    }
    ma_engine_set_volume(&m->engine, m->masterVolume);
    m->ready = true;
    if (m->deviceInit && ma_device_start(&m->device) != MA_SUCCESS) Log::Warn("Audio device failed to start");
    Log::Info("Audio: {} Hz, {} channels, {} output, {} spatialization", m->sampleRate, m->channels,
              output == AudioOutput::Device ? "device" : output == AudioOutput::Null ? "null" : "offline",
              m->binaural ? "binaural HRTF" : "speaker panning");
    return true;
}

void AudioEngine::Shutdown() {
    if (!m->ready) return;
    if (m->deviceInit) ma_device_stop(&m->device);
    for (auto& [h, e] : m->emitters) m->ReleaseVoice(*e);
    m->emitters.clear();
    for (auto& b : m->buses) ma_sound_group_uninit(&b);
    if (m->reverbInit) ma_node_uninit(&m->reverb.base, nullptr);
    if (m->masterInit) ma_node_uninit(&m->master.base, nullptr);
    m->reverbInit = m->masterInit = false;
    ma_resource_manager* rm = ma_engine_get_resource_manager(&m->engine);
    for (auto& [name, s] : m->registered) ma_resource_manager_unregister_data(rm, name.c_str());
    m->registered.clear();
    ma_engine_uninit(&m->engine);
    if (m->deviceInit) ma_device_uninit(&m->device);
    if (m->contextInit) ma_context_uninit(&m->context);
    m->deviceInit = m->contextInit = false;
    m->ready = false;
}

bool AudioEngine::Ready() const { return m->ready; }
uint32_t AudioEngine::SampleRate() const { return m->ready ? static_cast<uint32_t>(m->sampleRate) : 0; }
uint32_t AudioEngine::Channels() const { return m->ready ? m->channels : 0; }
uint64_t AudioEngine::TimeFrames() const { return m->ready ? ma_engine_get_time_in_pcm_frames(&m->engine) : 0; }

bool AudioEngine::Validate(const std::filesystem::path& file, std::string& error) {
    ma_decoder decoder;
#if defined(_WIN32)
    const ma_result r = ma_decoder_init_file_w(file.c_str(), nullptr, &decoder);
#else
    const ma_result r = ma_decoder_init_file(file.c_str(), nullptr, &decoder);
#endif
    if (r != MA_SUCCESS) { error = ma_result_description(r); return false; }
    ma_decoder_uninit(&decoder);
    return true;
}

// ============================================================================ Resources
void AudioEngine::SetAssetDirectory(const std::filesystem::path& dir) { m->assetDir = dir; }

bool AudioEngine::RegisterSound(const std::string& name, std::vector<float> samples, uint32_t channels, uint32_t sampleRate) {
    if (!m->ready || name.empty() || samples.empty() || channels == 0) return false;
    ma_resource_manager* rm = ma_engine_get_resource_manager(&m->engine);
    if (auto it = m->registered.find(name); it != m->registered.end()) {
        ma_resource_manager_unregister_data(rm, name.c_str());
        m->registered.erase(it);
    }
    auto s = std::make_unique<RegisteredSound>();
    s->samples = std::move(samples);
    s->channels = channels;
    s->sampleRate = sampleRate;
    if (ma_resource_manager_register_decoded_data(rm, name.c_str(), s->samples.data(), s->samples.size() / channels, ma_format_f32,
                                                  channels, sampleRate) != MA_SUCCESS)
        return false;
    m->registered.emplace(name, std::move(s));
    return true;
}

bool AudioEngine::HasSound(const std::string& name) const { return m->registered.count(name) != 0; }

float AudioEngine::SoundLength(const std::string& name) const {
    auto it = m->registered.find(name);
    if (it == m->registered.end()) return 0.0f;
    return static_cast<float>(it->second->samples.size() / it->second->channels) / static_cast<float>(it->second->sampleRate);
}

bool AudioEngine::Preload(const std::string& file) {
    if (!m->ready) return false;
    if (m->registered.count(file)) return true;
    const std::filesystem::path p = m->Resolve(file);
    ma_resource_manager* rm = ma_engine_get_resource_manager(&m->engine);
    const ma_uint32 flags = MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_DECODE | MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_ASYNC;
#if defined(_WIN32)
    return ma_resource_manager_register_file_w(rm, p.c_str(), flags) == MA_SUCCESS;
#else
    return ma_resource_manager_register_file(rm, p.c_str(), flags) == MA_SUCCESS;
#endif
}

void AudioEngine::Unload(const std::string& file) {
    if (!m->ready) return;
    ma_resource_manager* rm = ma_engine_get_resource_manager(&m->engine);
    if (auto it = m->registered.find(file); it != m->registered.end()) {
        ma_resource_manager_unregister_data(rm, file.c_str());
        m->registered.erase(it);
        return;
    }
    const std::filesystem::path p = m->Resolve(file);
#if defined(_WIN32)
    ma_resource_manager_unregister_file_w(rm, p.c_str());
#else
    ma_resource_manager_unregister_file(rm, p.c_str());
#endif
}

// ============================================================================ Emitters
EmitterHandle AudioEngine::CreateEmitter(const EmitterDesc& desc) {
    if (!m->ready || desc.file.empty()) return 0;
    auto e = std::make_unique<Emitter>();
    e->desc = desc;
    e->registered = m->registered.count(desc.file) != 0;
    if (!e->registered) {
        e->resolved = m->Resolve(desc.file);
        std::error_code ec;
        if (!std::filesystem::exists(e->resolved, ec)) {
            Log::Error("Audio: no such sound '{}'", desc.file);
            return 0;
        }
        const auto size = std::filesystem::file_size(e->resolved, ec);
        e->streaming = desc.stream || (!ec && size > StreamThresholdBytes);
    } else {
        const RegisteredSound& s = *m->registered[desc.file];
        e->lengthFrames = s.samples.size() / s.channels;
        e->sourceRate = static_cast<float>(s.sampleRate);
    }
    e->playing = desc.autoPlay;
    e->startAtFrame = TimeFrames() + static_cast<uint64_t>(std::max(0.0f, desc.startDelay) * m->sampleRate);
    if (desc.spatial && desc.occlusion && m->occlusion) {
        const OcclusionResult r = m->occlusion(m->listenerPos, desc.position);
        e->occlusionGain = e->targetOcclusionGain = r.gain;
        e->occlusionLp = e->targetOcclusionLp = r.lowpassHz;
        e->occlusionKnown = true;
    }
    const EmitterHandle h = m->next++;
    if (m->next == 0) m->next = 1;
    Emitter& ref = *e;
    m->emitters.emplace(h, std::move(e));
    // Start real right away when it is audible and a voice is free (Update rebalances).
    ref.audibility = m->Audibility(ref);
    uint32_t real = 0;
    for (auto& [k, v] : m->emitters) real += v->real;
    if (ref.playing && ref.audibility >= virtualizeBelowGain && real < maxRealVoices && !m->CreateVoice(ref, false)) {
        m->emitters.erase(h);
        return 0;
    }
    return h;
}

void AudioEngine::DestroyEmitter(EmitterHandle h) {
    auto it = m->emitters.find(h);
    if (it == m->emitters.end()) return;
    m->ReleaseVoice(*it->second);
    m->emitters.erase(it);
}

bool AudioEngine::IsValid(EmitterHandle h) const { return m->emitters.count(h) != 0; }

void AudioEngine::PlayEmitter(EmitterHandle h) {
    auto it = m->emitters.find(h);
    if (it == m->emitters.end()) return;
    Emitter& e = *it->second;
    m->ReleaseVoice(e);
    e.cursor = 0.0;
    e.playing = true;
    e.paused = false;
    e.finished = false;
    e.virtualSeconds = 0.0f;
    e.startAtFrame = TimeFrames() + static_cast<uint64_t>(std::max(0.0f, e.desc.startDelay) * m->sampleRate);
}

void AudioEngine::StopEmitter(EmitterHandle h) {
    auto it = m->emitters.find(h);
    if (it == m->emitters.end()) return;
    m->ReleaseVoice(*it->second);
    it->second->playing = false;
    it->second->cursor = 0.0;
}

void AudioEngine::SetEmitterPaused(EmitterHandle h, bool paused) {
    auto it = m->emitters.find(h);
    if (it == m->emitters.end() || it->second->paused == paused) return;
    Emitter& e = *it->second;
    e.paused = paused;
    if (paused && e.sound && e.started) {
        ma_uint64 c = 0;
        if (ma_sound_get_cursor_in_pcm_frames(e.sound.get(), &c) == MA_SUCCESS) e.cursor = static_cast<double>(c);
        ma_sound_stop(e.sound.get());
    } else if (!paused && e.sound && e.started) {
        ma_sound_start(e.sound.get());
    }
}

bool AudioEngine::IsPlaying(EmitterHandle h) const {
    auto it = m->emitters.find(h);
    return it != m->emitters.end() && it->second->playing && !it->second->finished;
}
bool AudioEngine::IsVirtual(EmitterHandle h) const {
    auto it = m->emitters.find(h);
    return it != m->emitters.end() && it->second->playing && !it->second->real;
}

void AudioEngine::SetEmitterTransform(EmitterHandle h, const glm::vec3& p, const glm::vec3& f) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) { it->second->desc.position = p; it->second->desc.forward = f; }
}
void AudioEngine::SetEmitterVelocity(EmitterHandle h, const glm::vec3& v) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) it->second->desc.velocity = v;
}
void AudioEngine::SetEmitterVolume(EmitterHandle h, float v) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) it->second->desc.volume = v;
}
void AudioEngine::SetEmitterPitch(EmitterHandle h, float p) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) it->second->desc.pitch = p;
}
void AudioEngine::SetEmitterLowpass(EmitterHandle h, float hz) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) it->second->extraLowpass = hz;
}
void AudioEngine::SetEmitterArea(EmitterHandle h, const glm::vec3& he) {
    if (auto it = m->emitters.find(h); it != m->emitters.end()) it->second->desc.areaHalfExtents = he;
}
EmitterDesc* AudioEngine::EditEmitter(EmitterHandle h) {
    auto it = m->emitters.find(h);
    return it != m->emitters.end() ? &it->second->desc : nullptr;
}
float AudioEngine::EmitterAudibility(EmitterHandle h) const {
    auto it = m->emitters.find(h);
    return it != m->emitters.end() ? it->second->audibility : 0.0f;
}
float AudioEngine::EmitterTime(EmitterHandle h) const {
    auto it = m->emitters.find(h);
    if (it == m->emitters.end()) return 0.0f;
    const Emitter& e = *it->second;
    double cursor = e.cursor;
    if (e.real && e.sound && e.started) {
        ma_uint64 c = 0;
        if (ma_sound_get_cursor_in_pcm_frames(e.sound.get(), &c) == MA_SUCCESS) cursor = static_cast<double>(c);
    }
    return e.sourceRate > 0.0f ? static_cast<float>(cursor / e.sourceRate) : 0.0f;
}
std::vector<EmitterHandle> AudioEngine::Emitters() const {
    std::vector<EmitterHandle> out;
    for (auto& [h, e] : m->emitters) out.push_back(h);
    return out;
}

SoundHandle AudioEngine::Play(const std::filesystem::path& file, float volume, float pitch, bool loop, const glm::vec3* position) {
    EmitterDesc d;
    const auto u8 = file.u8string();
    d.file = std::string(u8.begin(), u8.end());
    d.volume = std::clamp(volume, 0.0f, 4.0f);
    d.pitch = std::clamp(pitch, 0.05f, 8.0f);
    d.loop = loop;
    d.spatial = position != nullptr;
    if (position) d.position = *position;
    d.attenuation.minDistance = 2.0f;
    d.destroyWhenDone = !loop;
    d.async = false;
    return CreateEmitter(d);
}

size_t AudioEngine::ActiveCount() const { return m->emitters.size(); }

// ============================================================================ Listener / mixing
void AudioEngine::SetListener(const glm::vec3& p, const glm::vec3& f, const glm::vec3& up, const glm::vec3& v) {
    m->listenerPos = p;
    if (glm::length(f) > 1e-5f) m->listenerFwd = glm::normalize(f);
    if (glm::length(up) > 1e-5f && std::fabs(glm::dot(glm::normalize(up), m->listenerFwd)) < 0.999f) m->listenerUp = glm::normalize(up);
    else m->listenerUp = std::fabs(m->listenerFwd.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
    m->listenerVel = v;
}
glm::vec3 AudioEngine::ListenerPosition() const { return m->listenerPos; }

void AudioEngine::SetMasterVolume(float v) {
    m->masterVolume = std::clamp(v, 0.0f, 4.0f);
    if (m->ready) ma_engine_set_volume(&m->engine, m->masterVolume);
}
void AudioEngine::SetBusVolume(AudioBus bus, float v) {
    const auto i = static_cast<size_t>(bus);
    if (i >= m->buses.size()) return;
    m->busVolume[i] = std::clamp(v, 0.0f, 4.0f);
    if (m->ready) ma_sound_group_set_volume(&m->buses[i], m->busMuted[i] ? 0.0f : m->busVolume[i]);
}
float AudioEngine::BusVolume(AudioBus bus) const {
    const auto i = static_cast<size_t>(bus);
    return i < m->busVolume.size() ? m->busVolume[i] : 0.0f;
}
void AudioEngine::SetBusMuted(AudioBus bus, bool muted) {
    const auto i = static_cast<size_t>(bus);
    if (i >= m->buses.size()) return;
    m->busMuted[i] = muted;
    if (m->ready) ma_sound_group_set_volume(&m->buses[i], muted ? 0.0f : m->busVolume[i]);
}
void AudioEngine::SetMasterLowpass(float hz) { m->master.lowpassHz.store(std::clamp(hz, 20.0f, 20000.0f), std::memory_order_relaxed); }
void AudioEngine::SetSpatialMode(SpatialMode mode) {
    m->spatialMode = mode;
    const bool b = mode == SpatialMode::Binaural || (mode == SpatialMode::Auto && m->channels == 2);
    if (b == m->binaural) return;
    m->binaural = b;
    for (auto& [h, e] : m->emitters) if (e->node) e->node->binaural = b && m->channels >= 2; // takes effect next block
}
bool AudioEngine::Binaural() const { return m->binaural; }

// ============================================================================ Zones
ZoneHandle AudioEngine::AddZone(const AcousticZoneDesc& zone) {
    const ZoneHandle h = m->nextZone++;
    m->zones[h] = zone;
    return h;
}
void AudioEngine::UpdateZone(ZoneHandle h, const AcousticZoneDesc& d) { if (m->zones.count(h)) m->zones[h] = d; }
void AudioEngine::RemoveZone(ZoneHandle h) { m->zones.erase(h); }
std::vector<std::pair<ZoneHandle, AcousticZoneDesc>> AudioEngine::Zones() const {
    return {m->zones.begin(), m->zones.end()};
}
ReverbParams AudioEngine::CurrentReverb() const { return m->currentReverb; }
bool AudioEngine::ListenerIndoor() const { return m->indoor; }
void AudioEngine::SetOcclusionQuery(OcclusionQuery q) { m->occlusion = std::move(q); }

// ============================================================================ Update
void AudioEngine::Update(const glm::vec3& listener, const glm::vec3& forward) {
    const auto now = std::chrono::steady_clock::now();
    float dt = m->haveV1 ? std::chrono::duration<float>(now - m->lastV1Update).count() : 0.0f;
    const glm::vec3 vel = dt > 1e-4f ? (listener - m->listenerPos) / dt : glm::vec3(0.0f);
    m->lastV1Update = now;
    m->haveV1 = true;
    SetListener(listener, forward, glm::vec3(0, 1, 0), vel);
    Update(std::min(dt, 0.25f));
}

void AudioEngine::Update(float dt) {
    if (!m->ready) return;
    Impl& s = *m;

    // Listener zone -> reverb (zones sorted by priority, higher ones blend over lower ones).
    std::vector<const AcousticZoneDesc*> sorted;
    for (auto& [h, z] : s.zones) sorted.push_back(&z);
    std::stable_sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->priority < b->priority; });
    ReverbParams target = outdoorReverb;
    float indoorWeight = 0.0f, best = 0.0f;
    std::string bestName;
    for (const AcousticZoneDesc* z : sorted) {
        const float w = ZoneWeight(*z, s.listenerPos);
        if (w <= 0.0f) continue;
        target = LerpReverb(target, z->reverb, w);
        indoorWeight = z->indoor ? std::max(indoorWeight, w) : indoorWeight * (1.0f - w);
        if (w >= best) { best = w; bestName = z->name; }
    }
    const float k = dt > 0.0f ? 1.0f - std::exp(-dt * 4.0f) : 1.0f;
    s.currentReverb = LerpReverb(s.currentReverb, target, k);
    s.currentZone = bestName;
    s.indoor = indoorWeight > 0.5f;
    s.reverb.roomSize.store(s.currentReverb.roomSize, std::memory_order_relaxed);
    s.reverb.damping.store(s.currentReverb.damping, std::memory_order_relaxed);
    s.reverb.wet.store(s.currentReverb.wet, std::memory_order_relaxed);
    s.reverb.width.store(s.currentReverb.width, std::memory_order_relaxed);
    s.reverb.preDelayMs.store(s.currentReverb.preDelayMs, std::memory_order_relaxed);

    // Occlusion: a few queries per frame, round robin over spatial emitters.
    s.occlusionThisFrame = 0;
    if (s.occlusion && !s.emitters.empty()) {
        std::vector<Emitter*> candidates;
        for (auto& [h, e] : s.emitters)
            if (e->playing && e->desc.spatial && e->desc.occlusion &&
                glm::distance(e->desc.position, s.listenerPos) < e->desc.attenuation.maxDistance)
                candidates.push_back(e.get());
        const size_t n = std::min<size_t>(candidates.size(), static_cast<size_t>(std::max(occlusionQueriesPerFrame, 0)));
        for (size_t i = 0; i < n; ++i) {
            Emitter& e = *candidates[(s.occlusionCursor + i) % candidates.size()];
            glm::vec3 src = e.desc.position;
            if (glm::any(glm::greaterThan(e.desc.areaHalfExtents, glm::vec3(0.0f))))
                src = glm::clamp(s.listenerPos, e.desc.position - e.desc.areaHalfExtents, e.desc.position + e.desc.areaHalfExtents);
            const OcclusionResult r = s.occlusion(s.listenerPos, src);
            e.targetOcclusionGain = r.gain;
            e.targetOcclusionLp = r.lowpassHz;
            if (!e.occlusionKnown) { e.occlusionGain = r.gain; e.occlusionLp = r.lowpassHz; e.occlusionKnown = true; }
            ++s.occlusionThisFrame;
        }
        if (!candidates.empty()) s.occlusionCursor = (s.occlusionCursor + n) % candidates.size();
    }
    const float ko = dt > 0.0f ? 1.0f - std::exp(-dt * 6.0f) : 1.0f;

    // Per emitter: smoothing, Doppler, audibility, finished sounds.
    std::vector<EmitterHandle> done;
    std::vector<std::pair<EmitterHandle, Emitter*>> active;
    for (auto& [h, ep] : s.emitters) {
        Emitter& e = *ep;
        e.occlusionGain += (e.targetOcclusionGain - e.occlusionGain) * ko;
        e.occlusionLp = std::exp(std::log(e.occlusionLp) + (std::log(e.targetOcclusionLp) - std::log(e.occlusionLp)) * ko);
        e.doppler = e.desc.spatial ? DopplerFactor(s.listenerPos, s.listenerVel, e.desc.position, e.desc.velocity, speedOfSound, e.desc.dopplerScale) : 1.0f;
        e.audibility = (e.playing && !e.finished) ? s.Audibility(e) : 0.0f;

        if (e.real && e.sound && e.started && !e.desc.loop && ma_sound_at_end(e.sound.get())) e.finished = true;
        if (!e.real && e.playing && !e.paused && !e.finished) {
            // Virtual cursor keeps time (after any start delay).
            const uint64_t now = TimeFrames();
            if (now >= e.startAtFrame || s.output == AudioOutput::Offline) {
                const float rate = e.sourceRate > 0.0f ? e.sourceRate : s.sampleRate;
                e.cursor += static_cast<double>(dt) * e.desc.pitch * e.doppler * rate;
                e.virtualSeconds += dt;
                if (e.lengthFrames) {
                    if (e.desc.loop) {
                        const double a = static_cast<double>(e.desc.loopStartFrame);
                        const double b = static_cast<double>(e.desc.loopEndFrame ? std::min<uint64_t>(e.desc.loopEndFrame, e.lengthFrames) : e.lengthFrames);
                        if (e.cursor >= b && b > a) e.cursor = a + std::fmod(e.cursor - a, b - a);
                    } else if (e.cursor >= static_cast<double>(e.lengthFrames)) e.finished = true;
                } else if (!e.desc.loop && e.virtualSeconds > 60.0f) e.finished = true;
            }
        }
        if (e.finished) {
            if (e.desc.destroyWhenDone) done.push_back(h);
            else if (e.real) { s.ReleaseVoice(e); e.playing = false; }
            else e.playing = false;
            continue;
        }
        if (e.playing && !e.paused) active.emplace_back(h, &e);
    }
    for (EmitterHandle h : done) DestroyEmitter(h);

    // Voice budget: priority first, then audibility.
    std::sort(active.begin(), active.end(), [](const auto& a, const auto& b) {
        if (a.second->desc.priority != b.second->desc.priority) return a.second->desc.priority > b.second->desc.priority;
        return a.second->audibility > b.second->audibility;
    });
    uint32_t budget = maxRealVoices;
    for (auto& [h, ep] : active) {
        Emitter& e = *ep;
        const bool wantReal = budget > 0 && e.audibility >= virtualizeBelowGain;
        if (wantReal) --budget;
        if (wantReal && !e.real) {
            if (s.CreateVoice(e, true)) ++s.devirtualizations;
            else { e.finished = true; continue; }
        } else if (!wantReal && e.real) {
            s.ReleaseVoice(e);
            ++s.virtualizations;
        }
        if (e.real) {
            if (!e.started) s.TryStart(e, e.pendingSeek || e.cursor > 0.5);
            s.ApplyPitchVolume(e);
            s.WriteVoiceParams(e);
        }
    }
    // Emitters that are not playing (stopped / paused) keep no voice parameters to update.
    for (auto& [h, ep] : s.emitters)
        if (ep->real && (!ep->playing || ep->paused)) s.WriteVoiceParams(*ep);
}

bool AudioEngine::RenderOffline(float* out, uint32_t frames) {
    if (!m->ready || m->output != AudioOutput::Offline) return false;
    const auto t0 = std::chrono::steady_clock::now();
    ma_uint64 read = 0;
    const ma_result r = ma_engine_read_pcm_frames(&m->engine, out, frames, &read);
    const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    m->mixNs += ns;
    m->mixCount += 1;
    m->periodFrames = frames;
    if (ns > m->mixPeakNs) m->mixPeakNs = ns;
    return r == MA_SUCCESS;
}

AudioStats AudioEngine::Stats() const {
    AudioStats st;
    st.ready = m->ready;
    st.binaural = m->binaural;
    st.sampleRate = SampleRate();
    st.channels = Channels();
    st.emitters = static_cast<uint32_t>(m->emitters.size());
    for (auto& [h, e] : m->emitters) {
        if (!e->playing || e->finished) continue;
        if (e->real) {
            ++st.realVoices;
            if (e->streaming) ++st.streaming;
            if (!e->started) ++st.pendingLoads;
        } else ++st.virtualVoices;
    }
    st.occlusionQueries = m->occlusionThisFrame;
    st.virtualizations = m->virtualizations;
    st.devirtualizations = m->devirtualizations;
    st.zones = static_cast<uint32_t>(m->zones.size());
    st.zone = m->currentZone;
    const uint64_t count = m->mixCount.load();
    st.callbacks = count;
    st.mixMs = count ? static_cast<float>(m->mixNs.load() / 1e6 / static_cast<double>(count)) : 0.0f;
    st.mixPeakMs = static_cast<float>(m->mixPeakNs.load() / 1e6);
    st.periodMs = m->sampleRate > 0.0f ? 1000.0f * static_cast<float>(m->periodFrames.load()) / m->sampleRate : 0.0f;
    st.lateCallbacks = m->late.load();
    st.limiterReductionDb = -20.0f * std::log10(std::max(m->master.minGain.exchange(1.0f), 1e-6f));
    st.clippedSamples = m->master.overs.load();
    return st;
}

std::vector<AudioEngine::DebugEmitter> AudioEngine::DebugEmitters() const {
    std::vector<DebugEmitter> out;
    for (auto& [h, e] : m->emitters)
        if (e->playing && !e->finished)
            out.push_back({e->desc.position, e->audibility, e->occlusionGain, e->real, e->desc.spatial, e->desc.file});
    return out;
}

} // namespace mage
