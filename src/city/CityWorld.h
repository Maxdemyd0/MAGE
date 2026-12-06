// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Engine integration of the living city. Renderer independent: it only touches the ECS Registry.
//
//   CitySim (2D simulation, fixed step)  --Sync-->  entities (Transform + Mesh/Model attached by the app)
//
// * Persistent IDs: every simulated agent has a 64-bit id (kind | sim index) that survives
//   despawn / respawn (streaming), save/load and forced respawns.
// * Streaming: an entity exists only for agents near a focus point (camera / player) and for
//   pedestrians that are outdoors; hysteresis avoids flicker. The simulation never stops.
// * Interpolation: the sim advances in fixed steps; Sync(alpha) blends the previous and current
//   step so motion is smooth at any render rate. Teleports (recovery / respawn) snap.
// * Visual state: wheel spin, steering angle, brake lights, headlights, indicator, pedestrian
//   animation state/speed/umbrella are derived from the sim and stored as components, so any
//   renderer, animator or audio layer can consume them.
// * Player: the player (on foot or in a vehicle) is injected as a body that pedestrians steer
//   around and traffic brakes / changes lane for; a blocked driver honks.
// Coordinates: sim (x, y) -> world (x, ground, y). Yaw 0 faces +Z; yaw = atan2(heading.x, heading.y).

#include "city/CitySim.h"
#include "core/ECS.h"

#include <functional>
#include <unordered_map>

namespace mage::city {

enum class AgentKind : uint8_t { Vehicle = 1, Pedestrian = 2 };

constexpr uint64_t MakePersistentId(AgentKind k, uint32_t simId) { return (static_cast<uint64_t>(k) << 32) | simId; }
constexpr AgentKind PersistentKind(uint64_t id) { return static_cast<AgentKind>(id >> 32); }
constexpr uint32_t PersistentIndex(uint64_t id) { return static_cast<uint32_t>(id & 0xFFFFFFFFu); }

struct CityAgentComponent {
    AgentKind kind = AgentKind::Vehicle;
    uint32_t simId = 0;
    uint64_t persistentId = 0;
    uint32_t variant = 0;   // deterministic look (body style / outfit) hashed from the persistent id
};

enum class PedAnim : uint8_t { Idle, Walk, Run, WaitCross, Cross, Umbrella };

struct CityVehicleVisual {
    float speed = 0.0f;       // m/s
    float wheelAngle = 0.0f;  // rolling angle (rad), advances with distance
    float steerAngle = 0.0f;  // front wheel steering (rad, + = right)
    float yawRate = 0.0f;
    bool brakeLights = false, headlights = false, indicatorLeft = false, indicatorRight = false;
    bool parked = false;
    float wheelBase = 2.7f, wheelRadius = 0.33f;
};

struct CityPedVisual {
    PedAnim anim = PedAnim::Idle;
    float speed = 0.0f;
    float animSpeed = 1.0f;   // playback rate matching ground speed (stride ~0.75 m per cycle at 1.4 m/s)
    float stridePhase = 0.0f; // 0..1, advances with distance; footstep events fire at 0 and 0.5
    bool umbrella = false;
};

struct CityInterpComponent {
    glm::vec3 prevPos{0.0f}, currPos{0.0f};
    float prevYaw = 0.0f, currYaw = 0.0f;
    glm::vec3 offsetPrev{0.0f}, offsetCurr{0.0f}; // decaying visual offset that hides discrete sim jumps (lane changes)
};

enum class CityAudioEventKind : uint8_t { Footstep, Horn, Impact };
struct CityAudioEvent {
    CityAudioEventKind kind;
    uint64_t persistentId;
    glm::vec3 position;
};

struct PlayerBody {
    bool present = false;
    Vec2 pos{0, 0};
    Vec2 velocity{0, 0};
    float radius = 0.35f;      // on foot ~0.35, in a vehicle ~half width
    float length = 0.7f;       // along the road (vehicle ~4.5)
    bool inVehicle = false;
    bool vehicleAlreadyInTraffic = false;
    Entity entity = NullEntity;  // optional: the player's own entity (excluded from nothing; informational)
};

struct CityWorldConfig {
    float simStep = 1.0f / 60.0f;
    float spawnRadius = 220.0f;       // entities exist within this distance of a focus point
    float despawnRadius = 250.0f;     // ... and are removed beyond this (hysteresis)
    float teleportDistance = 8.0f;    // per-step jumps beyond this snap instead of interpolating
    float groundY = 0.0f;
    int maxStepsPerSync = 8;          // spiral-of-death guard
    float hornAfterBlockedSeconds = 3.0f;
    float headlightHour0 = 18.5f, headlightHour1 = 6.0f; // headlights on between these clock hours
};

struct CityWorldStats {
    int vehicleEntities = 0, pedEntities = 0;
    uint64_t spawned = 0, despawned = 0, steps = 0, snaps = 0, horns = 0;
    double syncUs = 0.0;
};

class CityWorld {
public:
    // Called right after a new entity got its default components. The application attaches the
    // renderable (MeshComponent / ModelComponent / AnimatorComponent ...) and may adjust audio.
    using SpawnHook = std::function<void(Registry&, Entity, const CityAgentComponent&)>;
    // Called just before an entity is destroyed (streaming out).
    using DespawnHook = std::function<void(Registry&, Entity, const CityAgentComponent&)>;

    CityWorld(CitySim& sim, Registry& registry, const CityWorldConfig& cfg = {});

    void SetSpawnHook(SpawnHook h) { m_spawn = std::move(h); }
    void SetDespawnHook(DespawnHook h) { m_despawn = std::move(h); }
    void SetFocus(std::vector<Vec2> points);   // forwards to the sim LOD as well
    void SetPlayer(const PlayerBody& p) { m_player = p; }
    const PlayerBody& Player() const { return m_player; }

    // Advances the simulation in fixed steps for 'dt' real seconds, then updates entities.
    void Update(float dt);
    // Applies the pending interpolation phase to entity transforms (called by Update; exposed for tests).
    void ApplyInterpolation(float alpha);

    Entity EntityOf(uint64_t persistentId) const;   // NullEntity when streamed out
    bool IsLoaded(uint64_t persistentId) const { return EntityOf(persistentId) != NullEntity; }
    // Removes every entity (city unload). The simulation state is kept: Update() streams them back.
    void UnloadEntities();
    // Streams everything within range in immediately (no waiting for the next Update).
    void StreamNow();

    // Audio / gameplay events produced since the last call.
    std::vector<CityAudioEvent> TakeAudioEvents();

    Registry& GetRegistry() const { return m_reg; }
    CitySim& Sim() { return m_sim; }
    const CitySim& Sim() const { return m_sim; }
    const CityWorldStats& Stats() const { return m_stats; }
    const CityWorldConfig& Config() const { return m_cfg; }
    float Alpha() const { return m_alpha; }

    // --- save / load of the persistent world state (agent identity + visual state) -------------
    // The simulation itself is deterministic from (city description, seed, populate, steps), so a
    // save stores that recipe plus the player and clock; loading replays to the same state hash.
    struct SaveData {
        uint64_t seed = 1;
        int vehicles = 0, peds = 0;
        uint64_t steps = 0;
        double clockHours = 9.0;
        float rain = 0.0f, snow = 0.0f;
        uint64_t stateHash = 0;
        std::vector<uint64_t> loadedIds;
    };
    SaveData Capture(uint64_t seed, int vehicles, int peds) const;

    // Per-entity helpers for tests / debug views.
    const CityVehicleVisual* VehicleVisual(Entity e) const { return m_reg.TryGet<CityVehicleVisual>(e); }

private:
    struct VehicleHistory { Vec2 heading{1, 0}; Vec2 pos{0, 0}; float blocked = 0.0f; bool init = false; bool hornSent = false; float blinkLatch = 0.0f; };
    struct PedHistory { Vec2 pos{0, 0}; bool init = false; float phase = 0.0f; };

    void Stream();
    void StepOnce();
    void CaptureStep();
    void UpdatePlayerBody();
    Entity SpawnAgent(AgentKind kind, uint32_t simId);
    void Despawn(uint64_t pid);
    bool WantVehicle(const Vehicle& v) const;
    bool WantPed(const Pedestrian& p) const;
    bool InRange(Vec2 p, float radius) const;
    glm::vec3 ToWorld(Vec2 p) const { return {p.x, m_cfg.groundY, p.y}; }
    static float YawOf(Vec2 h) { return std::atan2(h.x, h.y); }
    bool Night() const;

    CitySim& m_sim;
    Registry& m_reg;
    CityWorldConfig m_cfg;
    SpawnHook m_spawn;
    DespawnHook m_despawn;
    std::vector<Vec2> m_focus;
    PlayerBody m_player;
    uint32_t m_playerObstacle = 0xFFFFFFFFu;
    bool m_playerObstacleActive = false;
    std::unordered_map<uint64_t, Entity> m_entities;
    std::vector<VehicleHistory> m_vh;
    std::vector<PedHistory> m_ph;
    std::vector<CityAudioEvent> m_events;
    float m_acc = 0.0f, m_alpha = 0.0f;
    CityWorldStats m_stats;
};

} // namespace mage::city
