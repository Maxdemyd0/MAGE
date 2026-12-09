// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once

// Original procedural PBR textures for the city (generated in code: no external assets).
// All textures tile; `metres` is the world size one tile covers (city UVs are in metres).

#include "core/Export.h"

#include <cstdint>
#include <vector>

namespace mage {

enum class CityTexture : uint8_t { Asphalt, Pavement, Brick, Plaster, Wood, Sand, Count };

struct CityTextureImage {
    int size = 0;
    float metres = 1.0f;
    std::vector<uint8_t> baseColor;   // sRGB RGBA, near white so the surface colour still tints it
    std::vector<uint8_t> normal;      // tangent-space RGBA
};

MAGE_API CityTextureImage MakeCityTexture(CityTexture kind, int size = 256);

} // namespace mage
