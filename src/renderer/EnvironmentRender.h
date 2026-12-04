// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// MAGE - what the renderers need from the environment each frame (filled by EnvironmentSystem).
// Both the raster renderer and the path tracer read it; features one of them cannot draw have
// documented fallbacks (see docs/ENVIRONMENT.md).

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include "environment/Environment.h"

namespace mage {

struct EnvFogVolume {
    glm::vec3 min{0.0f}, max{0.0f};
    float density = 0.0f;           // 1/m
    float edgeFade = 1.0f;
    glm::vec3 color{1.0f};
};

struct EnvWaterBody {
    glm::vec2 min{0.0f}, max{0.0f};
    float level = 0.0f;             // rest height (rain raised)
    float bottom = -3.0f;
    glm::vec3 absorption{0.45f, 0.09f, 0.06f};
    glm::vec3 scatter{0.02f, 0.09f, 0.11f};
    float turbidity = 0.2f;
    float ior = 1.333f;
    glm::vec2 flow{0.0f};
    std::vector<WaterWave> waves;   // up to 4 are used by the shaders
};

struct ParticleBurst {              // one-off spawns (splashes, sparks)
    ParticleKind kind = ParticleKind::Splash;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    int count = 20;
    float size = 0.15f;
    glm::vec4 color{0.8f, 0.85f, 0.9f, 0.6f};
};

struct EnvRenderSettings {
    bool enabled = false;
    float gameTime = 0.0f;          // seconds (waves, clouds)
    float realTime = 0.0f;          // seconds (particles, grass wind)
    float realDt = 0.0f;

    // Sky and sun / moon (directions point towards the body).
    glm::vec3 sunDirection{0.0f, 1.0f, 0.0f};
    glm::vec3 moonDirection{0.0f, -1.0f, 0.0f};
    glm::vec3 sunColor{1.0f};       // transmittance-tinted
    float sunElevation = 45.0f;
    float sunStrength = 1.0f;       // 0 at night, scaled by clouds
    float moonStrength = 0.0f;      // moonlight, phase and clouds included
    float moonPhase = 0.5f;
    float starVisibility = 0.0f;
    float cloudCover = 0.1f, cloudDarkness = 0.0f;
    glm::vec2 cloudOffset{0.0f};    // wind drift (m)
    float haze = 1.0f;
    float nightBrightness = 1.0f;

    // Raster lighting (derived from the above).
    glm::vec3 skyZenith{0.16f, 0.34f, 0.70f}, skyHorizon{0.68f, 0.78f, 0.90f}, groundColor{0.3f, 0.28f, 0.26f};
    float ambient = 0.65f;
    float exposure = 1.0f;          // raster auto exposure (time of day)

    // Fog and volumetrics.
    float fogDensity = 0.0f;        // 1/m at fogBaseHeight
    float fogHeightFalloff = 0.05f; // 1/m
    float fogBaseHeight = 0.0f;
    glm::vec3 fogColor{0.75f, 0.8f, 0.85f};
    float volumetricStrength = 1.0f; // light shafts
    std::vector<EnvFogVolume> fogVolumes;

    // Precipitation and wind.
    float rain = 0.0f, snow = 0.0f; // 0..1
    glm::vec3 wind{0.0f};           // m/s
    float lightning = 0.0f;         // flash 0..1
    glm::vec3 lightningPosition{0.0f};

    // Surface field (RGBA16F: wetness, puddle mm, snow mm, top height), centred on the focus.
    const uint16_t* field = nullptr;
    int fieldSize = 0;
    glm::vec2 fieldOrigin{0.0f};
    float fieldCell = 2.0f;
    uint64_t fieldVersion = 0;
    float globalWetness = 0.0f, globalSnow = 0.0f; // outside the field

    std::vector<EnvWaterBody> water;
    bool underwater = false;
    float underwaterDepth = 0.0f;
    int underwaterBody = -1;

    // Vegetation.
    const std::vector<VegetationInstance>* vegetation = nullptr;
    uint64_t vegetationVersion = 0;
    std::vector<VegetationLayer> vegetationLayers;

    // Particles.
    std::vector<ParticleEmitterDesc> emitters;
    std::vector<ParticleBurst> bursts;

    QualitySettings quality;
    bool debugField = false;        // colour surfaces by wetness / snow
};

} // namespace mage
