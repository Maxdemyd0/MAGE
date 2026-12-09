// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/CityTextures.h"

#include <algorithm>
#include <cmath>

namespace mage {
namespace {

float Hash(int x, int y, int seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(seed) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
}

// Tiling value noise: `cells` lattice cells across the texture.
float Noise(float u, float v, int cells, int seed) {
    const float x = u * static_cast<float>(cells), y = v * static_cast<float>(cells);
    const int xi = static_cast<int>(std::floor(x)), yi = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(xi), fy = y - static_cast<float>(yi);
    const float sx = fx * fx * (3.0f - 2.0f * fx), sy = fy * fy * (3.0f - 2.0f * fy);
    auto at = [&](int i, int j) { return Hash((i % cells + cells) % cells, (j % cells + cells) % cells, seed); };
    const float a = at(xi, yi) + (at(xi + 1, yi) - at(xi, yi)) * sx;
    const float b = at(xi, yi + 1) + (at(xi + 1, yi + 1) - at(xi, yi + 1)) * sx;
    return a + (b - a) * sy;
}

struct Texel { float shade; float height; };

Texel Surface(CityTexture kind, float u, float v) {
    const float grain = Noise(u, v, 128, 11), mid = Noise(u, v, 24, 23), broad = Noise(u, v, 5, 37);
    switch (kind) {
    case CityTexture::Asphalt: {
        const float stone = Noise(u, v, 96, 5);
        return {0.84f + 0.22f * (grain - 0.5f) + (stone > 0.72f ? 0.14f : 0.0f) + 0.18f * (broad - 0.5f), 0.6f * stone + 0.4f * grain};
    }
    case CityTexture::Pavement: {              // 3 x 3 slabs of 1 m with recessed joints
        const float su = u * 3.0f, sv = v * 3.0f;
        const float du = std::min(su - std::floor(su), std::ceil(su) - su), dv = std::min(sv - std::floor(sv), std::ceil(sv) - sv);
        const bool joint = std::min(du, dv) < 0.018f;
        const float slab = Hash(static_cast<int>(su) % 3, static_cast<int>(sv) % 3, 41);
        return {joint ? 0.68f : 0.92f + 0.10f * (slab - 0.5f) + 0.10f * (grain - 0.5f) + 0.10f * (mid - 0.5f), joint ? 0.0f : 0.8f + 0.1f * grain};
    }
    case CityTexture::Brick: {                 // 8 courses, 4 bricks across, running bond
        const float row = v * 16.0f;
        const int r = static_cast<int>(row);
        const float col = u * 6.0f + (r % 2 ? 0.5f : 0.0f);
        const int c = static_cast<int>(col) % 6;
        const bool mortar = (row - std::floor(row)) < 0.12f || (col - std::floor(col)) < 0.05f;
        return {mortar ? 1.0f : 0.80f + 0.26f * (Hash(c, r, 53) - 0.5f) + 0.12f * (grain - 0.5f), mortar ? 0.15f : 0.8f + 0.15f * grain};
    }
    case CityTexture::Plaster: {               // render with faint panel joints
        const float sv = v * 2.0f;
        const bool joint = (sv - std::floor(sv)) < 0.012f;
        return {joint ? 0.82f : 0.95f + 0.09f * (mid - 0.5f) + 0.06f * (grain - 0.5f) + 0.07f * (broad - 0.5f), joint ? 0.2f : 0.6f + 0.2f * grain};
    }
    case CityTexture::Wood: {
        const float ring = Noise(u, v * 0.25f, 40, 61);
        const bool seam = (u * 6.0f - std::floor(u * 6.0f)) < 0.03f;
        return {seam ? 0.65f : 0.82f + 0.34f * (ring - 0.5f) + 0.10f * (grain - 0.5f), seam ? 0.1f : ring};
    }
    default: {                                 // sand ripples
        const float ripple = 0.5f + 0.5f * std::sin((v * 14.0f + broad * 2.0f) * 6.2831853f);
        return {0.93f + 0.12f * (grain - 0.5f) + 0.05f * (ripple - 0.5f), 0.5f * ripple + 0.5f * grain};
    }
    }
}

uint8_t Byte(float x) { return static_cast<uint8_t>(std::clamp(x, 0.0f, 1.0f) * 255.0f + 0.5f); }

} // namespace

CityTextureImage MakeCityTexture(CityTexture kind, int size) {
    CityTextureImage out;
    out.size = std::max(8, size);
    switch (kind) {
    case CityTexture::Asphalt: out.metres = 3.0f; break;
    case CityTexture::Pavement: out.metres = 3.0f; break;
    case CityTexture::Brick: out.metres = 1.5f; break;
    case CityTexture::Plaster: out.metres = 4.0f; break;
    case CityTexture::Wood: out.metres = 1.0f; break;
    default: out.metres = 4.0f; break;
    }
    const float bump = kind == CityTexture::Asphalt ? 0.45f : kind == CityTexture::Brick ? 1.6f : kind == CityTexture::Pavement ? 0.6f : 0.8f;
    const int n = out.size;
    out.baseColor.resize(static_cast<size_t>(n) * n * 4);
    out.normal.resize(out.baseColor.size());
    std::vector<float> height(static_cast<size_t>(n) * n);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const Texel t = Surface(kind, (static_cast<float>(x) + 0.5f) / n, (static_cast<float>(y) + 0.5f) / n);
            const size_t i = static_cast<size_t>(y) * n + x;
            height[i] = t.height;
            out.baseColor[i * 4 + 0] = out.baseColor[i * 4 + 1] = out.baseColor[i * 4 + 2] = Byte(t.shade);
            out.baseColor[i * 4 + 3] = 255;
        }
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const float dx = (height[static_cast<size_t>(y) * n + (x + 1) % n] - height[static_cast<size_t>(y) * n + (x + n - 1) % n]) * bump;
            const float dy = (height[static_cast<size_t>((y + 1) % n) * n + x] - height[static_cast<size_t>((y + n - 1) % n) * n + x]) * bump;
            const float len = std::sqrt(dx * dx + dy * dy + 1.0f);
            const size_t i = (static_cast<size_t>(y) * n + x) * 4;
            out.normal[i + 0] = Byte(0.5f - 0.5f * dx / len);
            out.normal[i + 1] = Byte(0.5f - 0.5f * dy / len);
            out.normal[i + 2] = Byte(0.5f + 0.5f / len);
            out.normal[i + 3] = 255;
        }
    return out;
}

} // namespace mage
