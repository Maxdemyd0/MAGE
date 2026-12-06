// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/ECS.h"
#include <functional>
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
    bool ownsCamera = true;
    bool localInput = true;

    static constexpr size_t AnyPassengerSeat = static_cast<size_t>(-2);
    static constexpr size_t DefaultDriverSeat = static_cast<size_t>(-1);
    bool RequestVehicle(Engine& engine, Entity candidate, size_t requested = DefaultDriverSeat);
    bool BoardAtSpawn(Engine& engine, Entity candidate, size_t requested = DefaultDriverSeat);
    bool InVehicle() const { return phase == DriverPhase::Driving || phase == DriverPhase::Passenger || phase == DriverPhase::Exiting; }
    size_t SeatIndex() const { return seatIndex; }
    // Called after local physics vehicles are tried. City can acquire a stopped traffic vehicle here.
    std::function<bool(Engine&, size_t)> acquireTraffic;
    bool RequestExit(Engine& engine);
    void Cancel(Engine& engine);
    void UpdateInput(Engine& engine);
    void FixedUpdate(Engine& engine, float dt);

private:
    void Step(Engine& engine, float dt);
    Entity closingVehicle = NullEntity;
    size_t seatIndex = DefaultDriverSeat, closingSeat = DefaultDriverSeat;
    bool passengerRequested = false;
    glm::vec3 exitPoint{0.0f};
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
