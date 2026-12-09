// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - lightweight sparse-set Entity Component System.
//
// Entities are 32-bit handles: 20-bit index + 12-bit generation (stale handles are detected).
// Every component type gets its own densely packed pool (sparse set), so iteration over a
// component type is a linear walk over contiguous memory.

#include <cstdint>
#include <memory>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace mage {

// ============================================================================ Entity handle
using Entity = uint32_t;
inline constexpr Entity NullEntity = 0xFFFFFFFFu;
inline constexpr uint32_t kEntityIndexBits = 20;
inline constexpr uint32_t kEntityIndexMask = (1u << kEntityIndexBits) - 1u;
inline constexpr uint32_t kEntityGenerationMask = 0xFFFu;

constexpr uint32_t EntityIndex(Entity e) { return e & kEntityIndexMask; }
constexpr uint32_t EntityGeneration(Entity e) { return (e >> kEntityIndexBits) & kEntityGenerationMask; }
constexpr Entity MakeEntity(uint32_t index, uint32_t generation) {
    return (index & kEntityIndexMask) | ((generation & kEntityGenerationMask) << kEntityIndexBits);
}

// ============================================================================ Components
struct NameComponent {
    std::string name;
};

struct TransformComponent {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f}; // (w, x, y, z)
    glm::vec3 scale{1.0f};

    MAGE_API glm::mat4 Matrix() const;
};

struct MeshComponent {
    uint32_t mesh = 0;               // MeshHandle from the renderer's MeshLibrary
    glm::vec3 albedo{0.8f};
    float metallic = 0.0f;
    float roughness = 0.6f;
    float checkerScale = 0.0f;       // > 0 : world-space procedural checkerboard (meters per tile)
    glm::vec3 emissive{0.0f};           // radiance (path tracer units, ~25 000 cd/m^2 each)
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.05f;
    float transmission = 0.0f;         // thin-walled glass (albedo = tint)
    float ior = 1.5f;
    uint32_t baseColorTexture = 0;     // TextureHandles, 0 = none
    uint32_t metallicRoughnessTexture = 0;
    uint32_t normalTexture = 0;
    uint32_t emissiveTexture = 0;
    bool visible = true;
    bool castShadows = true;
};

// An imported model (all its parts, with their own materials).
struct ModelComponent {
    uint32_t model = 0xFFFFFFFFu;    // AssetManager ModelHandle
    bool visible = true;
    bool castShadows = true;
};

// Plays clips on an imported model with a skeleton or animated nodes. Start clips with PlayClip().
struct AnimatorComponent {
    int clip = -1;                   // into Model::rig.clips, -1 = rest pose
    float time = 0.0f;               // seconds
    float speed = 1.0f;              // negative plays backwards
    bool loop = true;
    bool playing = false;
    bool inPlace = false;            // remove the clip's horizontal travel
    int blendClip = -1;              // phase-synchronized secondary clip
    float blendWeight = 0.0f;
    int layerClip = -1;
    int layerRoot = -1;              // subtree root, negative = whole rig
    float layerTime = 0.0f;
    float layerWeight = 0.0f;
    bool layerAdditive = false;      // rest pose is the reference
    struct PhysicalBone { int node; glm::mat4 model; };
    std::shared_ptr<const std::vector<PhysicalBone>> physicalBones;
    float physicalWeight = 0.0f;
    bool extractRootMotion = false;
    glm::vec3 rootMotionDelta{0.0f};  // model space, updated each frame
    uint32_t evaluateEvery = 1;      // LOD cadence, playback and markers still advance
    int lookJoint = -1, leanJoint = -1, pelvisJoint = -1;
    float lookYaw = 0.0f, leanRoll = 0.0f, pelvisDrop = 0.0f;
    struct FootTarget {
        int hip = -1, knee = -1, foot = -1;
        glm::vec3 position{0.0f}, normal{0.0f, 1.0f, 0.0f};
        float weight = 0.0f;
    };
    FootTarget feet[2];
    // Crossfade state.
    int prevClip = -1;
    float prevTime = 0.0f;
    float prevSpeed = 1.0f;
    bool prevLoop = true;
    bool fromSnapshot = false;
    bool captureSnapshot = false;
    float fadeTime = 0.0f;
    float fadeDuration = 0.0f;
};

enum class BodyMotion : uint8_t { Static, Kinematic, Dynamic };

struct RigidBodyComponent {
    uint32_t body = 0xFFFFFFFFu;     // PhysicsWorld BodyHandle
    BodyMotion motion = BodyMotion::Static;
    // Fixed-step interpolation state (previous / current physics pose).
    glm::vec3 prevPosition{0.0f};
    glm::vec3 currPosition{0.0f};
    glm::quat prevRotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat currRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

enum class DriverPhase : uint8_t { OnFoot, Approaching, Entering, Driving, Exiting, Passenger };

// A walking character (PhysicsWorld character). The entity's transform follows it.
struct CharacterComponent {
    uint32_t character = 0xFFFFFFFFu; // PhysicsWorld CharacterHandle, invalid while disabled
    // Shape and abilities (shape changes apply when the character is enabled again).
    float radius = 0.3f;
    float height = 1.8f;
    float mass = 75.0f;
    float originHeight = 0.0f;       // entity origin above the feet
    float jumpSpeed = 4.6f;
    float stepHeight = 0.4f;
    float maxSlopeDegrees = 48.0f;
    float pushForce = 250.0f;
    float acceleration = 22.0f;
    float deceleration = 28.0f;
    float crouchHeight = 1.15f;
    bool crouchRequested = false;
    bool crouched = false;
    float airAcceleration = 5.0f;
    float turnSpeed = 10.0f;         // rad/s towards the movement direction
    float knockdownSpeed = 4.0f;     // hits that change the velocity by more than this knock it over (m/s)
    float knockdownSeconds = 2.4f;
    bool physicalKnockdown = false;
    bool groundIK = false;
    float animationOverrideRemaining = 0.0f;
    bool autoAnimate = true;         // idle / walk / run / fall / knockdown clips follow the movement
    // Input (written by scripts, consumed every fixed step).
    glm::vec3 moveVelocity{0.0f};    // desired horizontal velocity, world space (m/s)
    bool useFacingHeading = false;   // preserve facing while strafing
    float facingHeading = 0.0f;
    bool jump = false;               // consumed by the next fixed step
    DriverPhase driverPhase = DriverPhase::OnFoot;
    Entity interactionVehicle = NullEntity;
    // State after the last fixed step.
    bool grounded = false;
    bool sliding = false;
    glm::vec3 velocity{0.0f};
    glm::vec3 groundVelocity{0.0f};
    glm::vec3 groundNormal{0.0f, 1.0f, 0.0f};
    float airTime = 0.0f;
    float landingSpeed = 0.0f;       // > 0 only in the step that lands
    float impactSpeed = 0.0f;        // > 0 only in steps where a moving body hit it
    uint32_t impactEntity = 0xFFFFFFFFu;
    float knockedDown = 0.0f;        // seconds left without control
    bool startKnockdownClip = false;
    bool running = false;            // animation hysteresis
    // Fixed-step interpolation (feet position, heading in radians, 0 = +Z).
    glm::vec3 prevPosition{0.0f};
    glm::vec3 currPosition{0.0f};
    float prevHeading = 0.0f;
    float heading = 0.0f;
    // Footsteps (environment audio): distance walked since the last step.
    bool footsteps = true;
    float stepDistance = 0.0f;
    float waterDepth = 0.0f;         // at the feet, after the last fixed step (wading / swimming)
};

struct CharacterRagdollComponent {
    struct Bone { int node; glm::vec3 center; };
    std::vector<Bone> bones;
    uint32_t handle = 0xFFFFFFFFu;
    float remaining = 0.0f;
    float recovery = 0.0f;
    bool autoAnimate = true;
    glm::vec3 start{0.0f};
};

// Navigation handles of a character or vehicle, managed by the engine. Characters become steered
// agents with Engine::NavigateTo; everything else that moves is an obstacle to them.
struct NavAgentComponent {
    uint32_t handles[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}; // NavWorld handles (long vehicles use two circles)
    bool steered = false;
    bool drives = false;             // wrote the character's velocity in the last step
};

// Environment surface material of a static body (wetness, puddles, snow, grip, footsteps, acoustics).
// The id comes from EnvironmentSystem::FindMaterial; Engine::SpawnPrimitive sets it from SpawnDesc::surface.
struct SurfaceComponent {
    uint8_t material = 0xFF;
};

// A sound that follows the entity. The engine creates the emitter on the next frame and destroys it
// with the entity (safe while sectors stream in and out).
struct AudioSourceComponent {
    std::string file;                // path or "mage://..." built-in sound
    float volume = 1.0f, pitch = 1.0f;
    float minDistance = 2.0f, maxDistance = 40.0f;
    bool loop = true, spatial = true, occlusion = true, outdoor = false, playing = true;
    uint8_t bus = 1;                 // AudioBus (1 = Effects)
    int priority = 128;
    glm::vec3 offset{0.0f};
    uint32_t emitter = 0;            // AudioEngine handle (managed)
};

// The audio listener follows this entity (otherwise the camera).
struct AudioListenerComponent {
    glm::vec3 offset{0.0f, 1.6f, 0.0f};
};

// Environmental particles emitted at the entity (chimney smoke, sparks, a fountain's mist).
struct ParticleEmitterComponent {
    uint8_t kind = 1;                // ParticleKind (1 = smoke)
    float rate = 20.0f;
    float lifetime = 4.0f;
    float size = 0.4f;
    glm::vec3 offset{0.0f};
    glm::vec3 velocity{0.0f, 1.0f, 0.0f};
    glm::vec4 color{0.6f, 0.6f, 0.6f, 0.5f};
    bool enabled = true;
};

struct VehicleSeat {
    glm::vec3 position{0.0f};        // chassis local, feet anchor when seated
    glm::vec3 access{0.0f};          // chassis local door point (x sign selects side)
    bool driver = false;
    bool eitherSide = false;
    Entity occupant = NullEntity;    // includes approach reservations
    float door = 0.0f;
    int8_t openSide = 0;
};

struct VehicleComponent {
    uint32_t vehicle = 0xFFFFFFFFu;  // PhysicsWorld VehicleHandle
    glm::vec3 bodyHalfExtents{0.9f, 0.3f, 2.2f};
    std::vector<VehicleSeat> seats{
        {{0.42f,0.02f,0.30f}, {0.9f,0.0f,0.45f}, true, true},
        {{-0.42f,0.02f,0.30f}, {-0.9f,0.0f,0.45f}},
        {{0.42f,0.04f,-0.65f}, {0.9f,0.0f,-0.75f}},
        {{-0.42f,0.04f,-0.65f}, {-0.9f,0.0f,-0.75f}}
    };
    bool proceduralShell = true;
    // A city traffic coordinator can expose its sole kinematic chassis for passengers.
    uint32_t aiInteractionBody = 0xFFFFFFFFu;
    float aiSpeedKmh = 0.0f;
    Entity driver = NullEntity;      // reserved by the gameplay controller while approaching or seated
    float damage = 0.0f;            // accumulated cosmetic impact severity, 0..1
    // Driver input (written by C# scripts or native controllers, consumed every fixed step).
    float throttle = 0.0f;           // -1..1 (negative = reverse)
    float steering = 0.0f;           // -1..1 (positive = right)
    float brake = 0.0f;              //  0..1
    float handBrake = 0.0f;          //  0..1
};

struct ScriptComponent {
    std::string className;           // fully-qualified C# type, e.g. "GameScripts.TestVehicleScript"
    bool instantiated = false;
};

struct SectorComponent {
    int32_t x = 0;
    int32_t z = 0;
};

// ============================================================================ Pools
namespace detail {
// Component type ids are assigned by name inside MAGE_Engine, so the engine DLL and every
// executable/plugin that instantiates Registry templates agree on the same id per type.
MAGE_API uint32_t ComponentTypeIdFromName(const char* uniqueTypeName);
template <class T>
uint32_t ComponentTypeId() {
    static const uint32_t id = ComponentTypeIdFromName(typeid(T).name());
    return id;
}
} // namespace detail

class IComponentPool {
public:
    virtual ~IComponentPool() = default;
    virtual bool Contains(Entity e) const = 0;
    virtual void Remove(Entity e) = 0;
    virtual size_t Size() const = 0;
};

template <class T>
class ComponentPool final : public IComponentPool {
public:
    static constexpr uint32_t kInvalid = 0xFFFFFFFFu;

    template <class... Args>
    T& Emplace(Entity e, Args&&... args) {
        const uint32_t idx = EntityIndex(e);
        if (idx >= m_sparse.size()) m_sparse.resize(static_cast<size_t>(idx) + 1, kInvalid);
        if (m_sparse[idx] != kInvalid) {
            const uint32_t slot = m_sparse[idx];
            m_dense[slot] = e;
            m_data[slot] = T(std::forward<Args>(args)...);
            return m_data[slot];
        }
        m_sparse[idx] = static_cast<uint32_t>(m_dense.size());
        m_dense.push_back(e);
        m_data.emplace_back(std::forward<Args>(args)...);
        return m_data.back();
    }

    bool Contains(Entity e) const override {
        const uint32_t idx = EntityIndex(e);
        return idx < m_sparse.size() && m_sparse[idx] != kInvalid && m_dense[m_sparse[idx]] == e;
    }

    T* TryGet(Entity e) { return Contains(e) ? &m_data[m_sparse[EntityIndex(e)]] : nullptr; }
    const T* TryGet(Entity e) const { return Contains(e) ? &m_data[m_sparse[EntityIndex(e)]] : nullptr; }

    void Remove(Entity e) override {
        if (!Contains(e)) return;
        const uint32_t idx = EntityIndex(e);
        const uint32_t slot = m_sparse[idx];
        const uint32_t last = static_cast<uint32_t>(m_dense.size() - 1);
        if (slot != last) {
            m_dense[slot] = m_dense[last];
            m_data[slot] = std::move(m_data[last]);
            m_sparse[EntityIndex(m_dense[slot])] = slot;
        }
        m_dense.pop_back();
        m_data.pop_back();
        m_sparse[idx] = kInvalid;
    }

    size_t Size() const override { return m_dense.size(); }
    Entity EntityAt(size_t i) const { return m_dense[i]; }
    T& DataAt(size_t i) { return m_data[i]; }

private:
    std::vector<uint32_t> m_sparse;
    std::vector<Entity> m_dense;
    std::vector<T> m_data;
};

// ============================================================================ Registry
class MAGE_API Registry {
public:
    Registry() = default;
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;
    Registry(Registry&&) noexcept = default;
    Registry& operator=(Registry&&) noexcept = default;

    Entity Create();
    void Destroy(Entity e);
    bool Valid(Entity e) const;
    size_t AliveCount() const { return m_aliveCount; }
    void Clear();

    template <class T, class... Args>
    T& Add(Entity e, Args&&... args) { return Pool<T>().Emplace(e, std::forward<Args>(args)...); }

    template <class T>
    void Remove(Entity e) {
        if (auto* pool = FindPool<T>()) pool->Remove(e);
    }

    template <class T>
    bool Has(Entity e) const {
        const auto* pool = FindPool<T>();
        return pool && pool->Contains(e);
    }

    template <class T>
    T* TryGet(Entity e) {
        auto* pool = FindPool<T>();
        return pool ? pool->TryGet(e) : nullptr;
    }
    template <class T>
    const T* TryGet(Entity e) const {
        const auto* pool = FindPool<T>();
        return pool ? pool->TryGet(e) : nullptr;
    }

    template <class T>
    T& Get(Entity e) { return *Pool<T>().TryGet(e); }

    // Iterate every entity owning all of <First, Rest...>: fn(Entity, First&, Rest&...).
    // Adding/removing *other* entities' components during iteration is safe.
    template <class First, class... Rest, class Fn>
    void Each(Fn&& fn) {
        auto& first = Pool<First>();
        for (size_t i = 0; i < first.Size(); ++i) {
            const Entity e = first.EntityAt(i);
            if constexpr (sizeof...(Rest) == 0) {
                fn(e, first.DataAt(i));
            } else {
                if (!(Has<Rest>(e) && ...)) continue;
                fn(e, first.DataAt(i), *Pool<Rest>().TryGet(e)...);
            }
        }
    }

    // Iterate all live entities: fn(Entity).
    template <class Fn>
    void ForEachEntity(Fn&& fn) const {
        for (uint32_t i = 0; i < m_generations.size(); ++i)
            if (m_alive[i]) fn(MakeEntity(i, m_generations[i]));
    }

    template <class T>
    ComponentPool<T>& Pool() {
        const uint32_t id = detail::ComponentTypeId<T>();
        if (id >= m_pools.size()) m_pools.resize(static_cast<size_t>(id) + 1);
        if (!m_pools[id]) m_pools[id] = std::make_unique<ComponentPool<T>>();
        return *static_cast<ComponentPool<T>*>(m_pools[id].get());
    }

private:
    template <class T>
    ComponentPool<T>* FindPool() const {
        const uint32_t id = detail::ComponentTypeId<T>();
        return id < m_pools.size() ? static_cast<ComponentPool<T>*>(m_pools[id].get()) : nullptr;
    }

    std::vector<uint32_t> m_generations;
    std::vector<uint8_t> m_alive;
    std::vector<uint32_t> m_freeList;
    std::vector<std::unique_ptr<IComponentPool>> m_pools;
    size_t m_aliveCount = 0;
};

} // namespace mage
