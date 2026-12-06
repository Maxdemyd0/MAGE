// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/ECS.h"
#include "physics/PhysicsWorld.h"

namespace mage {

class Engine;

struct PlayerMovementTuning {
    float walk = 1.5f, run = 3.6f, sprint = 5.8f, crouch = 1.25f;
    float jumpBuffer = 0.14f;
};

// The client owns one instance per locally controlled character. AI should stop issuing input
// while VehicleComponent::driver identifies a valid entity.
class MAGE_API GameplayDriver {
public:
    Entity player = NullEntity;
    Entity vehicle = NullEntity;
    DriverPhase phase = DriverPhase::OnFoot;
    PlayerMovementTuning tuning;
    bool strafe = false;

    bool RequestVehicle(Engine& engine, Entity candidate);
    bool RequestExit(Engine& engine);
    void Cancel(Engine& engine);
    void UpdateInput(Engine& engine);
    void FixedUpdate(Engine& engine, float dt);

private:
    void Step(Engine& engine, float dt);
    Entity closingVehicle = NullEntity;
    bool savedAutoAnimate = true;
    glm::vec3 lastVehiclePosition{0.0f};
    float timer = 0.0f;
    float jumpTime = 0.0f;
    int side = 1;
    bool use = false;
    bool grab = false;
    bool crouch = false;
    BodyHandle held = InvalidBody;
};

} // namespace mage
