// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "physics/PhysicsWorld.h"
#include <mutex>
#include <cmath>
#include <tuple>
#include "core/Log.h"
#include "renderer/Renderer.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/RegisterTypes.h>

#include "renderer/PhysicsDebugRenderer.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>

namespace mage {

// ============================================================================ Jolt glue
namespace {

void JoltTrace(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buffer[1024];
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    Log::Trace("[Jolt] {}", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool JoltAssertFailed(const char* expression, const char* message, const char* file, JPH::uint line) {
    Log::Error("[Jolt] Assert failed {}:{}: ({}) {}", file, line, expression, message ? message : "");
    return false; // don't break into the debugger, keep running
}
#endif

int s_joltRefCount = 0;

void AcquireJolt() {
    if (s_joltRefCount++ > 0) return;
    JPH::RegisterDefaultAllocator();
    JPH::Trace = JoltTrace;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = JoltAssertFailed;)
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void ReleaseJolt() {
    if (--s_joltRefCount > 0) return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

// Broadphase layers: static geometry lives in its own tree so it never needs re-balancing.
namespace BroadPhaseLayers {
constexpr JPH::BroadPhaseLayer NonMoving(0);
constexpr JPH::BroadPhaseLayer Moving(1);
constexpr JPH::uint Count = 2;
} // namespace BroadPhaseLayers

constexpr JPH::ObjectLayer ToLayer(ObjectLayer l) { return static_cast<JPH::ObjectLayer>(l); }

class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return layer == ToLayer(ObjectLayer::StaticWorld) ? BroadPhaseLayers::NonMoving : BroadPhaseLayers::Moving;
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer == BroadPhaseLayers::NonMoving ? "NON_MOVING" : "MOVING";
    }
#endif
};

class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer bp) const override {
        if (layer == ToLayer(ObjectLayer::StaticWorld)) return bp == BroadPhaseLayers::Moving;
        return true;
    }
};

class ObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        const auto staticWorld = ToLayer(ObjectLayer::StaticWorld);
        const auto character = ToLayer(ObjectLayer::Character);
        const auto ragdoll = ToLayer(ObjectLayer::Ragdoll);
        if (a == ragdoll && b == ragdoll) return false; // constrained limbs cannot push one another
        if (a == character || b == character) return false; // query-only body
        if (a == staticWorld) return b != staticWorld; // STATIC_WORLD vs everything that moves
        return true;                                   // DYNAMIC_PROP / VEHICLE / RAGDOLL collide with all
    }
};

JPH::Vec3 ToJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::RVec3 ToJoltR(const glm::vec3& v) { return JPH::RVec3(v.x, v.y, v.z); }
JPH::Quat ToJolt(const glm::quat& q) {
    const glm::quat n = glm::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
glm::vec3 ToGlm(JPH::Vec3Arg v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }
#ifdef JPH_DOUBLE_PRECISION
glm::vec3 ToGlm(JPH::RVec3Arg v) {
    return glm::vec3(static_cast<float>(v.GetX()), static_cast<float>(v.GetY()), static_cast<float>(v.GetZ()));
}
#endif
glm::quat ToGlm(JPH::QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }
glm::mat4 ToGlm(JPH::Mat44Arg m) {
    glm::mat4 r(1.0f);
    for (int c = 0; c < 4; ++c) {
        const JPH::Vec4 col = m.GetColumn4(static_cast<JPH::uint>(c));
        r[c] = glm::vec4(col.GetX(), col.GetY(), col.GetZ(), col.GetW());
    }
    return r;
}

JPH::BodyID ToBodyID(BodyHandle h) { return JPH::BodyID(h); }

} // namespace

// ============================================================================ Impl
struct Vehicle {
    JPH::Ref<JPH::VehicleConstraint> constraint;
    JPH::BodyID body;
    std::vector<JPH::Ref<JPH::WheelSettingsWV>> wheels;
    VehicleTuning tuning;
    bool tractionControl = false, ackermannSteering = false, fourWheelDrive = true;
    float tractionScale = 1.0f;
    float trackWidth = 1.8f, wheelbase = 3.2f;
    float wheelRadius = 0.4f;
    float wheelWidth = 0.3f;
    float frictionScale[4] = {1.0f, 1.0f, 1.0f, 1.0f}; // written in the step, read on the main thread
    uint64_t contactUserData[4] = {};
};

struct CharacterSlot {
    JPH::Ref<JPH::CharacterVirtual> character;
    CharacterDesc desc;
    float height = 0.0f;
    bool wasGrounded = true;
    bool launched = false;   // velocity was set from outside with an upward part
    bool teleported = true;
};

struct ContactQueue final : JPH::ContactListener {
    std::mutex mutex;
    std::vector<ContactEvent> events;

    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings&) override {
        if (a.IsSensor() || b.IsSensor()) return;
        const auto point = manifold.GetWorldSpaceContactPointOn1(0);
        const float speed = (a.GetPointVelocity(point) - b.GetPointVelocity(point)).Dot(manifold.mWorldSpaceNormal);
        std::lock_guard guard(mutex);
        events.push_back({a.GetID().GetIndexAndSequenceNumber(), b.GetID().GetIndexAndSequenceNumber(),
                          a.GetUserData(), b.GetUserData(), std::max(speed, 0.0f)});
    }
};

struct Ragdoll {
    std::vector<BodyHandle> bodies;
    std::vector<JPH::Ref<JPH::TwoBodyConstraint>> joints;
};

struct PhysicsWorld::Impl {
    std::vector<Ragdoll> ragdolls;
    ContactQueue contacts;
    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
    std::unique_ptr<JPH::JobSystemThreadPool> jobSystem;
    BroadPhaseLayerMap broadPhaseLayers;
    ObjectVsBroadPhaseFilter objectVsBroadPhase;
    ObjectLayerPairFilter objectPairs;
    std::unique_ptr<JPH::PhysicsSystem> system;
    JPH::CharacterVsCharacterCollisionSimple characterPairs;
    std::vector<CharacterSlot> characters; // index == CharacterHandle (null character = free slot)
    std::vector<std::unique_ptr<Vehicle>> vehicles; // index == VehicleHandle (nullptr = free slot)
#ifdef JPH_DEBUG_RENDERER
    std::unique_ptr<PhysicsDebugRenderer> debugRenderer;
#endif
    std::vector<std::vector<StaticChange>> staticChanges = std::vector<std::vector<StaticChange>>(1);
    SurfaceFrictionFn surfaceFriction;
    std::mutex frictionMutex;
    PhysicsStats stats;
    bool initialized = false;

    JPH::BodyInterface& Bodies() { return system->GetBodyInterface(); }
    const JPH::BodyInterface& Bodies() const { return system->GetBodyInterface(); }

    CharacterSlot* GetCharacter(CharacterHandle h) { return h < characters.size() && characters[h].character ? &characters[h] : nullptr; }
    void NoteStaticChange(JPH::BodyID id) {
        JPH::BodyLockRead lock(system->GetBodyLockInterface(), id);
        if (!lock.Succeeded() || !lock.GetBody().IsStatic()) return;
        const JPH::AABox b = lock.GetBody().GetWorldSpaceBounds();
        for (auto& queue : staticChanges) {
            queue.push_back({ToGlm(b.mMin), ToGlm(b.mMax)});
            if (queue.size() > 8192) { // nobody listens: keep one box around everything
                StaticChange all = queue[0];
                for (const StaticChange& c : queue) { all.min = glm::min(all.min, c.min); all.max = glm::max(all.max, c.max); }
                queue.assign(1, all);
            }
        }
    }
    Vehicle* GetVehicle(VehicleHandle h) const {
        return h < vehicles.size() ? vehicles[h].get() : nullptr;
    }
};

PhysicsWorld::PhysicsWorld() : m(std::make_unique<Impl>()) {}
PhysicsWorld::~PhysicsWorld() { Shutdown(); }

bool PhysicsWorld::Init(uint32_t maxBodies, int workerThreads) {
    if (m->initialized) return true;
    AcquireJolt();

    const int hw = static_cast<int>(std::thread::hardware_concurrency());
    const int threads = workerThreads >= 0 ? workerThreads : std::max(1, hw - 1);
    m->tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(32 * 1024 * 1024);
    m->jobSystem = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads);

    m->system = std::make_unique<JPH::PhysicsSystem>();
    m->system->Init(maxBodies, 0, 65536, 20480, m->broadPhaseLayers, m->objectVsBroadPhase, m->objectPairs);
    m->system->SetContactListener(&m->contacts);
    m->system->SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));

#ifdef JPH_DEBUG_RENDERER
    m->debugRenderer = std::make_unique<PhysicsDebugRenderer>();
#endif

    m->stats.workerThreads = threads;
    m->initialized = true;
    Log::Info("Jolt Physics initialized: {} worker threads, max {} bodies", threads, maxBodies);
    return true;
}

void PhysicsWorld::Shutdown() {
    if (!m->initialized) return;
    for (RagdollHandle h = 0; h < m->ragdolls.size(); ++h) DestroyRagdoll(h);
    m->ragdolls.clear();
    for (VehicleHandle h = 0; h < m->vehicles.size(); ++h) DestroyVehicle(h);
    m->vehicles.clear();
    for (CharacterHandle h = 0; h < m->characters.size(); ++h) DestroyCharacter(h);
    m->characters.clear();

    // Remove any remaining bodies.
    JPH::BodyIDVector ids;
    m->system->GetBodies(ids);
    if (!ids.empty()) {
        std::vector<JPH::BodyID> added;
        for (const JPH::BodyID& id : ids)
            if (m->Bodies().IsAdded(id)) added.push_back(id);
        if (!added.empty()) m->Bodies().RemoveBodies(added.data(), static_cast<int>(added.size()));
        m->Bodies().DestroyBodies(ids.data(), static_cast<int>(ids.size()));
    }

#ifdef JPH_DEBUG_RENDERER
    m->debugRenderer.reset();
#endif
    m->system.reset();
    m->contacts.events.clear();
    m->jobSystem.reset();
    m->tempAllocator.reset();
    m->initialized = false;
    ReleaseJolt();
}

void PhysicsWorld::Step(float dt) {
    m->contacts.events.clear();
    const auto start = std::chrono::steady_clock::now();
    const JPH::EPhysicsUpdateError err = m->system->Update(dt, 1, m->tempAllocator.get(), m->jobSystem.get());
    if (err != JPH::EPhysicsUpdateError::None) Log::Warn("Jolt update reported error flags {}", static_cast<int>(err));
    m->stats.lastStepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++m->stats.steps;
    auto& events = m->contacts.events;
    std::sort(events.begin(), events.end(), [](const ContactEvent& a, const ContactEvent& b) {
        return std::tuple(a.a, a.b, -a.approachSpeed) < std::tuple(b.a, b.b, -b.approachSpeed);
    });
    events.erase(std::unique(events.begin(), events.end(), [](const ContactEvent& a, const ContactEvent& b) {
        return a.a == b.a && a.b == b.b;
    }), events.end());
}

const std::vector<ContactEvent>& PhysicsWorld::Contacts() const { return m->contacts.events; }

float PhysicsWorld::SphereClearance(const glm::vec3& origin, const glm::vec3& direction, float distance,
                                    float radius, BodyHandle ignore, BodyHandle ignoreAlso) const {
    if (distance <= 0.0f || radius <= 0.0f) return 0.0f;
    const JPH::SphereShape sphere(radius);
    const JPH::RShapeCast cast(&sphere, JPH::Vec3::sReplicate(1.0f),
                                JPH::RMat44::sTranslation(ToJoltR(origin)), ToJolt(direction * distance));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> result;
    JPH::IgnoreMultipleBodiesFilter ignored;
    if (ignore != InvalidBody) ignored.IgnoreBody(ToBodyID(ignore));
    if (ignoreAlso != InvalidBody) ignored.IgnoreBody(ToBodyID(ignoreAlso));
    m->system->GetNarrowPhaseQuery().CastShape(cast, JPH::ShapeCastSettings(), ToJoltR(origin), result, {}, {},
                                               ignored);
    return result.HadHit() ? distance * std::clamp(result.mHit.mFraction, 0.0f, 1.0f) : distance;
}

bool PhysicsWorld::MoveKinematic(BodyHandle body, const glm::vec3& position, const glm::quat& rotation, float dt) {
    if (dt <= 0.0f || !IsValid(body) || m->Bodies().GetMotionType(ToBodyID(body)) != JPH::EMotionType::Kinematic)
        return false;
    m->Bodies().MoveKinematic(ToBodyID(body), ToJoltR(position), ToJolt(rotation), dt);
    return true;
}

void PhysicsWorld::OptimizeBroadPhase() { m->system->OptimizeBroadPhase(); }

RagdollHandle PhysicsWorld::CreateRagdoll(const std::vector<RagdollPart>& parts, glm::vec3 velocity) {
    if (parts.empty() || parts.size() > 24 || glm::any(glm::isnan(velocity)) || glm::any(glm::isinf(velocity))) return InvalidRagdoll;
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if ((i == 0 ? p.parent != -1 : p.parent < 0 || p.parent >= static_cast<int>(i)) ||
            !std::isfinite(glm::length(p.position)) || !std::isfinite(glm::length(p.rotation)) ||
            !std::isfinite(glm::length(p.joint)) || glm::length(p.rotation) < 0.5f ||
            !std::isfinite(glm::length(p.halfExtents)) || glm::any(glm::lessThan(p.halfExtents, glm::vec3(0.02f))) ||
            !(p.mass > 0.0f) || !std::isfinite(p.mass) || !std::isfinite(p.swingDegrees) || !std::isfinite(p.twistDegrees))
            return InvalidRagdoll;
    }
    RagdollHandle id = 0;
    while (id < m->ragdolls.size() && !m->ragdolls[id].bodies.empty()) ++id;
    if (id == m->ragdolls.size()) m->ragdolls.emplace_back();
    auto& ragdoll = m->ragdolls[id];
    const float speed = glm::length(velocity);
    if (speed > 16.0f) velocity *= 16.0f / speed;
    const glm::vec3 impulseAxis = glm::cross(glm::vec3(0,1,0), velocity);
    const float horizontal = glm::length(impulseAxis);
    const glm::vec3 spin = horizontal > 0.15f
        ? impulseAxis * (std::clamp(2.1f + horizontal * 0.7f, 2.5f, 6.0f) / horizontal) : glm::vec3(0.0f);
    for (const auto& p : parts) {
        BodyDesc desc;
        desc.position = p.position;
        desc.rotation = glm::normalize(p.rotation);
        desc.halfExtents = p.halfExtents;
        desc.mass = p.mass;
        desc.motion = MotionType::Dynamic;
        desc.layer = ObjectLayer::Ragdoll;
        desc.friction = 0.9f;
        desc.restitution = 0.0f;
        const auto body = CreateBody(desc);
        if (body == InvalidBody) { DestroyRagdoll(id); return InvalidRagdoll; }
        ragdoll.bodies.push_back(body);
        // Give every limb the velocity of the same rigid rotation about the pelvis at release.
        // This tips a standing pose away from the hit without tearing against the joint anchors.
        m->Bodies().SetLinearAndAngularVelocity(ToBodyID(body), ToJolt(velocity + glm::cross(spin, p.position - parts.front().position)),
                                                ToJolt(spin));
        if (p.parent < 0) continue;
        JPH::SwingTwistConstraintSettings settings;
        settings.mPosition1 = settings.mPosition2 = ToJoltR(p.joint);
        settings.mTwistAxis1 = settings.mTwistAxis2 = ToJolt(desc.rotation * glm::vec3(0,1,0));
        settings.mPlaneAxis1 = settings.mPlaneAxis2 = ToJolt(desc.rotation * glm::vec3(1,0,0));
        settings.mNormalHalfConeAngle = settings.mPlaneHalfConeAngle = glm::radians(std::clamp(p.swingDegrees, 4.0f, 105.0f));
        settings.mTwistMaxAngle = glm::radians(std::clamp(p.twistDegrees, 3.0f, 60.0f));
        settings.mTwistMinAngle = -settings.mTwistMaxAngle;
        settings.mMaxFrictionTorque = 9.0f;
        const auto a = ToBodyID(ragdoll.bodies[static_cast<size_t>(p.parent)]);
        const auto b = ToBodyID(body);
        JPH::Ref<JPH::TwoBodyConstraint> constraint = m->Bodies().CreateConstraint(&settings, a, b);
        if (!constraint) { DestroyRagdoll(id); return InvalidRagdoll; }
        m->system->AddConstraint(constraint);
        ragdoll.joints.push_back(constraint);
    }
    return id;
}

void PhysicsWorld::DestroyRagdoll(RagdollHandle id) {
    if (id >= m->ragdolls.size()) return;
    auto& ragdoll = m->ragdolls[id];
    for (auto& joint : ragdoll.joints) m->system->RemoveConstraint(joint);
    ragdoll.joints.clear();
    for (auto body : ragdoll.bodies) DestroyBody(body);
    ragdoll.bodies.clear();
}

BodyHandle PhysicsWorld::RagdollBody(RagdollHandle id, size_t part) const {
    return id < m->ragdolls.size() && part < m->ragdolls[id].bodies.size() ? m->ragdolls[id].bodies[part] : InvalidBody;
}

// ============================================================================ Bodies
BodyHandle PhysicsWorld::CreateBody(const BodyDesc& desc) {
    JPH::RefConst<JPH::Shape> shape;
    switch (desc.shape) {
        case ShapeType::Box: {
            const glm::vec3 h = glm::max(desc.halfExtents, glm::vec3(0.01f));
            const float convex = std::min(JPH::cDefaultConvexRadius, 0.5f * std::min({h.x, h.y, h.z}));
            shape = new JPH::BoxShape(ToJolt(h), convex);
            break;
        }
        case ShapeType::Sphere:
            shape = new JPH::SphereShape(std::max(desc.halfExtents.x, 0.01f));
            break;
        case ShapeType::Cylinder: {
            const float radius = std::max(desc.halfExtents.x, 0.02f);
            const float halfHeight = std::max(desc.halfExtents.y, 0.02f);
            const float convex = std::min(JPH::cDefaultConvexRadius, 0.5f * std::min(radius, halfHeight));
            shape = new JPH::CylinderShape(halfHeight, radius, convex);
            break;
        }
        case ShapeType::Capsule:
            shape = new JPH::CapsuleShape(std::max(desc.halfExtents.y, 0.01f), std::max(desc.halfExtents.x, 0.01f));
            break;
        default: break; // ConvexHull / Mesh below
    }

    if (desc.shape == ShapeType::Mesh && desc.motion == MotionType::Static) {
        JPH::VertexList vertices;
        JPH::IndexedTriangleList triangles;
        for (const glm::vec3& p : desc.points) vertices.push_back(JPH::Float3(p.x, p.y, p.z));
        for (size_t i = 0; i + 2 < desc.triangles.size(); i += 3)
            if (std::max({desc.triangles[i], desc.triangles[i + 1], desc.triangles[i + 2]}) < desc.points.size())
                triangles.push_back(JPH::IndexedTriangle(desc.triangles[i], desc.triangles[i + 1], desc.triangles[i + 2], 0));
        JPH::MeshShapeSettings ms(std::move(vertices), std::move(triangles));
        ms.Sanitize();
        const auto result = ms.Create();
        if (result.IsValid()) shape = result.Get();
        else Log::Error("Mesh collision failed: {}", result.HasError() ? result.GetError().c_str() : "no triangles");
    } else if (desc.shape == ShapeType::ConvexHull || desc.shape == ShapeType::Mesh) {
        // Moving bodies use the convex hull of the model; degenerate (flat) models use their box.
        JPH::Array<JPH::Vec3> points;
        for (const glm::vec3& p : desc.points) points.push_back(ToJolt(p));
        auto result = JPH::ConvexHullShapeSettings(points).Create();
        if (!result.IsValid() && !desc.points.empty()) {
            glm::vec3 mn = desc.points[0], mx = desc.points[0];
            for (const glm::vec3& p : desc.points) { mn = glm::min(mn, p); mx = glm::max(mx, p); }
            mx = glm::max(mx, mn + 0.05f);
            points.clear();
            for (int i = 0; i < 8; ++i) points.push_back(JPH::Vec3(i & 1 ? mx.x : mn.x, i & 2 ? mx.y : mn.y, i & 4 ? mx.z : mn.z));
            result = JPH::ConvexHullShapeSettings(points).Create();
        }
        if (result.IsValid()) shape = result.Get();
        else Log::Error("Convex collision failed: {}", result.HasError() ? result.GetError().c_str() : "no points");
    }
    if (!shape) return InvalidBody;

    JPH::EMotionType motion = JPH::EMotionType::Static;
    if (desc.motion == MotionType::Dynamic) motion = JPH::EMotionType::Dynamic;
    else if (desc.motion == MotionType::Kinematic) motion = JPH::EMotionType::Kinematic;

    ObjectLayer layer = desc.layer;
    if (motion != JPH::EMotionType::Static && layer == ObjectLayer::StaticWorld) layer = ObjectLayer::DynamicProp;
    if (motion == JPH::EMotionType::Static) layer = ObjectLayer::StaticWorld;

    JPH::BodyCreationSettings settings(shape, ToJoltR(desc.position), ToJolt(desc.rotation), motion, ToLayer(layer));
    settings.mFriction = desc.friction;
    if (desc.motion == MotionType::Dynamic && desc.continuousCollision) settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    settings.mRestitution = desc.restitution;
    settings.mUserData = desc.userData;
    if (motion == JPH::EMotionType::Dynamic && desc.mass > 0.0f) {
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = desc.mass;
    }

    const JPH::BodyID id = m->Bodies().CreateAndAddBody(
        settings, motion == JPH::EMotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (id.IsInvalid()) {
        Log::Error("PhysicsWorld: out of bodies");
        return InvalidBody;
    }
    m->NoteStaticChange(id);
    return id.GetIndexAndSequenceNumber();
}

void PhysicsWorld::DestroyBody(BodyHandle body) {
    if (body == InvalidBody) return;
    const JPH::BodyID id = ToBodyID(body);
    JPH::BodyInterface& bi = m->Bodies();
    m->NoteStaticChange(id);
    if (bi.IsAdded(id)) bi.RemoveBody(id);
    bi.DestroyBody(id);
}

bool PhysicsWorld::IsValid(BodyHandle body) const {
    return body != InvalidBody && m->Bodies().IsAdded(ToBodyID(body));
}

void PhysicsWorld::GetBodyTransform(BodyHandle body, glm::vec3& position, glm::quat& rotation) const {
    if (body == InvalidBody) return;
    JPH::RVec3 p;
    JPH::Quat q;
    m->Bodies().GetPositionAndRotation(ToBodyID(body), p, q);
    position = ToGlm(p);
    rotation = ToGlm(q);
}

void PhysicsWorld::SetBodyTransform(BodyHandle body, const glm::vec3& position, const glm::quat& rotation, bool resetVelocity) {
    if (body == InvalidBody) return;
    const JPH::BodyID id = ToBodyID(body);
    JPH::BodyInterface& bi = m->Bodies();
    const bool isStatic = bi.GetMotionType(id) == JPH::EMotionType::Static;
    if (isStatic) m->NoteStaticChange(id);
    bi.SetPositionAndRotation(id, ToJoltR(position), ToJolt(rotation),
                              isStatic ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (isStatic) m->NoteStaticChange(id);
    if (resetVelocity && !isStatic) bi.SetLinearAndAngularVelocity(id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
}

glm::vec3 PhysicsWorld::GetLinearVelocity(BodyHandle body) const {
    return body == InvalidBody ? glm::vec3(0.0f) : ToGlm(m->Bodies().GetLinearVelocity(ToBodyID(body)));
}

glm::vec3 PhysicsWorld::GetAngularVelocity(BodyHandle body) const {
    return body == InvalidBody ? glm::vec3(0.0f) : ToGlm(m->Bodies().GetAngularVelocity(ToBodyID(body)));
}

void PhysicsWorld::SetLinearVelocity(BodyHandle body, const glm::vec3& velocity) {
    if (body != InvalidBody) m->Bodies().SetLinearVelocity(ToBodyID(body), ToJolt(velocity));
}

void PhysicsWorld::AddImpulse(BodyHandle body, const glm::vec3& impulse) {
    if (body != InvalidBody) m->Bodies().AddImpulse(ToBodyID(body), ToJolt(impulse));
}

bool PhysicsWorld::IsActive(BodyHandle body) const {
    return body != InvalidBody && m->Bodies().IsActive(ToBodyID(body));
}

float PhysicsWorld::GetMass(BodyHandle body) const {
    if (body == InvalidBody) return 0.0f;
    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), ToBodyID(body));
    if (!lock.Succeeded()) return 0.0f;
    const JPH::Body& b = lock.GetBody();
    if (!b.IsDynamic()) return 0.0f;
    const float inv = b.GetMotionProperties()->GetInverseMass();
    return inv > 0.0f ? 1.0f / inv : 0.0f;
}

// ============================================================================ Queries
bool PhysicsWorld::Raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, RaycastHit& outHit,
                           BodyHandle ignoreBody) const {
    const JPH::RRayCast ray{ToJoltR(origin), ToJolt(dir * maxDistance)};
    JPH::RayCastResult result;
    const JPH::IgnoreSingleBodyFilter bodyFilter(ToBodyID(ignoreBody));
    if (!m->system->GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, bodyFilter)) return false;

    const JPH::RVec3 point = ray.GetPointOnRay(result.mFraction);
    outHit.point = ToGlm(point);
    outHit.distance = result.mFraction * maxDistance;
    outHit.body = result.mBodyID.GetIndexAndSequenceNumber();

    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), result.mBodyID);
    if (lock.Succeeded()) {
        const JPH::Body& body = lock.GetBody();
        outHit.normal = ToGlm(body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point));
        outHit.userData = body.GetUserData();
    }
    return true;
}

// ============================================================================ Characters
#include "physics/CharacterPhysics.inl"

int PhysicsWorld::AddStaticChangeConsumer() {
    m->staticChanges.emplace_back();
    return static_cast<int>(m->staticChanges.size() - 1);
}

std::vector<StaticChange> PhysicsWorld::TakeStaticChanges(int consumer) {
    if (consumer < 0 || consumer >= static_cast<int>(m->staticChanges.size())) return {};
    return std::exchange(m->staticChanges[static_cast<size_t>(consumer)], {});
}

void PhysicsWorld::QueryBodiesInBox(const glm::vec3& min, const glm::vec3& max, std::vector<BodyHandle>& out, bool dynamicOnly) const {
    JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> hits;
    const JPH::AABox box(ToJolt(min), ToJolt(max));
    if (dynamicOnly) m->system->GetBroadPhaseQuery().CollideAABox(box, hits, JPH::SpecifiedBroadPhaseLayerFilter(BroadPhaseLayers::Moving));
    else m->system->GetBroadPhaseQuery().CollideAABox(box, hits);
    for (const JPH::BodyID& id : hits.mHits) out.push_back(id.GetIndexAndSequenceNumber());
}

glm::vec3 PhysicsWorld::GetBodyBoundsMin(BodyHandle h) const {
    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), ToBodyID(h));
    return lock.Succeeded() ? ToGlm(lock.GetBody().GetWorldSpaceBounds().mMin) : glm::vec3(0.0f);
}
glm::vec3 PhysicsWorld::GetBodyBoundsMax(BodyHandle h) const {
    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), ToBodyID(h));
    return lock.Succeeded() ? ToGlm(lock.GetBody().GetWorldSpaceBounds().mMax) : glm::vec3(0.0f);
}
uint64_t PhysicsWorld::GetBodyUserData(BodyHandle h) const {
    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), ToBodyID(h));
    return lock.Succeeded() ? lock.GetBody().GetUserData() : 0;
}

float PhysicsWorld::GetBodyVolume(BodyHandle h) const {
    JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), ToBodyID(h));
    return lock.Succeeded() ? lock.GetBody().GetShape()->GetVolume() : 0.0f;
}

bool PhysicsWorld::ApplyBuoyancy(BodyHandle h, const glm::vec3& surfacePoint, const glm::vec3& normal, float buoyancy,
                                 float linearDrag, float angularDrag, const glm::vec3& fluidVelocity, float dt) {
    return m->Bodies().ApplyBuoyancyImpulse(ToBodyID(h), ToJoltR(surfacePoint), ToJolt(glm::normalize(normal)), buoyancy, linearDrag,
                                            angularDrag, ToJolt(fluidVelocity), m->system->GetGravity(), dt);
}

void PhysicsWorld::SetSurfaceFriction(SurfaceFrictionFn fn) {
    std::lock_guard lock(m->frictionMutex);
    m->surfaceFriction = std::move(fn);
}

WheelState PhysicsWorld::GetWheelState(VehicleHandle handle, int wheel) const {
    WheelState out;
    const Vehicle* v = m->GetVehicle(handle);
    if (!v || wheel < 0 || wheel >= static_cast<int>(v->wheels.size())) return out;
    const auto* w = static_cast<const JPH::WheelWV*>(v->constraint->GetWheel(static_cast<JPH::uint>(wheel)));
    out.contact = w->HasContact();
    out.angularVelocity = w->GetAngularVelocity();
    out.longitudinalSlip = w->mLongitudinalSlip;
    out.lateralSlip = w->mLateralSlip;
    out.suspensionImpulse = w->GetSuspensionLambda();
    out.frictionScale = v->frictionScale[static_cast<size_t>(wheel)];
    if (out.contact) {
        out.point = ToGlm(w->GetContactPosition());
        out.contactUserData = v->contactUserData[static_cast<size_t>(wheel)];
    }
    return out;
}

void PhysicsWorld::CollectStatic(const glm::vec3& min, const glm::vec3& max, StaticGeometry& out) const {
    const JPH::AABox box(ToJolt(min), ToJolt(max));
    JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> hits;
    m->system->GetBroadPhaseQuery().CollideAABox(box, hits, JPH::SpecifiedBroadPhaseLayerFilter(BroadPhaseLayers::NonMoving));
    for (const JPH::BodyID& id : hits.mHits) {
        JPH::TransformedShape shape;
        {
            JPH::BodyLockRead lock(m->system->GetBodyLockInterface(), id);
            if (!lock.Succeeded() || !lock.GetBody().IsStatic() || lock.GetBody().IsSensor()) continue;
            shape = lock.GetBody().GetTransformedShape();
        }
        JPH::TransformedShape::GetTrianglesContext context;
        shape.GetTrianglesStart(context, box, JPH::RVec3::sZero());
        JPH::Float3 vertices[3 * 256];
        for (int n; (n = shape.GetTrianglesNext(context, 256, vertices)) > 0;)
            for (int i = 0; i < n * 3; ++i) out.triangles.emplace_back(vertices[i].x, vertices[i].y, vertices[i].z);
        if (shape.mShape->GetSubType() != JPH::EShapeSubType::Box) continue;
        const glm::quat q = ToGlm(shape.mShapeRotation);
        if ((q * glm::vec3(0, 1, 0)).y < 0.999f) continue;
        const glm::vec3 h = ToGlm(static_cast<const JPH::BoxShape*>(shape.mShape.GetPtr())->GetHalfExtent());
        out.boxes.push_back({ToGlm(shape.mShapePositionCOM), q * glm::vec3(h.x, 0, 0), q * glm::vec3(0, 0, h.z), h.y});
    }
}

// ============================================================================ Vehicles
VehicleDesc MakeVehicleProfile(VehicleProfile profile) {
    VehicleDesc desc;
    desc.tractionControl = desc.ackermannSteering = true;
    desc.torqueCurve = {{0.0f,0.45f},{0.35f,0.85f},{0.64f,1.0f},{1.0f,0.72f}};
    if (profile == VehicleProfile::Sport) {
        desc.halfExtents = {0.94f, 0.25f, 2.1f};
        desc.fourWheelDrive = false;
        desc.tuning.mass = 1280.0f;
        desc.tuning.engineMaxTorque = 680.0f;
        desc.tuning.suspensionStiffness = 43000.0f;
        desc.tuning.suspensionMinLength = 0.13f;
        desc.tuning.suspensionMaxLength = 0.36f;
        desc.tuning.tireFriction = 1.15f;
        desc.forwardGearRatios = {3.10f, 2.18f, 1.58f, 1.21f, 1.0f, 0.82f};
        desc.finalDrive = 3.85f;
    } else if (profile == VehicleProfile::Heavy) {
        desc.halfExtents = {1.06f, 0.48f, 2.55f};
        desc.wheelRadius = 0.48f;
        desc.tuning.mass = 2600.0f;
        desc.tuning.engineMaxTorque = 830.0f;
        desc.tuning.suspensionStiffness = 48000.0f;
        desc.tuning.suspensionDamping = 5400.0f;
        desc.tuning.suspensionMaxLength = 0.65f;
        desc.tuning.maxBrakeTorque = 3900.0f;
        desc.forwardGearRatios = {3.85f, 2.22f, 1.48f, 1.0f, 0.78f};
        desc.finalDrive = 4.12f;
        desc.torqueCurve = {{0.0f,0.55f},{0.32f,1.0f},{0.62f,0.91f},{1.0f,0.58f}};
    }
    return desc;
}

VehicleHandle PhysicsWorld::CreateRaycastVehicle(const VehicleDesc& desc, uint64_t userData, BodyHandle& outBody) {
    outBody = InvalidBody;
    const VehicleTuning& t = desc.tuning;
    const glm::vec3 he = desc.halfExtents;
    JPH::BodyInterface& bi = m->Bodies();

    // Chassis: a box with the centre of mass lowered for stability.
    JPH::ShapeSettings::ShapeResult shapeResult =
        JPH::OffsetCenterOfMassShapeSettings(JPH::Vec3(0.0f, -he.y, 0.0f), new JPH::BoxShape(ToJolt(he))).Create();
    if (shapeResult.HasError()) {
        Log::Error("Vehicle chassis shape error: {}", shapeResult.GetError().c_str());
        return InvalidVehicle;
    }
    JPH::BodyCreationSettings bodySettings(shapeResult.Get(), ToJoltR(desc.position), ToJolt(desc.rotation),
                                           JPH::EMotionType::Dynamic, ToLayer(ObjectLayer::Vehicle));
    bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    bodySettings.mMassPropertiesOverride.mMass = t.mass;
    bodySettings.mUserData = userData;
    bodySettings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    JPH::Body* body = bi.CreateBody(bodySettings);
    if (!body) {
        Log::Error("PhysicsWorld: could not create vehicle body");
        return InvalidVehicle;
    }
    bi.AddBody(body->GetID(), JPH::EActivation::Activate);

    auto vehicle = std::make_unique<Vehicle>();
    vehicle->body = body->GetID();
    vehicle->tuning = t;
    vehicle->wheelRadius = desc.wheelRadius;
    vehicle->wheelWidth = desc.wheelWidth;
    vehicle->tractionControl = desc.tractionControl;
    vehicle->ackermannSteering = desc.ackermannSteering;
    vehicle->fourWheelDrive = desc.fourWheelDrive;

    // Wheels: 0 = front-left, 1 = front-right, 2 = rear-left, 3 = rear-right.
    // Vehicle space: +Z forward, +Y up, +X left.
    const float wheelY = -0.35f * he.y;
    const float axleZ = he.z - 1.6f * desc.wheelRadius;
    vehicle->wheelbase = std::max(0.1f, axleZ * 2.0f);
    vehicle->trackWidth = he.x * 2.0f;
    const glm::vec3 wheelPositions[4] = {{he.x, wheelY, axleZ}, {-he.x, wheelY, axleZ}, {he.x, wheelY, -axleZ}, {-he.x, wheelY, -axleZ}};

    JPH::VehicleConstraintSettings settings;
    settings.mMaxPitchRollAngle = JPH::DegreesToRadians(60.0f);
    for (int i = 0; i < 4; ++i) {
        JPH::Ref<JPH::WheelSettingsWV> w = new JPH::WheelSettingsWV;
        w->mPosition = ToJolt(wheelPositions[i]);
        w->mRadius = desc.wheelRadius;
        w->mWidth = desc.wheelWidth;
        w->mSuspensionMinLength = t.suspensionMinLength;
        w->mSuspensionMaxLength = t.suspensionMaxLength;

        // Tire friction curves (Jolt defaults scaled by the grip factor).
        w->mLongitudinalFriction.Clear();
        w->mLongitudinalFriction.AddPoint(0.0f, 0.0f);
        w->mLongitudinalFriction.AddPoint(0.06f, 1.2f * t.tireFriction);
        w->mLongitudinalFriction.AddPoint(0.2f, 1.0f * t.tireFriction);
        w->mLateralFriction.Clear();
        w->mLateralFriction.AddPoint(0.0f, 0.0f);
        w->mLateralFriction.AddPoint(3.0f, 1.2f * t.tireFriction);
        w->mLateralFriction.AddPoint(20.0f, 1.0f * t.tireFriction);

        vehicle->wheels.push_back(w);
        settings.mWheels.push_back(JPH::Ref<JPH::WheelSettings>(w.GetPtr()));
    }

    // Anti-roll bars front + rear keep the car from tipping in fast corners.
    settings.mAntiRollBars.resize(2);
    settings.mAntiRollBars[0].mLeftWheel = 0;
    settings.mAntiRollBars[0].mRightWheel = 1;
    settings.mAntiRollBars[1].mLeftWheel = 2;
    settings.mAntiRollBars[1].mRightWheel = 3;

    auto* controller = new JPH::WheeledVehicleControllerSettings;
    controller->mEngine.mMaxTorque = t.engineMaxTorque;
    controller->mEngine.mMaxRPM = t.engineMaxRPM;
    controller->mEngine.mMinRPM = t.engineMinRPM;
    const bool validCurve = desc.torqueCurve.size() >= 2 &&
        std::all_of(desc.torqueCurve.begin(), desc.torqueCurve.end(), [](glm::vec2 p) {
            return p.x >= 0.0f && p.x <= 1.0f && p.y >= 0.0f && std::isfinite(p.y);
        }) && std::adjacent_find(desc.torqueCurve.begin(), desc.torqueCurve.end(), [](glm::vec2 a, glm::vec2 b) {
            return a.x >= b.x;
        }) == desc.torqueCurve.end();
    if (validCurve) {
        controller->mEngine.mNormalizedTorque.Clear();
        for (glm::vec2 point : desc.torqueCurve) controller->mEngine.mNormalizedTorque.AddPoint(point.x, point.y);
    }
    if (!desc.forwardGearRatios.empty() && std::all_of(desc.forwardGearRatios.begin(), desc.forwardGearRatios.end(),
            [](float ratio) { return ratio > 0.0f && std::isfinite(ratio); })) {
        controller->mTransmission.mGearRatios.assign(desc.forwardGearRatios.begin(), desc.forwardGearRatios.end());
    }
    if (desc.fourWheelDrive) {
        controller->mDifferentials.resize(2);
        controller->mDifferentials[0].mLeftWheel = 0;
        controller->mDifferentials[0].mRightWheel = 1;
        controller->mDifferentials[0].mEngineTorqueRatio = 0.4f;
        controller->mDifferentials[1].mLeftWheel = 2;
        controller->mDifferentials[1].mRightWheel = 3;
        controller->mDifferentials[1].mEngineTorqueRatio = 0.6f;
    } else {
        controller->mDifferentials.resize(1);
        controller->mDifferentials[0].mLeftWheel = 2;
        controller->mDifferentials[0].mRightWheel = 3;
    }
    if (desc.finalDrive > 0.0f && std::isfinite(desc.finalDrive))
        for (auto& diff : controller->mDifferentials) diff.mDifferentialRatio = desc.finalDrive;
    settings.mController = controller;

    vehicle->constraint = new JPH::VehicleConstraint(*body, settings);
    vehicle->constraint->SetVehicleCollisionTester(new JPH::VehicleCollisionTesterRay(ToLayer(ObjectLayer::Vehicle)));
    {
        // Tire grip follows the surface under each wheel (wet asphalt, snow). Same model as Jolt's
        // default (friction * suspension load), scaled by the surface factor.
        Vehicle* raw = vehicle.get();
        Impl* impl = m.get();
        auto* wheeled = static_cast<JPH::WheeledVehicleController*>(vehicle->constraint->GetController());
        wheeled->SetTireMaxImpulseCallback([raw, impl](JPH::uint wheel, float& outLong, float& outLat, float suspensionImpulse,
                                                       float longFriction, float latFriction, float, float, float) {
            float scale = 1.0f;
            uint64_t userData = 0;
            const JPH::Wheel* w = raw->constraint->GetWheel(wheel);
            if (w->HasContact()) {
                const JPH::BodyLockInterfaceNoLock& locks = impl->system->GetBodyLockInterfaceNoLock();
                JPH::BodyLockRead lock(locks, w->GetContactBodyID());
                if (lock.Succeeded()) userData = lock.GetBody().GetUserData();
                SurfaceFrictionFn fn;
                {
                    std::lock_guard guard(impl->frictionMutex);
                    fn = impl->surfaceFriction;
                }
                if (fn) scale = std::clamp(fn(userData, ToGlm(w->GetContactPosition())), 0.02f, 2.0f);
            }
            if (wheel < 4) { raw->frictionScale[wheel] = scale; raw->contactUserData[wheel] = userData; }
            outLong = longFriction * suspensionImpulse * scale;
            outLat = latFriction * suspensionImpulse * scale;
        });
    }
    m->system->AddConstraint(vehicle->constraint);
    m->system->AddStepListener(vehicle->constraint);

    // Find a free slot.
    VehicleHandle handle = InvalidVehicle;
    for (VehicleHandle i = 0; i < m->vehicles.size(); ++i)
        if (!m->vehicles[i]) { handle = i; break; }
    if (handle == InvalidVehicle) {
        handle = static_cast<VehicleHandle>(m->vehicles.size());
        m->vehicles.emplace_back();
    }
    m->vehicles[handle] = std::move(vehicle);

    ApplyVehicleTuning(handle, t); // spring mode, steering, brakes
    outBody = body->GetID().GetIndexAndSequenceNumber();
    Log::Info("Raycast vehicle #{} created ({} kg, {} Nm, {})", handle, t.mass, t.engineMaxTorque,
              desc.fourWheelDrive ? "AWD" : "RWD");
    return handle;
}

void PhysicsWorld::DestroyVehicle(VehicleHandle handle) {
    Vehicle* v = m->GetVehicle(handle);
    if (!v) return;
    m->system->RemoveStepListener(v->constraint);
    m->system->RemoveConstraint(v->constraint);
    m->vehicles[handle].reset(); // chassis body is owned by the entity's RigidBodyComponent
}

void PhysicsWorld::SetVehicleInput(VehicleHandle handle, float forward, float right, float brake, float handBrake) {
    Vehicle* v = m->GetVehicle(handle);
    if (!v) return;
    auto* controller = static_cast<JPH::WheeledVehicleController*>(v->constraint->GetController());
    const auto safe = [](float value, float minimum) { return std::isfinite(value) ? std::clamp(value, minimum, 1.0f) : 0.0f; };
    forward = safe(forward, -1.0f);
    right = safe(right, -1.0f);
    brake = safe(brake, 0.0f);
    handBrake = safe(handBrake, 0.0f);
    if (v->tractionControl) {
        float slip = 0.0f;
        for (int wheel = v->fourWheelDrive ? 0 : 2; wheel < 4; ++wheel) {
            const auto state = GetWheelState(handle, wheel);
            if (state.contact) slip = std::max(slip, std::abs(state.longitudinalSlip));
        }
        const float scale = std::abs(forward) > 0.15f ? std::clamp(1.16f - slip, 0.42f, 1.0f) : 1.0f;
        v->tractionScale += (scale - v->tractionScale) * (scale < v->tractionScale ? 0.45f : 0.12f);
        forward *= v->tractionScale;
    }
    if (v->ackermannSteering)
        for (int i = 0; i < 2; ++i) v->wheels[i]->mMaxSteerAngle = glm::radians(v->tuning.maxSteerAngleDeg);
    if (v->ackermannSteering && std::abs(right) > 0.02f) {
        const float angle = glm::radians(std::clamp(v->tuning.maxSteerAngleDeg, 0.0f, 55.0f)) * std::abs(right);
        if (angle > 0.001f) {
            const float radius = v->wheelbase / std::tan(angle);
            for (int i = 0; i < 2; ++i) {
                const bool inner = (right < 0.0f) == (i == 0);
                const float offset = (inner ? -0.5f : 0.5f) * v->trackWidth;
                const float wheelAngle = std::atan2(v->wheelbase, std::max(radius + offset, 0.25f));
                v->wheels[i]->mMaxSteerAngle = wheelAngle / std::abs(right);
            }
        }
    }
    controller->SetDriverInput(forward, right, brake, handBrake);
    if (forward != 0.0f || right != 0.0f || brake != 0.0f || handBrake != 0.0f) m->Bodies().ActivateBody(v->body);
}

void PhysicsWorld::ApplyVehicleTuning(VehicleHandle handle, const VehicleTuning& t) {
    Vehicle* v = m->GetVehicle(handle);
    if (!v) return;
    // WheelSettings are shared (ref-counted) with the live wheels, so edits apply next step.
    for (size_t i = 0; i < v->wheels.size(); ++i) {
        JPH::WheelSettingsWV& w = *v->wheels[i];
        w.mSuspensionSpring.mMode = JPH::ESpringMode::StiffnessAndDamping;
        w.mSuspensionSpring.mStiffness = std::max(t.suspensionStiffness, 1.0f);
        w.mSuspensionSpring.mDamping = std::max(t.suspensionDamping, 0.0f);
        w.mMaxBrakeTorque = t.maxBrakeTorque;
        const bool front = i < 2;
        w.mMaxSteerAngle = front ? JPH::DegreesToRadians(t.maxSteerAngleDeg) : 0.0f;
        w.mMaxHandBrakeTorque = front ? 0.0f : t.maxHandBrakeTorque;
    }
    auto* controller = static_cast<JPH::WheeledVehicleController*>(v->constraint->GetController());
    controller->GetEngine().mMaxTorque = t.engineMaxTorque;
    controller->GetEngine().mMaxRPM = std::max(t.engineMaxRPM, t.engineMinRPM + 500.0f);
    controller->GetEngine().mMinRPM = t.engineMinRPM;

    // Keep the creation-only values from the original vehicle.
    const VehicleTuning old = v->tuning;
    v->tuning = t;
    v->tuning.suspensionMinLength = old.suspensionMinLength;
    v->tuning.suspensionMaxLength = old.suspensionMaxLength;
    v->tuning.tireFriction = old.tireFriction;
    v->tuning.mass = old.mass;
    m->Bodies().ActivateBody(v->body);
}

VehicleTuning PhysicsWorld::GetVehicleTuning(VehicleHandle handle) const {
    const Vehicle* v = m->GetVehicle(handle);
    return v ? v->tuning : VehicleTuning{};
}

VehicleTelemetry PhysicsWorld::GetVehicleTelemetry(VehicleHandle handle) const {
    VehicleTelemetry out;
    const Vehicle* v = m->GetVehicle(handle);
    if (!v) return out;
    const auto* controller = static_cast<const JPH::WheeledVehicleController*>(
        static_cast<const JPH::VehicleConstraint*>(v->constraint.GetPtr())->GetController());
    out.engineRPM = controller->GetEngine().GetCurrentRPM();
    out.gear = controller->GetTransmission().GetCurrentGear();

    const JPH::Vec3 velocity = m->Bodies().GetLinearVelocity(v->body);
    const JPH::Quat rotation = m->Bodies().GetRotation(v->body);
    out.speedKmh = velocity.Length() * 3.6f;
    out.forwardSpeed = (rotation.Conjugated() * velocity).GetZ();
    for (const JPH::Wheel* w : v->constraint->GetWheels())
        if (w->HasContact()) ++out.wheelsInContact;
    return out;
}

BodyHandle PhysicsWorld::GetVehicleBody(VehicleHandle handle) const {
    const Vehicle* v = m->GetVehicle(handle);
    return v ? v->body.GetIndexAndSequenceNumber() : InvalidBody;
}

int PhysicsWorld::GetWheelCount(VehicleHandle handle) const {
    const Vehicle* v = m->GetVehicle(handle);
    return v ? static_cast<int>(v->wheels.size()) : 0;
}

glm::mat4 PhysicsWorld::GetWheelLocalTransform(VehicleHandle handle, int wheel) const {
    const Vehicle* v = m->GetVehicle(handle);
    if (!v || wheel < 0 || wheel >= static_cast<int>(v->wheels.size())) return glm::mat4(1.0f);
    // Model space of our wheel mesh: axle along +Y, "up" along +X (cylinder primitive).
    return ToGlm(v->constraint->GetWheelLocalTransform(static_cast<JPH::uint>(wheel), JPH::Vec3::sAxisY(), JPH::Vec3::sAxisX()));
}

float PhysicsWorld::GetWheelRadius(VehicleHandle handle) const {
    const Vehicle* v = m->GetVehicle(handle);
    return v ? v->wheelRadius : 0.0f;
}

float PhysicsWorld::GetWheelWidth(VehicleHandle handle) const {
    const Vehicle* v = m->GetVehicle(handle);
    return v ? v->wheelWidth : 0.0f;
}

// ============================================================================ Misc
void PhysicsWorld::SetGravity(const glm::vec3& gravity) { m->system->SetGravity(ToJolt(gravity)); }
glm::vec3 PhysicsWorld::GetGravity() const { return ToGlm(m->system->GetGravity()); }

void PhysicsWorld::DebugDraw(Renderer& renderer, const glm::vec3& cameraPosition, const DebugDrawSettings& s) {
#ifdef JPH_DEBUG_RENDERER
    PhysicsDebugRenderer& dbg = *m->debugRenderer;
    dbg.SetTarget(&renderer);
    dbg.SetCameraPos(ToJoltR(cameraPosition));
    JPH::BodyManager::DrawSettings ds;
    ds.mDrawShape = s.shapes;
    ds.mDrawShapeWireframe = true;
    ds.mDrawBoundingBox = s.boundingBoxes;
    ds.mDrawVelocity = s.velocities;
    ds.mDrawShapeColor = JPH::BodyManager::EShapeColor::MotionTypeColor;
    m->system->DrawBodies(ds, &dbg);
    if (s.constraints) m->system->DrawConstraints(&dbg);
    dbg.SetTarget(nullptr);
#else
    (void)renderer;
    (void)cameraPosition;
    (void)s;
#endif
}

PhysicsStats PhysicsWorld::GetStats() const {
    PhysicsStats s = m->stats;
    if (m->system) {
        s.numBodies = m->system->GetNumBodies();
        s.numActiveBodies = m->system->GetNumActiveBodies(JPH::EBodyType::RigidBody);
    }
    s.numVehicles = 0;
    for (const auto& v : m->vehicles)
        if (v) ++s.numVehicles;
    return s;
}

} // namespace mage
