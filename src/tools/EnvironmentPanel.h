// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - environment authoring window (ImGui), shared by the editor and the runtime (F11).
// Everything is live: clock, weather, atmosphere, quality, water bodies, vegetation areas, placed
// sounds, acoustic zones, fog / weather volumes, particle emitters, surface materials, debug views,
// statistics, and JSON save / load of the configuration (no native recompilation needed).

#include <glm/glm.hpp>

namespace mage {

class Engine;

// 'placeAt': where new objects are created (the camera target in the editor).
MAGE_API void DrawEnvironmentPanel(Engine& engine, bool* open, const glm::vec3& placeAt);

} // namespace mage
