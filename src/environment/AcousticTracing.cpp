// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "environment/AcousticTracing.h"
#include "physics/PhysicsWorld.h"

#include <algorithm>
#include <cmath>

namespace mage {

namespace {
// True if the straight path is clear; otherwise accumulates the walls' transmission and dulling.
bool Through(const AcousticContext& ctx, const glm::vec3& a, const glm::vec3& b, float& gain, float& lp) {
    glm::vec3 d = b - a;
    float remaining = glm::length(d);
    if (remaining < 0.3f) return true;
    d /= remaining;
    glm::vec3 from = a;
    bool clear = true;
    for (int hop = 0; hop < 4 && remaining > 0.6f; ++hop) {
        RaycastHit hit;
        if (!ctx.physics->Raycast(from, d, remaining - 0.5f, hit)) break;
        const bool vegetation = (hit.userData & kVegetationBodyTag) != 0;
        if (vegetation || !ctx.transparent || !ctx.transparent(hit.userData)) {
            const SurfaceMaterial& m = ctx.environment->Material(ctx.surfaceOf ? ctx.surfaceOf(hit.userData) : kNoSurface);
            gain *= vegetation ? 0.85f : m.soundTransmission;
            // Transmission loss rises with frequency (mass law): the less a wall lets through, the duller it is.
            lp = std::min(lp, 250.0f + 7000.0f * std::sqrt(vegetation ? 0.85f : m.soundTransmission));
            clear = false;
        }
        const float step = hit.distance + 0.35f; // through the wall
        from += d * step;
        remaining -= step;
    }
    return clear;
}
} // namespace

OcclusionResult TraceOcclusion(const AcousticContext& ctx, const glm::vec3& listener, const glm::vec3& source) {
    if (!ctx.physics || !ctx.environment) return {};
    float gain = 1.0f, lp = 20000.0f;
    if (Through(ctx, listener, source, gain, lp)) return OcclusionResult{};
    const glm::vec3 dir = glm::normalize(source - listener);
    const glm::vec3 side = glm::normalize(glm::cross(dir, glm::vec3(0, 1, 0)) + glm::vec3(1e-4f));
    const glm::vec3 corners[3] = {source + glm::vec3(0, 3.0f, 0), source + side * 3.0f, source - side * 3.0f};
    int open = 0;
    for (const glm::vec3& c : corners) {
        float g = 1.0f, l = 20000.0f;
        if (Through(ctx, listener, c, g, l) && Through(ctx, c, source, g, l)) ++open;
    }
    if (open) {
        gain = std::max(gain, 0.18f * static_cast<float>(open));
        lp = std::max(lp, 1500.0f + 800.0f * static_cast<float>(open));
    }
    return OcclusionResult{gain, lp};
}

ReverbParams MeasureZone(const AcousticContext& ctx, const glm::vec3& center, const glm::vec3& half) {
    const glm::vec3 dirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    float absLow = 0.0f, absHigh = 0.0f, hits = 0.0f, extent = 0.0f;
    for (const glm::vec3& d : dirs) {
        RaycastHit hit;
        const float reach = glm::dot(glm::abs(d), half) * 1.3f + 1.0f;
        if (ctx.physics && ctx.physics->Raycast(center, d, reach, hit)) {
            const SurfaceMaterial& m = ctx.environment->Material(ctx.surfaceOf ? ctx.surfaceOf(hit.userData) : kNoSurface);
            absLow += m.soundAbsorptionLow;
            absHigh += m.soundAbsorptionHigh;
            hits += 1.0f;
            extent += hit.distance;
        } else {
            absLow += 1.0f; // open side: the sound leaves
            absHigh += 1.0f;
            extent += reach;
        }
    }
    absLow /= 6.0f;
    absHigh /= 6.0f;
    ReverbParams p = ReverbPreset("room");
    p.roomSize = std::clamp(extent / 6.0f / 12.0f, 0.2f, 0.95f);
    p.damping = std::clamp(absHigh * 1.6f, 0.05f, 0.95f);
    p.wet = std::clamp(0.08f + 0.35f * (1.0f - absLow) * (hits / 6.0f), 0.05f, 0.45f);
    return p;
}

} // namespace mage
