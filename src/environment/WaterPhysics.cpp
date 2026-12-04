// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "environment/WaterPhysics.h"
#include "environment/Environment.h"
#include "physics/PhysicsWorld.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace mage {

int WaterPhysics::Step(PhysicsWorld& physics, const EnvironmentSystem& env, float dt) {
    const auto& bodies = env.Config().water;
    int inWater = 0;
    std::unordered_set<uint64_t> seen;
    for (size_t b = 0; b < bodies.size(); ++b) {
        const WaterBodyDesc& w = bodies[b];
        const float level = env.WaterLevel(static_cast<int>(b));
        m_scratch.clear();
        physics.QueryBodiesInBox(glm::vec3(w.min.x, w.bottomHeight - 5.0f, w.min.y), glm::vec3(w.max.x, level + 3.0f, w.max.y), m_scratch, true);
        for (uint32_t h : m_scratch) {
            glm::vec3 p;
            glm::quat q;
            physics.GetBodyTransform(h, p, q);
            glm::vec3 normal;
            const float surface = level + GerstnerHeight(env.Waves(static_cast<int>(b)), {p.x, p.z}, env.WaveTime(), &normal);
            const glm::vec3 lo = physics.GetBodyBoundsMin(h);
            if (lo.y > surface) continue;
            const glm::vec3 flow(w.flow.x, 0.0f, w.flow.y);
            // Jolt's factor is relative to the body's own density: 1000 kg/m^3 water / body density.
            const float mass = physics.GetMass(h), volume = physics.GetBodyVolume(h);
            const float factor = mass > 0.0f && volume > 0.0f ? 1000.0f * w.buoyancy * volume / mass : w.buoyancy;
            if (physics.ApplyBuoyancy(h, glm::vec3(p.x, surface, p.z), normal, factor, w.linearDrag, w.angularDrag, flow, dt)) ++inWater;
            const uint64_t id = physics.GetBodyUserData(h);
            seen.insert(id);
            Contact& c = m_contacts[id];
            const float vy = physics.GetLinearVelocity(h).y;
            if (!c.inside) m_events.push_back({id, glm::vec3(p.x, surface, p.z), std::abs(vy), true, static_cast<int>(b)});
            c.inside = true;
            c.lastY = p.y;
        }
    }
    // Rigid bodies that left (characters are handled by TrackPoint and keep their own state).
    for (auto it = m_contacts.begin(); it != m_contacts.end();) {
        if (it->second.inside && !seen.count(it->first) && !(it->first & (1ull << 61))) {
            m_events.push_back({it->first, glm::vec3(0.0f), 0.0f, false, -1});
            it = m_contacts.erase(it);
        } else ++it;
    }
    return inWater;
}

void WaterPhysics::TrackPoint(uint64_t id, const glm::vec3& position, float verticalSpeed, const EnvironmentSystem& env) {
    id |= 1ull << 61; // separate from rigid bodies
    const WaterSample s = env.SampleWater(position);
    const bool inside = s.inside && s.depth > 0.05f;
    Contact& c = m_contacts[id];
    if (inside != c.inside)
        m_events.push_back({id & ~(1ull << 61), glm::vec3(position.x, s.inside ? s.surfaceHeight : position.y, position.z), std::abs(verticalSpeed), inside, s.body});
    c.inside = inside;
    c.lastY = position.y;
}

void WaterPhysics::Forget(uint64_t id) {
    m_contacts.erase(id);
    m_contacts.erase(id | (1ull << 61));
}

std::vector<WaterEvent> WaterPhysics::TakeEvents() { return std::exchange(m_events, {}); }

bool WaterPhysics::InWater(uint64_t userData) const {
    auto it = m_contacts.find(userData);
    if (it != m_contacts.end() && it->second.inside) return true;
    it = m_contacts.find(userData | (1ull << 61));
    return it != m_contacts.end() && it->second.inside;
}

} // namespace mage
