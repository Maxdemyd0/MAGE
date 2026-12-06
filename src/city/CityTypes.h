// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// MAGE city simulation - shared types. The city library is renderer independent: it works on a 2D
// plane (x, z of the world) and only depends on glm. Right of travel = (dir.y, -dir.x).

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mage::city {

using Vec2 = glm::vec2;
inline constexpr uint32_t kNone = 0xFFFFFFFFu;

using NodeId = uint32_t;
using RoadId = uint32_t;
using LaneId = uint32_t;
using CrossingId = uint32_t;
using ParkingId = uint32_t;
using PoiId = uint32_t;
using PedVertexId = uint32_t;

enum class SignalState : uint8_t { None, Green, Yellow, Red };
enum class PoiKind : uint8_t { Home, Work, Shop, Park, Transit };

struct Weather {
    float rain = 0.0f; // 0..1
    float snow = 0.0f; // 0..1
};

// Optional data-parallel hook: fn(begin, end) over [0, count) in batches of >= grain. The engine's
// JobSystem::ParallelFor has exactly this shape; an empty function means "run serially".
using ParallelForFn = std::function<void(size_t count, size_t grain, const std::function<void(size_t, size_t)>&)>;

inline float Cross2(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
inline Vec2 RightOf(Vec2 d) { return {d.y, -d.x}; }
inline float Len2(Vec2 a) { return a.x * a.x + a.y * a.y; }
inline Vec2 SafeNormalize(Vec2 v, Vec2 fallback = {1, 0}) {
    const float l = std::sqrt(Len2(v));
    return l > 1e-6f ? v / l : fallback;
}

// Small deterministic RNG (splitmix64 seeded xorshift). Only used from serial code so results do not
// depend on thread count.
struct Rng {
    uint64_t s = 0x9E3779B97F4A7C15ull;
    explicit Rng(uint64_t seed = 1) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) { Next(); }
    uint64_t Next() {
        s += 0x9E3779B97F4A7C15ull;
        uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float Float() { return static_cast<float>(Next() >> 40) / 16777216.0f; }
    float Range(float a, float b) { return a + (b - a) * Float(); }
    uint32_t Index(uint32_t n) { return n ? static_cast<uint32_t>(Next() % n) : 0u; }
};

} // namespace mage::city
