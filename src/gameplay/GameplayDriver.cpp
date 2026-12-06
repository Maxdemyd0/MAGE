// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "gameplay/GameplayDriver.h"
#include "core/Engine.h"
#include "core/Input.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>

namespace mage {
namespace {

constexpr float kEnterRange = 4.0f;
constexpr float kParkSpeed = 0.6f;

glm::vec3 Flat(glm::vec3 v) { v.y = 0.0f; return v; }

glm::vec3 Limited(glm::vec3 v, float maximum) {
    const float length = glm::length(v);
    return length > maximum ? v * (maximum / length) : v;
}

struct Seat {
    VehicleComponent* vehicle;
    RigidBodyComponent* body;
    explicit operator bool() const { return vehicle && body; }
};

Seat FindSeat(Engine& engine, Entity entity) {
    auto& registry = engine.GetRegistry();
    return {registry.TryGet<VehicleComponent>(entity), registry.TryGet<RigidBodyComponent>(entity)};
}

bool DoorPoint(PhysicsWorld& physics, const Seat& seat, int side, float radius, float height,
               BodyHandle actor, glm::vec3& feet) {
    glm::vec3 position(0.0f);
    glm::quat rotation(1,0,0,0);
    physics.GetBodyTransform(seat.body->body, position, rotation);
    if (glm::dot(rotation * glm::vec3(0, 1, 0), glm::vec3(0, 1, 0)) < 0.75f) return false;
    const glm::vec3 localZ = rotation * glm::vec3(0, 0, seat.vehicle->bodyHalfExtents.z * 0.20f);
    const glm::vec3 offset = Flat(rotation * glm::vec3(side * (seat.vehicle->bodyHalfExtents.x + radius + 0.38f), 0, 0));
    const glm::vec3 from = position + localZ + glm::vec3(0, 0.35f, 0);
    const float distance = glm::length(offset);
    if (physics.SphereClearance(from, offset / distance, distance, 0.18f, seat.body->body, actor) < distance - 0.01f)
        return false;
    RaycastHit hit;
    if (!physics.Raycast(from + offset + glm::vec3(0, 0.35f, 0), {0, -1, 0}, 2.5f, hit, actor) ||
        hit.normal.y < 0.7f || hit.body == seat.body->body) return false;
    feet = hit.point + glm::vec3(0, 0.025f, 0);
    return physics.CharacterFits(radius, height, feet, actor);
}

glm::vec2 MoveInput(const Input& input) {
    const auto key = [&](int a, int b) { return input.IsKeyDown(a) || input.IsKeyDown(b) ? 1.0f : 0.0f; };
    const glm::vec2 keys(key(GLFW_KEY_D, GLFW_KEY_RIGHT) - key(GLFW_KEY_A, GLFW_KEY_LEFT),
                         key(GLFW_KEY_W, GLFW_KEY_UP) - key(GLFW_KEY_S, GLFW_KEY_DOWN));
    return glm::dot(keys, keys) > 0.0f ? glm::normalize(keys) : input.GamepadStick();
}

void RestoreLocomotion(Engine& engine, Entity player, bool autoAnimate) {
    if (auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player)) c->autoAnimate = autoAnimate;
}

} // namespace

bool GameplayDriver::RequestVehicle(Engine& engine, Entity candidate) {
    auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player);
    const Seat seat = FindSeat(engine, candidate);
    if (phase != DriverPhase::OnFoot || !c || c->character == InvalidCharacter || !c->grounded || c->knockedDown > 0.0f ||
        !seat || engine.GetRegistry().Valid(seat.vehicle->driver)) return false;
    auto& physics = engine.GetPhysics();
    if (physics.GetVehicleTelemetry(seat.vehicle->vehicle).speedKmh > kParkSpeed * 3.6f) return false;
    const auto self = physics.GetCharacterBody(c->character);
    float best = kEnterRange;
    for (const int candidateSide : {1, -1}) {
        glm::vec3 point;
        if (!DoorPoint(physics, seat, candidateSide, c->radius, c->height, self, point)) continue;
        const glm::vec3 delta = point - c->currPosition;
        const float distance = glm::length(delta);
        if (distance >= best) continue;
        if (distance > 0.1f && physics.SphereClearance(c->currPosition + glm::vec3(0, 0.65f, 0),
            delta / distance, distance, c->radius * 0.75f, self) < distance - 0.03f) continue;
        best = distance;
        side = candidateSide;
    }
    if (best >= kEnterRange) return false;
    vehicle = candidate;
    seat.vehicle->driver = player;
    seat.vehicle->driverDoorSide = side;
    phase = DriverPhase::Approaching;
    timer = 3.0f;
    held = InvalidBody;
    jumpTime = 0.0f;
    grab = false;
    return true;
}

bool GameplayDriver::RequestExit(Engine& engine) {
    const Seat seat = FindSeat(engine, vehicle);
    auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player);
    if (phase != DriverPhase::Driving || !seat || !c || seat.vehicle->driver != player) return false;
    auto& physics = engine.GetPhysics();
    if (physics.GetVehicleTelemetry(seat.vehicle->vehicle).speedKmh > kParkSpeed * 3.6f) return false;
    for (int candidate : {side, -side}) {
        glm::vec3 point;
        if (!DoorPoint(physics, seat, candidate, c->radius, c->height, InvalidBody, point)) continue;
        side = candidate;
        phase = DriverPhase::Exiting;
        seat.vehicle->driverDoorSide = side;
        timer = 0.38f;
        return true;
    }
    return false;
}

void GameplayDriver::Cancel(Engine& engine) {
    if (phase == DriverPhase::Driving || phase == DriverPhase::Exiting) {
        RequestExit(engine);
        return;
    }
    const Seat seat = FindSeat(engine, vehicle);
    if (seat && seat.vehicle->driver == player) {
        seat.vehicle->driver = NullEntity;
        closingVehicle = vehicle;
    }
    if (phase == DriverPhase::Entering) RestoreLocomotion(engine, player, savedAutoAnimate);
    phase = DriverPhase::OnFoot;
    vehicle = NullEntity;
}

void GameplayDriver::UpdateInput(Engine& engine) {
    const auto& input = engine.GetInput();
    use |= input.IsKeyPressed(GLFW_KEY_F) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_Y);
    grab |= input.IsKeyPressed(GLFW_KEY_E) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_X);
    if (phase == DriverPhase::OnFoot && (input.IsKeyPressed(GLFW_KEY_SPACE) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_A)))
        jumpTime = tuning.jumpBuffer;
    if (input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_B)) crouch = !crouch;
}

void GameplayDriver::FixedUpdate(Engine& engine, float dt) {
    Step(engine, dt);
    if (auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player)) {
        c->driverPhase = phase;
        c->interactionVehicle = vehicle;
    }
}

void GameplayDriver::Step(Engine& engine, float dt) {
    auto& registry = engine.GetRegistry();
    auto& physics = engine.GetPhysics();
    auto* c = registry.TryGet<CharacterComponent>(player);
    Seat seat = FindSeat(engine, vehicle);
    if (!c || (phase != DriverPhase::OnFoot && (!seat || seat.vehicle->driver != player))) {
        if (c && c->character == InvalidCharacter) {
            glm::vec3 point = lastVehiclePosition + glm::vec3(0, 1.5f, 0);
            RaycastHit ground;
            if (physics.Raycast(point, {0, -1, 0}, 6.0f, ground)) point = ground.point + glm::vec3(0, 0.025f, 0);
            if (!engine.SetCharacterEnabled(player, true, point)) return;
            engine.SetCameraTarget(player);
        }
        if (phase == DriverPhase::Entering) RestoreLocomotion(engine, player, savedAutoAnimate);
        phase = DriverPhase::OnFoot;
        Cancel(engine);
        if (!c) return;
    }
    if (auto* car = registry.TryGet<VehicleComponent>(closingVehicle); car && car->driver == NullEntity) {
        car->driverDoor = std::max(0.0f, car->driverDoor - dt * 4.0f);
        if (car->driverDoor == 0.0f) closingVehicle = NullEntity;
    } else closingVehicle = NullEntity;
    const auto& input = engine.GetInput();
    const glm::vec2 axes = MoveInput(input);
    if (use) {
        use = false;
        if (phase == DriverPhase::Driving) RequestExit(engine);
        else if (phase == DriverPhase::Approaching || phase == DriverPhase::Entering) Cancel(engine);
        else if (phase == DriverPhase::OnFoot) {
            std::vector<std::pair<float, Entity>> nearby;
            registry.Each<VehicleComponent, RigidBodyComponent>([&](Entity entity, VehicleComponent&, RigidBodyComponent& rb) {
                const float distance = glm::distance(c->currPosition, rb.currPosition);
                if (distance < kEnterRange + 2.0f) nearby.emplace_back(distance, entity);
            });
            std::sort(nearby.begin(), nearby.end());
            for (const auto& entry : nearby) if (RequestVehicle(engine, entry.second)) break;
        }
        seat = FindSeat(engine, vehicle);
    }
    if (phase != DriverPhase::OnFoot && seat) {
        auto& car = *seat.vehicle;
        lastVehiclePosition = seat.body->currPosition;
        car.throttle = car.steering = car.handBrake = 0.0f;
        car.brake = 1.0f;
        if (phase == DriverPhase::Driving) {
            const float forward = std::clamp(axes.y + input.GamepadTrigger(true) - input.GamepadTrigger(false), -1.0f, 1.0f);
            const float speed = physics.GetVehicleTelemetry(car.vehicle).forwardSpeed;
            const bool opposing = forward * speed < -0.25f;
            car.throttle = opposing ? 0.0f : forward;
            car.steering = axes.x;
            car.brake = opposing ? std::abs(forward) : 0.0f;
            car.handBrake = input.IsKeyDown(GLFW_KEY_SPACE) || input.IsGamepadDown(GLFW_GAMEPAD_BUTTON_A) ? 1.0f : 0.0f;
            car.driverDoor = std::max(0.0f, car.driverDoor - dt * 4.0f);
            return;
        }

        const float speed = physics.GetVehicleTelemetry(car.vehicle).speedKmh;
        glm::vec3 point;
        const auto self = physics.GetCharacterBody(c->character);
        const bool clear = speed <= kParkSpeed * 3.6f &&
            DoorPoint(physics, seat, side, c->radius, c->height, self, point);
        timer -= dt;
        if (phase == DriverPhase::Exiting) {
            car.driverDoor = std::min(1.0f, car.driverDoor + dt * 4.0f);
            if (!clear) { phase = DriverPhase::Driving; return; }
            if (timer > 0.0f) return;
            if (!engine.SetCharacterEnabled(player, true, point)) { phase = DriverPhase::Driving; return; }
            if (engine.PlayAnimation(player, "vehicle_exit", 0.1f, false)) c->animationOverrideRemaining = 0.55f;
            phase = DriverPhase::OnFoot;
            car.driver = NullEntity;
            closingVehicle = vehicle;
            vehicle = NullEntity;
            engine.SetCameraTarget(player);
            return;
        }
        c->moveVelocity = glm::vec3(0.0f);
        if (!clear || c->knockedDown > 0.0f || glm::length(axes) > 0.2f) { Cancel(engine); return; }
        const glm::vec3 delta = Flat(point - c->currPosition);
        if (phase == DriverPhase::Approaching) {
            if (timer <= 0.0f) { Cancel(engine); return; }
            if (glm::length(delta) > 0.20f) {
                c->moveVelocity = Limited(delta * 5.0f, 2.3f);
                return;
            }
            phase = DriverPhase::Entering;
            timer = 0.45f;
            savedAutoAnimate = c->autoAnimate;
            if (engine.PlayAnimation(player, "vehicle_enter", 0.1f, false)) c->autoAnimate = false;
        }
        car.driverDoor = std::min(1.0f, car.driverDoor + dt * 4.0f);
        if (timer <= 0.0f) {
            if (glm::length(delta) > 0.4f || !engine.SetCharacterEnabled(player, false, {})) { Cancel(engine); return; }
            RestoreLocomotion(engine, player, savedAutoAnimate);
            phase = DriverPhase::Driving;
            engine.SetCameraTarget(vehicle);
        }
        return;
    }

    if (c->character == InvalidCharacter) return;
    const glm::vec3 horizontal = Flat(engine.GetCamera().Forward());
    const glm::vec3 forward = glm::dot(horizontal, horizontal) > 0.001f ? glm::normalize(horizontal) : glm::vec3(0, 0, 1);
    const glm::vec3 right = glm::cross(forward, glm::vec3(0, 1, 0));
    c->crouchRequested = crouch || input.IsKeyDown(GLFW_KEY_LEFT_CONTROL);
    c->useFacingHeading = strafe;
    c->facingHeading = std::atan2(forward.x, forward.z);
    const bool sprint = input.IsKeyDown(GLFW_KEY_LEFT_SHIFT) || input.IsGamepadDown(GLFW_GAMEPAD_BUTTON_LEFT_THUMB);
    const float speed = c->crouched || c->crouchRequested ? tuning.crouch : sprint ? tuning.sprint :
                        input.IsKeyDown(GLFW_KEY_LEFT_ALT) ? tuning.walk : tuning.run;
    c->moveVelocity = (forward * axes.y + right * axes.x) * speed;
    if (jumpTime > 0.0f && c->grounded && !c->crouched && !c->crouchRequested) { c->jump = true; jumpTime = 0.0f; }
    else jumpTime = std::max(0.0f, jumpTime - dt);

    const glm::vec3 hand = c->currPosition + glm::vec3(0, c->crouched ? 0.8f : 1.15f, 0);
    const auto self = physics.GetCharacterBody(c->character);
    if (grab) {
        grab = false;
        if (held != InvalidBody) held = InvalidBody;
        else {
            const glm::vec3 low = c->currPosition + glm::vec3(0, 0.40f, 0);
            for (glm::vec3 origin : {hand, low}) {
                RaycastHit hit;
                if (!physics.Raycast(origin, forward, 2.1f, hit, self)) continue;
                const auto* body = registry.TryGet<RigidBodyComponent>(static_cast<Entity>(hit.userData));
                if (!body || body->body != hit.body || body->motion != BodyMotion::Dynamic) continue;
                const float mass = physics.GetMass(hit.body);
                if (mass > 0.0f && mass <= 32.0f) {
                    held = hit.body;
                    break;
                }
            }
        }
    }
    if (!physics.IsValid(held) || c->knockedDown > 0.0f) { held = InvalidBody; return; }
    glm::vec3 position;
    glm::quat rotation;
    physics.GetBodyTransform(held, position, rotation);
    const glm::vec3 offset = position - hand;
    const float distance = glm::length(offset);
    RaycastHit hit;
    if (distance > 3.0f || (distance > 0.01f && physics.Raycast(hand, offset / distance, distance, hit, self) && hit.body != held)) {
        held = InvalidBody;
        return;
    }
    const glm::vec3 target = hand + forward * 1.05f;
    const glm::vec3 acceleration = (target - position) * 58.0f - physics.GetLinearVelocity(held) * 13.0f - physics.GetGravity();
    physics.AddImpulse(held, Limited(acceleration, 40.0f) * (physics.GetMass(held) * dt));
}

} // namespace mage
