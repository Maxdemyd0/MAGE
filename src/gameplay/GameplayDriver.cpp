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
    BodyHandle body;
    explicit operator bool() const { return vehicle && body != InvalidBody; }
    bool IsAI() const { return vehicle->vehicle == InvalidVehicle; }
    float Speed(const PhysicsWorld& physics) const {
        return IsAI() ? vehicle->aiSpeedKmh : physics.GetVehicleTelemetry(vehicle->vehicle).speedKmh;
    }
    VehicleSeat* At(size_t index) const {
        return vehicle && index < vehicle->seats.size() ? &vehicle->seats[index] : nullptr;
    }
};

Seat FindSeat(Engine& engine, Entity entity) {
    auto& registry = engine.GetRegistry();
    auto* vehicle = registry.TryGet<VehicleComponent>(entity);
    const auto* body = registry.TryGet<RigidBodyComponent>(entity);
    return {vehicle, body ? body->body : vehicle ? vehicle->aiInteractionBody : InvalidBody};
}

bool DoorPoint(PhysicsWorld& physics, const Seat& seat, const VehicleSeat& slot, int side, float radius, float height,
               BodyHandle actor, glm::vec3& feet) {
    glm::vec3 position(0.0f);
    glm::quat rotation(1,0,0,0);
    physics.GetBodyTransform(seat.body, position, rotation);
    if (glm::dot(rotation * glm::vec3(0, 1, 0), glm::vec3(0, 1, 0)) < 0.75f) return false;
    const glm::vec3 localZ = rotation * glm::vec3(0, slot.access.y, slot.access.z);
    const float doorWidth = std::max(std::abs(slot.access.x), seat.vehicle->bodyHalfExtents.x);
    const glm::vec3 offset = Flat(rotation * glm::vec3(side * (doorWidth + radius + 0.38f), 0, 0));
    const glm::vec3 from = position + localZ + glm::vec3(0, 0.35f, 0);
    const float distance = glm::length(offset);
    if (physics.SphereClearance(from, offset / distance, distance, 0.18f, seat.body, actor) < distance - 0.01f)
        return false;
    RaycastHit hit;
    if (!physics.Raycast(from + offset + glm::vec3(0, 0.35f, 0), {0, -1, 0}, 2.5f, hit, actor) ||
        hit.normal.y < 0.7f || hit.body == seat.body) return false;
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

bool GameplayDriver::RequestVehicle(Engine& engine, Entity candidate, size_t requested) {
    auto& registry = engine.GetRegistry();
    auto* c = registry.TryGet<CharacterComponent>(player);
    const Seat seat = FindSeat(engine, candidate);
    if (phase != DriverPhase::OnFoot || !c || c->character == InvalidCharacter || !c->grounded ||
        c->knockedDown > 0.0f || registry.Valid(c->interactionVehicle) || !seat) return false;
    auto& physics = engine.GetPhysics();
    if (seat.Speed(physics) > kParkSpeed * 3.6f) return false;
    const auto self = physics.GetCharacterBody(c->character);
    float best = kEnterRange;
    size_t selected = DefaultDriverSeat;
    int selectedSide = 1;
    for (size_t i = 0; i < seat.vehicle->seats.size(); ++i) {
        auto& slot = seat.vehicle->seats[i];
        if (registry.Valid(slot.occupant)) continue;
        if (requested == DefaultDriverSeat ? !slot.driver : requested == AnyPassengerSeat ? slot.driver : i != requested) continue;
        if (slot.driver && (seat.IsAI() || registry.Valid(seat.vehicle->driver))) continue;
        for (const int candidateSide : {1, -1}) {
            if (!slot.eitherSide && candidateSide != (slot.access.x < 0.0f ? -1 : 1)) continue;
            glm::vec3 point;
            if (!DoorPoint(physics, seat, slot, candidateSide, c->radius, c->height, self, point)) continue;
            const glm::vec3 delta = point - c->currPosition;
            const float distance = glm::length(delta);
            if (distance >= best) continue;
            if (distance > 0.1f && physics.SphereClearance(c->currPosition + glm::vec3(0, 0.65f, 0),
                delta / distance, distance, c->radius * 0.75f, self) < distance - 0.03f) continue;
            selected = i;
            selectedSide = candidateSide;
            best = distance;
        }
    }
    auto* slot = seat.At(selected);
    if (!slot) return false;
    vehicle = candidate;
    seatIndex = selected;
    c->interactionVehicle = candidate;
    side = selectedSide;
    slot->occupant = player;
    if (slot->driver) seat.vehicle->driver = player;
    phase = DriverPhase::Approaching;
    timer = 3.0f;
    held = InvalidBody;
    jumpTime = 0.0f;
    grab = false;
    return true;
}

bool GameplayDriver::BoardAtSpawn(Engine& engine, Entity candidate, size_t requested) {
    const Seat seat = FindSeat(engine, candidate);
    auto& registry = engine.GetRegistry();
    auto* c = registry.TryGet<CharacterComponent>(player);
    if (!seat || phase != DriverPhase::OnFoot || !c || registry.Valid(c->interactionVehicle)) return false;
    for (size_t i = 0; i < seat.vehicle->seats.size(); ++i) {
        auto& slot = seat.vehicle->seats[i];
        if (requested == DefaultDriverSeat ? !slot.driver : requested == AnyPassengerSeat ? slot.driver : i != requested) continue;
        if (registry.Valid(slot.occupant) || (slot.driver && (seat.IsAI() || registry.Valid(seat.vehicle->driver)))) continue;
        if (!engine.SetCharacterEnabled(player, false, {})) return false;
        slot.occupant = player;
        if (slot.driver) seat.vehicle->driver = player;
        vehicle = candidate;
        seatIndex = i;
        c->interactionVehicle = candidate;
        side = slot.access.x < 0.0f ? -1 : 1;
        phase = slot.driver ? DriverPhase::Driving : DriverPhase::Passenger;
        if (ownsCamera) engine.SetCameraTarget(vehicle);
        return true;
    }
    return false;
}

bool GameplayDriver::RequestExit(Engine& engine) {
    const Seat seat = FindSeat(engine, vehicle);
    auto* slot = seat.At(seatIndex);
    auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player);
    if ((phase != DriverPhase::Driving && phase != DriverPhase::Passenger) || !slot || !c || slot->occupant != player) return false;
    auto& physics = engine.GetPhysics();
    if (seat.Speed(physics) > kParkSpeed * 3.6f) return false;
    for (int candidate : {side, -side}) {
        if (candidate != side && !slot->eitherSide) break;
        if (!DoorPoint(physics, seat, *slot, candidate, c->radius, c->height, InvalidBody, exitPoint)) continue;
        side = candidate;
        phase = DriverPhase::Exiting;
        timer = 0.72f;
        glm::vec3 position;
        glm::quat rotation;
        physics.GetBodyTransform(seat.body, position, rotation);
        const glm::vec3 forward = rotation * glm::vec3(0,0,1);
        const auto yaw = glm::angleAxis(std::atan2(forward.x, forward.z), glm::vec3(0,1,0));
        engine.SetEntityTransform(player, exitPoint + glm::vec3(0,c->originHeight,0), yaw);
        engine.PlayAnimation(player, "vehicle_exit", 0.10f, false);
        return true;
    }
    return false;
}

void GameplayDriver::Cancel(Engine& engine) {
    if (InVehicle()) {
        RequestExit(engine);
        return;
    }
    const Seat seat = FindSeat(engine, vehicle);
    if (auto* slot = seat.At(seatIndex); slot && slot->occupant == player) {
        slot->occupant = NullEntity;
        if (slot->driver) seat.vehicle->driver = NullEntity;
        closingVehicle = vehicle;
        closingSeat = seatIndex;
    }
    if (phase == DriverPhase::Entering) RestoreLocomotion(engine, player, savedAutoAnimate);
    phase = DriverPhase::OnFoot;
    vehicle = NullEntity;
    seatIndex = DefaultDriverSeat;
    if (auto* c = engine.GetRegistry().TryGet<CharacterComponent>(player)) c->interactionVehicle = NullEntity;
}

void GameplayDriver::UpdateInput(Engine& engine) {
    if (!localInput) return;
    const auto& input = engine.GetInput();
    const bool interaction = input.IsKeyPressed(GLFW_KEY_F) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_Y);
    if (interaction) {
        use = true;
        passengerRequested = input.IsKeyDown(GLFW_KEY_LEFT_ALT) || input.IsGamepadDown(GLFW_GAMEPAD_BUTTON_LEFT_BUMPER);
    }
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
    auto* slot = seat.At(seatIndex);
    if (!c || (phase != DriverPhase::OnFoot && (!slot || slot->occupant != player))) {
        if (c && c->character == InvalidCharacter) {
            glm::vec3 point = lastVehiclePosition + glm::vec3(0, 1.5f, 0);
            RaycastHit ground;
            if (physics.Raycast(point, {0, -1, 0}, 6.0f, ground)) point = ground.point + glm::vec3(0, 0.025f, 0);
            if (!engine.SetCharacterEnabled(player, true, point)) return;
            if (ownsCamera) engine.SetCameraTarget(player);
        }
        if (phase == DriverPhase::Entering) RestoreLocomotion(engine, player, savedAutoAnimate);
        phase = DriverPhase::OnFoot;
        Cancel(engine);
        if (!c) return;
    }
    if (auto* closing = FindSeat(engine, closingVehicle).At(closingSeat); closing && closing->occupant == NullEntity) {
        closing->door = std::max(0.0f, closing->door - dt * 4.0f);
        if (closing->door == 0.0f) closingVehicle = NullEntity;
    } else closingVehicle = NullEntity;
    const auto& input = engine.GetInput();
    const glm::vec2 axes = localInput ? MoveInput(input) : glm::vec2(0.0f);
    if (use) {
        use = false;
        if (phase == DriverPhase::Driving || phase == DriverPhase::Passenger) RequestExit(engine);
        else if (phase == DriverPhase::Approaching || phase == DriverPhase::Entering) Cancel(engine);
        else if (phase == DriverPhase::OnFoot) {
            std::vector<std::pair<float, Entity>> nearby;
            registry.Each<VehicleComponent, TransformComponent>([&](Entity entity, VehicleComponent&, TransformComponent& tf) {
                const float distance = glm::distance(c->currPosition, tf.position);
                if (distance < kEnterRange + 2.0f) nearby.emplace_back(distance, entity);
            });
            std::sort(nearby.begin(), nearby.end());
            const size_t requested = passengerRequested ? AnyPassengerSeat : DefaultDriverSeat;
            for (const auto& entry : nearby) if (RequestVehicle(engine, entry.second, requested)) break;
            if (phase == DriverPhase::OnFoot && acquireTraffic) acquireTraffic(engine, requested);
        }
        seat = FindSeat(engine, vehicle);
        slot = seat.At(seatIndex);
    }
    if (phase != DriverPhase::OnFoot && slot) {
        auto& car = *seat.vehicle;
        glm::quat carRotation;
        physics.GetBodyTransform(seat.body, lastVehiclePosition, carRotation);
        if (slot->driver) {
            car.throttle = car.steering = car.handBrake = 0.0f;
            car.brake = 1.0f;
        }
        if (phase == DriverPhase::Passenger || phase == DriverPhase::Driving) {
            if (auto* tf = registry.TryGet<TransformComponent>(player)) {
                tf->position = lastVehiclePosition + carRotation * slot->position;
                tf->rotation = carRotation;
            }
        }
        if (phase == DriverPhase::Passenger) {
            slot->door = std::max(0.0f, slot->door - dt * 4.0f);
            return;
        }
        if (phase == DriverPhase::Driving) {
            if (!localInput) return;
            const float forward = std::clamp(axes.y + input.GamepadTrigger(true) - input.GamepadTrigger(false), -1.0f, 1.0f);
            const float speed = physics.GetVehicleTelemetry(car.vehicle).forwardSpeed;
            const bool opposing = forward * speed < -0.25f;
            car.throttle = opposing ? 0.0f : forward;
            car.steering = axes.x;
            car.brake = opposing ? std::abs(forward) : 0.0f;
            car.handBrake = input.IsKeyDown(GLFW_KEY_SPACE) || input.IsGamepadDown(GLFW_GAMEPAD_BUTTON_A) ? 1.0f : 0.0f;
            slot->door = std::max(0.0f, slot->door - dt * 4.0f);
            return;
        }

        const float speed = seat.Speed(physics);
        glm::vec3 point;
        const auto self = physics.GetCharacterBody(c->character);
        const bool clear = speed <= kParkSpeed * 3.6f &&
            DoorPoint(physics, seat, *slot, side, c->radius, c->height, self, point);
        timer -= dt;
        if (phase == DriverPhase::Exiting) {
            slot->door = std::min(1.0f, slot->door + dt * 3.5f);
            slot->openSide = static_cast<int8_t>(side);
            if (!clear) { phase = slot->driver ? DriverPhase::Driving : DriverPhase::Passenger; return; }
            if (timer > 0.0f) return;
            if (!engine.SetCharacterEnabled(player, true, point)) { phase = slot->driver ? DriverPhase::Driving : DriverPhase::Passenger; return; }
            c->heading = c->prevHeading = std::atan2((carRotation * glm::vec3(0,0,1)).x, (carRotation * glm::vec3(0,0,1)).z);
            phase = DriverPhase::OnFoot;
            if (slot->driver) car.driver = NullEntity;
            slot->occupant = NullEntity;
            closingVehicle = vehicle;
            closingSeat = seatIndex;
            seatIndex = DefaultDriverSeat;
            vehicle = NullEntity;
            if (ownsCamera) engine.SetCameraTarget(player);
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
            timer = 0.72f;
            savedAutoAnimate = c->autoAnimate;
            if (engine.PlayAnimation(player, "vehicle_enter", 0.1f, false)) c->autoAnimate = false;
        }
        const float progress = 1.0f - std::clamp(timer / 0.72f, 0.0f, 1.0f);
        slot->door = std::clamp(progress / 0.35f, 0.0f, 1.0f);
        slot->openSide = static_cast<int8_t>(side);
        if (timer <= 0.0f) {
            if (glm::length(delta) > 0.4f || !engine.SetCharacterEnabled(player, false, {})) { Cancel(engine); return; }
            RestoreLocomotion(engine, player, savedAutoAnimate);
            phase = slot->driver ? DriverPhase::Driving : DriverPhase::Passenger;
            if (ownsCamera) engine.SetCameraTarget(vehicle);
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
