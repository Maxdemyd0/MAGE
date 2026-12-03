// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - water bodies in the physics world: buoyancy and drag for moving bodies (Jolt's buoyancy
// impulse against the local wave plane, with the river flow as fluid velocity), plus entry / exit
// events for splashes and sounds. Characters are reported through TrackPoint.

#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

namespace mage {

class PhysicsWorld;
class EnvironmentSystem;

struct WaterEvent {
    uint64_t userData = 0;          // owner of the body (or the id given to TrackPoint)
    glm::vec3 position{0.0f};       // on the surface
    float speed = 0.0f;             // vertical speed at the moment of crossing (m/s)
    bool entered = true;            // false = left the water
    int body = -1;                  // water body index
};

class MAGE_API WaterPhysics {
public:
    // Applies buoyancy to every moving body inside a water body. Call once per fixed step, before
    // PhysicsWorld::Step. Returns the number of bodies in water.
    int Step(PhysicsWorld& physics, const EnvironmentSystem& environment, float dt);
    // Characters and other non-rigid things: report their position, get entry / exit events too.
    void TrackPoint(uint64_t id, const glm::vec3& position, float verticalSpeed, const EnvironmentSystem& environment);
    void Forget(uint64_t id);
    std::vector<WaterEvent> TakeEvents();
    bool InWater(uint64_t userData) const;

private:
    struct Contact { bool inside = false; float lastY = 0.0f; };
    std::unordered_map<uint64_t, Contact> m_contacts;
    std::vector<WaterEvent> m_events;
    std::vector<uint32_t> m_scratch;
};

} // namespace mage
