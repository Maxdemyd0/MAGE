// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - city sound: drives the real AudioEngine from the traffic / pedestrian simulation.
// Tyre layers (dry / wet) on the nearest moving vehicles, engine load colouring, brake squeal, horns,
// surface-aware footsteps (plus a wet layer), a traffic bed that follows the nearby vehicle count and
// street reverb over the downtown blocks. Distance, direction, occlusion and voice virtualization are
// the AudioEngine's own. Independent of the Engine class, so it can be rendered offline in tests.

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace mage {

class AudioEngine;

struct CityVehicleSound {
    uint64_t id = 0;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float speed = 0.0f;           // m/s
    bool parked = false;
    uint32_t engineEmitter = 0;   // the vehicle's engine loop (0 = none); gets the load colouring
};

enum class CitySurface : uint8_t { Asphalt, Concrete, Grass, Gravel };

struct CityAudioStats {
    uint32_t tyreEmitters = 0;
    uint32_t nearbyVehicles = 0;
    uint64_t footsteps = 0, horns = 0, squeals = 0;
};

class MAGE_API CityAudio {
public:
    static constexpr size_t kMaxTyreEmitters = 12;
    static constexpr float kTyreRange = 45.0f;

    // Registers the city's own synthesized sounds. The built-in "mage://" bank must already be registered.
    bool Init(AudioEngine& audio);
    // Downtown street reverb (outdoor zone). Replaces the previous one.
    void SetDowntown(AudioEngine& audio, const glm::vec2& centre, float radius);
    // Once per frame.
    void Update(AudioEngine& audio, const glm::vec3& listener, const std::vector<CityVehicleSound>& vehicles, float rain, float dt);
    void Footstep(AudioEngine& audio, const glm::vec3& position, CitySurface surface, float rain);
    void Horn(AudioEngine& audio, const glm::vec3& position);
    // Stops everything this object created (city unload / rebuild / mode change).
    void Shutdown(AudioEngine& audio);
    const CityAudioStats& Stats() const { return m_stats; }

private:
    struct Tyre { uint32_t emitter = 0; bool wet = false; bool seen = false; };
    struct History { float speed = 0.0f; float accel = 0.0f; float squealCooldown = 0.0f; bool seen = false; };
    std::unordered_map<uint64_t, Tyre> m_tyres;
    std::unordered_map<uint64_t, History> m_history;
    uint32_t m_bed = 0;
    uint32_t m_zone = 0;
    uint32_t m_stepCounter = 0;
    CityAudioStats m_stats;
};

} // namespace mage
