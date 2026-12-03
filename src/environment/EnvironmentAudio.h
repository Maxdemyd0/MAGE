// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - environment-driven audio: everything the world says without a script asking for it.
//
//   weather   -> rain bed (muffled under roofs / indoors), wind, thunder after the flash (distance / 343 m/s)
//   time      -> birds by day, crickets at warm nights, a city bed always
//   water     -> lapping along water bodies, splashes on entry, muffled mix while the listener is under water
//   surfaces  -> footsteps by material, with splash / snow layers from the surface field
//   vehicles  -> engine (rpm, load), tire roll, wet hiss, skid, from physics telemetry and the road state
//   config    -> placed sounds (with day / night filters) and acoustic zones (reverb, indoor muffling)

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "audio/AudioEngine.h"
#include "environment/Environment.h"

namespace mage {

class EnvironmentSystem;

struct FootstepEvent {
    glm::vec3 position{0.0f};
    std::string surface = "concrete"; // footstep set
    float wetness = 0.0f, puddle = 0.0f, snow = 0.0f, waterDepth = 0.0f;
    float speed = 1.4f;               // m/s (louder when running)
    float weight = 1.0f;              // landing > 1
    bool listenerOwned = false;       // the player's own steps get priority
};

struct VehicleAudioInput {
    glm::vec3 position{0.0f}, velocity{0.0f}, forward{0.0f, 0.0f, 1.0f};
    float rpm = 800.0f, throttle = 0.0f, speedKmh = 0.0f;
    float slip = 0.0f;                // max wheel slip (lateral radians + longitudinal)
    float wetness = 0.0f, puddle = 0.0f, snow = 0.0f; // under the wheels
    int wheelsInContact = 4;
    bool player = false;
};

struct EnvironmentAudioStats {
    float rainVolume = 0.0f, windVolume = 0.0f, birdsVolume = 0.0f, cricketsVolume = 0.0f;
    float rainAudible = 0.0f;         // what reaches the listener (after shelter / indoor muffling)
    bool sheltered = false, underwater = false;
    uint32_t thunderScheduled = 0, footsteps = 0, splashes = 0, vehicles = 0, placedSounds = 0, zones = 0;
};

// Measures a zone's reverb from the materials around it (centre, half extents) -> parameters.
using ZoneMeasure = std::function<ReverbParams(const glm::vec3& center, const glm::vec3& halfExtents)>;

class MAGE_API EnvironmentAudio {
public:
    void Init(AudioEngine& audio, EnvironmentSystem& environment);
    void Shutdown();
    void SetZoneMeasure(ZoneMeasure fn) { m_measure = std::move(fn); }

    // Once per frame after EnvironmentSystem::Update. 'sheltered' = something solid above the listener.
    void Update(float dt, const glm::vec3& listener, bool sheltered);

    void PlayFootstep(const FootstepEvent& e);
    void PlaySplash(const glm::vec3& position, float speed);
    void PlayImpact(const glm::vec3& position, float strength);

    void UpdateVehicle(uint64_t id, const VehicleAudioInput& in);
    void RemoveVehicle(uint64_t id);

    // Re-reads placed sounds / zones from the environment config (call after editing it).
    void ConfigChanged() { m_configDirty = true; }
    const EnvironmentAudioStats& Stats() const { return m_stats; }

    // Mix controls (editor).
    float rainGain = 1.0f, windGain = 1.0f, ambienceGain = 1.0f, thunderGain = 1.0f, footstepGain = 1.0f, vehicleGain = 1.0f;

private:
    struct VehicleSound { EmitterHandle engine = 0, roll = 0, wet = 0, skid = 0; float rpmSmooth = 800.0f; };
    struct Placed { EmitterHandle emitter = 0; AudioEmitterConfig config; float fade = 0.0f; };
    void SyncConfig();
    EmitterHandle Loop(const std::string& file, AudioBus bus, float volume, bool outdoor, int priority);

    AudioEngine* m_audio = nullptr;
    EnvironmentSystem* m_env = nullptr;
    ZoneMeasure m_measure;
    EmitterHandle m_rain = 0, m_wind = 0, m_birds = 0, m_crickets = 0, m_city = 0, m_underwater = 0;
    std::vector<EmitterHandle> m_waterLaps;
    std::unordered_map<uint64_t, VehicleSound> m_vehicles;
    std::vector<Placed> m_placed;
    std::vector<ZoneHandle> m_zones;
    bool m_configDirty = true;
    uint32_t m_rng = 12345u;
    float m_shelterSmooth = 0.0f;
    EnvironmentAudioStats m_stats;
};

} // namespace mage
