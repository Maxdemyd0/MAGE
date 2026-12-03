// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - geometric acoustics against the collision world (used by the engine's audio occlusion query
// and "auto" acoustic zones; separate so it can be tested with real geometry).
//
//   occlusion: march from listener to source; every wall passes its material's transmission and
//   dulls the sound (absorption -> low-pass). If blocked, three detours (over, left, right) model
//   diffraction around the obstacle: each open detour lets part of the sound through.
//   zone measure: six rays from a zone's centre -> room size, wall absorption -> reverb parameters.

#include <cstdint>
#include <functional>

#include <glm/glm.hpp>

#include "audio/AudioEngine.h"
#include "environment/Environment.h"

namespace mage {

class PhysicsWorld;

struct AcousticContext {
    const PhysicsWorld* physics = nullptr;
    const EnvironmentSystem* environment = nullptr;
    std::function<SurfaceId(uint64_t userData)> surfaceOf;        // body owner -> material
    std::function<bool(uint64_t userData)> transparent;           // moving things (characters, cars) do not occlude
};

MAGE_API OcclusionResult TraceOcclusion(const AcousticContext& ctx, const glm::vec3& listener, const glm::vec3& source);
MAGE_API ReverbParams MeasureZone(const AcousticContext& ctx, const glm::vec3& center, const glm::vec3& halfExtents);

} // namespace mage
