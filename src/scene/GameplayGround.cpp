// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/GameplayGround.h"
#include "core/Engine.h"
#include "animation/AnimationSystem.h"
#include "scripting/ScriptHost.h"
#include "core/Input.h"
#include "core/Window.h"
#include "core/Log.h"
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <algorithm>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

namespace mage {

void GameplayGround::Build(Engine& engine) {
    auto box = [&](const char* name, glm::vec3 p, glm::vec3 size, glm::vec3 color, SpawnPhysics motion = SpawnPhysics::Static,
                   glm::quat rotation = glm::quat(1, 0, 0, 0), float friction = 0.7f) {
        SpawnDesc d;
        d.name = name;
        d.position = p;
        d.scale = size;
        d.albedo = color;
        d.rotation = rotation;
        d.physics = motion;
        d.friction = friction;
        if (motion == SpawnPhysics::Dynamic) { d.mass = 14.0f; d.continuousCollision = true; }
        return engine.SpawnPrimitive(d);
    };
    box("Dry asphalt", {0,-0.5f,0}, {88,1,90}, {0.34f,0.37f,0.39f});
    box("Wet skidpad", {25,-0.09f,9}, {20,0.2f,51}, {0.12f,0.22f,0.28f}, SpawnPhysics::Static, glm::quat(1,0,0,0), 0.23f);
    for (float z = -12; z < 30; z += 4)
        box("Skidpad stripe", {25,0.014f,z}, {0.12f,0.012f,1.8f}, {0.61f,0.82f,0.86f}, SpawnPhysics::None);
    for (int i = 0; i < 7; ++i)
        box("Stair", {-9,0.1f*(i+1),-5.0f+i*0.48f}, {3.5f,0.2f*(i+1),0.49f}, {0.75f,0.46f,0.17f});
    for (const float angle : {18.0f, 55.0f}) {
        const float x = angle < 30 ? -15.0f : -21.0f;
        const auto rotation = glm::angleAxis(glm::radians(-angle), glm::vec3(1,0,0));
        box("Slope", {x, std::sin(glm::radians(angle))*3.0f, 1}, {3.5f,0.3f,6}, {0.49f,0.60f,0.64f}, SpawnPhysics::Static, rotation);
    }
    box("Crouch tunnel roof", {-8,1.51f,-11}, {3,0.32f,3.5f}, {0.70f,0.44f,0.13f});
    for (float x : {-9.65f,-6.35f}) box("Tunnel wall", {x,0.8f,-11}, {0.30f,1.6f,3.5f}, {0.57f,0.60f,0.61f});
    box("Camera wall", {2,1.4f,-18}, {9,2.8f,0.45f}, {0.49f,0.58f,0.59f});
    box("Camera corner", {-2.3f,1.4f,-16}, {0.45f,2.8f,4}, {0.49f,0.58f,0.59f});
    for (int i = 0; i < 5; ++i)
        box("Carry crate", {-4.5f+0.65f*i,0.3f,-7}, {0.56f,0.56f,0.56f}, {0.78f,0.42f,0.18f}, SpawnPhysics::Dynamic);
    platform = box("Moving platform", {-15,0.28f,-10}, {3,0.55f,3}, {0.17f,0.65f,0.48f}, SpawnPhysics::Kinematic);
    const VehicleProfile profiles[] = {VehicleProfile::Sedan, VehicleProfile::Sport, VehicleProfile::Heavy};
    const char* names[] = {"Sedan", "Sport", "Heavy"};
    const glm::vec3 colors[] = {{0.83f,0.23f,0.14f},{0.14f,0.68f,0.79f},{0.92f,0.66f,0.20f}};
    for (int i = 0; i < 3; ++i) {
        auto desc = MakeVehicleProfile(profiles[i]);
        desc.position = {4.0f + i*4.0f, 1.05f, -10};
        cars[i] = engine.SpawnVehicle(names[i], desc, colors[i], "");
        if (auto* v = engine.GetRegistry().TryGet<VehicleComponent>(cars[i])) v->brake = 1.0f;
    }
    SpawnDesc person;
    person.name = "Proving Ground Player";
    person.model = "models/mannequin/mannequin.glb";
    person.physics = SpawnPhysics::Character;
    person.position = {1.8f,0.04f,-12};
    driver.player = engine.SpawnPrimitive(person);
    if (checkStage > 0)
        pickupProbe = box("Pickup verification crate", {1.8f,0.30f,-10.75f}, {0.56f,0.56f,0.56f},
                          {0.78f,0.42f,0.18f}, SpawnPhysics::Dynamic);
    if (checkScripts) {
        SpawnDesc d;
        d.name = "Managed collision probe";
        d.script = "GameScripts.GameplayProbe";
        d.physics = SpawnPhysics::Dynamic;
        d.position = {9, 4, -16};
        probe = engine.SpawnPrimitive(d);
    }
    engine.SetCameraTarget(driver.player);
    engine.GetPhysics().OptimizeBroadPhase();
    engine.StartScripts();
    camera.controlFov = true;
    Log::Info("Gameplay proving ground: F enter/exit, E pick up/drop, C camera, Ctrl crouch, RMB orbit");
}

void GameplayGround::FixedUpdate(Engine& engine, float dt) {
    seconds += dt;
    if (const auto* body = engine.GetRegistry().TryGet<RigidBodyComponent>(platform))
        engine.GetPhysics().MoveKinematic(body->body, {-15,0.28f + 0.24f * (1.0f - std::cos(seconds)), -10 + 2.2f * std::sin(seconds)},
                                          glm::quat(1,0,0,0), dt);
    driver.FixedUpdate(engine, dt);
    if (checkStage > 0 && checkStage < 9) Check(engine, dt);
}

void GameplayGround::Check(Engine& engine, float dt) {
    checkTime += dt;
    auto fail = [&](const char* reason) {
        Log::Error("[GameplayCheck] Stage {}: {}", checkStage, reason);
        checkStage = -1;
        engine.RequestQuit();
    };
    auto& registry = engine.GetRegistry();
    const auto* c = registry.TryGet<CharacterComponent>(driver.player);
    const auto* v = registry.TryGet<VehicleComponent>(cars[0]);
    if (!c || !v || (checkScripts && !engine.GetScriptHost().IsReady())) return fail("scene or scripting unavailable");
    if (checkTime > 8.0f) return fail("stage timed out");
    auto next = [&] { ++checkStage; checkTime = 0.0f; };
    if (checkStage == 1 && checkTime < 1.55f) {
        auto& input = engine.GetInput();
        if (pickupStage == 0 && checkTime >= 0.45f) {
            input.InjectKey(GLFW_KEY_E, true);
            ++pickupStage;
        } else if (pickupStage == 1 && checkTime >= 0.55f) {
            input.InjectKey(GLFW_KEY_E, false);
            ++pickupStage;
        } else if (pickupStage == 2 && checkTime >= 0.95f) {
            const auto* crate = registry.TryGet<RigidBodyComponent>(pickupProbe);
            if (!crate || crate->currPosition.y < 0.75f) return fail("carry spring did not lift the prop");
            input.InjectKey(GLFW_KEY_E, true);
            ++pickupStage;
        } else if (pickupStage == 3 && checkTime >= 1.05f) {
            input.InjectKey(GLFW_KEY_E, false);
            ++pickupStage;
        } else if (pickupStage == 4 && checkTime >= 1.45f) {
            const auto* crate = registry.TryGet<RigidBodyComponent>(pickupProbe);
            if (!crate || crate->currPosition.y > 0.55f) return fail("dropped prop did not fall");
            engine.DestroyEntity(pickupProbe);
            ++pickupStage;
        }
    } else if (checkStage == 1) {
        if (!c->grounded || !driver.RequestVehicle(engine, cars[0]) || v->driver != driver.player)
            return fail("character did not reserve the sedan");
        next();
    } else if (checkStage == 2 && driver.phase == DriverPhase::Driving) {
        if (c->character != InvalidCharacter || engine.GetCameraTarget() != cars[0])
            return fail("character or camera ownership failed");
        engine.GetInput().InjectKey(GLFW_KEY_W, true);
        next();
    } else if (checkStage == 3 && checkTime >= 1.45f) {
        if (engine.GetPhysics().GetVehicleTelemetry(v->vehicle).speedKmh < 8.0f)
            return fail("driver input did not accelerate the sedan");
        engine.GetInput().InjectKey(GLFW_KEY_W, false);
        engine.GetInput().InjectKey(GLFW_KEY_SPACE, true);
        next();
    } else if (checkStage == 4 && checkTime >= 0.4f &&
               engine.GetPhysics().GetVehicleTelemetry(v->vehicle).speedKmh < 1.8f) {
        engine.GetInput().InjectKey(GLFW_KEY_SPACE, false);
        glm::vec3 position;
        glm::quat rotation;
        engine.GetEntityTransform(cars[0], position, rotation);
        for (int i = 0; i < 2; ++i) {
            SpawnDesc d;
            d.name = "Exit barrier";
            d.physics = SpawnPhysics::Static;
            d.position = position + rotation * glm::vec3(i == 0 ? 1.50f : -1.50f, 0.1f, 0.42f);
            d.scale = {0.8f, 2.0f, 1.5f};
            barriers[i] = engine.SpawnPrimitive(d);
        }
        if (driver.RequestExit(engine)) return fail("obstructed exit accepted");
        for (Entity barrier : barriers) engine.DestroyEntity(barrier);
        next();
    } else if (checkStage == 5 && checkTime >= 0.4f) {
        if (!driver.RequestExit(engine)) return fail("clear exit rejected");
        next();
    } else if (checkStage == 6 && driver.phase == DriverPhase::OnFoot) {
        if (c->character == InvalidCharacter || engine.GetCameraTarget() != driver.player || v->driver != NullEntity)
            return fail("exit failed to restore ownership");
        engine.GetInput().InjectKey(GLFW_KEY_LEFT_CONTROL, true);
        next();
    } else if (checkStage == 7 && checkTime >= 0.30f) {
        if (!c->crouched) return fail("crouch did not resize character");
        engine.GetInput().InjectKey(GLFW_KEY_LEFT_CONTROL, false);
        next();
    } else if (checkStage == 8 && checkTime >= 0.30f) {
        if (c->crouched) return fail("character failed to stand");
        if (checkScripts && registry.Valid(probe)) return fail("managed probe did not receive contact");
        Log::Info("[GameplayCheck] PASS pickup, drop, reservation, entry, driving, braking, obstructed exit, clear exit, crouch, camera transfer, scripts={}", checkScripts);
        next();
        engine.RequestQuit();
    }
}

void GameplayGround::Update(Engine& engine, float dt, bool mouseAllowed) {
    const auto& input = engine.GetInput();
    driver.UpdateInput(engine);
    const bool driving = driver.phase == DriverPhase::Driving || driver.phase == DriverPhase::Exiting;
    if (input.IsKeyPressed(GLFW_KEY_C) || input.IsGamepadPressed(GLFW_GAMEPAD_BUTTON_RIGHT_THUMB)) firstPerson = !firstPerson;
    if (input.IsKeyPressed(GLFW_KEY_V)) engine.GetWindow().SetCursorCaptured(!engine.GetWindow().CursorCaptured());
    if (input.IsKeyPressed(GLFW_KEY_F1)) engine.drawPhysicsDebug = !engine.drawPhysicsDebug;
    if (driving != wasDriving) {
        std::swap(camera.distance, savedZoom);
        wasDriving = driving;
    }
    auto& registry = engine.GetRegistry();
    const Entity subject = driving ? driver.vehicle : driver.player;
    const auto* transform = registry.TryGet<TransformComponent>(subject);
    auto* c = registry.TryGet<CharacterComponent>(driver.player);
    if (!transform || !c) return;
    const auto* body = registry.TryGet<RigidBodyComponent>(subject);
    auto& physics = engine.GetPhysics();
    const BodyHandle self = driving && body ? body->body : physics.GetCharacterBody(c->character);
    const glm::vec3 direction = transform->rotation * glm::vec3(0,0,1);
    camera.pivotHeight = driving ? 1.15f : c->crouched ? 1.0f : 1.55f;
    camera.firstPerson = firstPerson && !driving;
    driver.strafe = camera.firstPerson;
    camera.recenterOnHeading = driving;
    camera.speedFov = driving ? 5.0f : 2.0f;
    camera.speedForFullFov = driving ? 30.0f : 6.0f;
    const glm::vec3 feet = transform->position - glm::vec3(0, driving ? 0.0f : c->originHeight, 0);
    camera.Update(engine.GetCamera(), input, feet, driving ? physics.GetLinearVelocity(self) : c->velocity,
                  std::atan2(direction.x,direction.z), dt, mouseAllowed, engine.GetWindow().CursorCaptured(),
                  [&](const glm::vec3& from, const glm::vec3& dir, float distance) {
                      return physics.SphereClearance(from, dir, distance, 0.19f, self);
                  });
    if (auto* animator = registry.TryGet<AnimatorComponent>(driver.player)) {
        const auto* modelComponent = registry.TryGet<ModelComponent>(driver.player);
        const auto* model = modelComponent ? engine.GetAssets().GetModel(modelComponent->model) : nullptr;
        if (model) {
            const auto& rig = model->rig;
            animator->lookJoint = rig.FindNode("Head");
            animator->leanJoint = rig.FindNode("Spine");
            const glm::vec3 look = engine.GetCamera().Forward();
            const float relative = std::remainder(std::atan2(look.x, look.z) - c->heading, 6.2831853f);
            const float smooth = 1.0f - std::exp(-dt * 6.0f);
            animator->lookYaw += (std::clamp(relative, -0.7f, 0.7f) - animator->lookYaw) * smooth;
            const float sideways = glm::dot(c->velocity - c->groundVelocity, transform->rotation * glm::vec3(1,0,0));
            animator->leanRoll += (std::clamp(-sideways * 0.06f, -0.14f, 0.14f) - animator->leanRoll) * smooth;
            animator->layerClip = rig.FindClip("wave");
            animator->layerRoot = rig.FindNode("Chest");
            animator->layerWeight += ((input.IsKeyDown(GLFW_KEY_G) && !driving ? 1.0f : 0.0f) - animator->layerWeight) * smooth;
            if (animator->layerWeight < 0.005f) animator->layerWeight = 0.0f;
            animator->pelvisJoint = rig.FindNode("Hips");
            const float drop = c->crouched && rig.FindClip("crouch_idle") < 0 ? 0.42f : 0.0f;
            animator->pelvisDrop += (drop - animator->pelvisDrop) * smooth;
            if (animator->pelvisDrop < 0.005f) animator->pelvisDrop = 0.0f;
            const auto* pose = engine.GetAnimation().Get(driver.player);
            // Keep the solver optional for rigs lacking a conventional two-joint leg.
            const glm::mat4 world = glm::translate(glm::mat4(1), transform->position) *
                glm::mat4_cast(transform->rotation) * glm::scale(glm::mat4(1), transform->scale);
            for (int i = 0; i < 2; ++i) {
                auto& foot = animator->feet[i];
                foot.foot = rig.FindNode(i == 0 ? "LeftFoot" : "RightFoot");
                foot.knee = foot.foot >= 0 ? rig.nodes[foot.foot].parent : -1;
                foot.hip = foot.knee >= 0 ? rig.nodes[foot.knee].parent : -1;
                float weight = 0.0f;
                if (pose && c->grounded && foot.hip >= 0 && !driving &&
                    glm::length(c->velocity - c->groundVelocity) < 2.0f) {
                    const glm::vec3 ankle = glm::vec3(world * pose->globals[foot.foot][3]);
                    RaycastHit hit;
                    if (physics.Raycast(ankle + glm::vec3(0,0.20f,0), {0,-1,0}, 0.44f, hit, self) && hit.normal.y > 0.65f) {
                        foot.position = glm::vec3(glm::inverse(world) * glm::vec4(hit.point + glm::vec3(0,0.09f,0),1));
                        foot.normal = glm::inverse(transform->rotation) * hit.normal;
                        weight = 0.55f;
                    }
                }
                foot.weight += (weight - foot.weight) * smooth;
                if (foot.weight < 0.005f) foot.weight = 0.0f;
            }
        }
    }
    const bool visible = !driving && !camera.firstPerson && glm::distance(engine.GetCamera().position, feet + glm::vec3(0, camera.pivotHeight, 0)) > 0.32f;
    if (auto* model = registry.TryGet<ModelComponent>(driver.player)) model->visible = visible;
}

void GameplayGround::Draw(Engine& engine) {
    ImGui::SetNextWindowPos({14,14}, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.80f);
    if (ImGui::Begin("Gameplay Proving Ground", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("WASD / left stick  Move   |   RMB / right stick  Orbit");
        ImGui::TextUnformatted("Shift  Sprint   Alt  Walk   Ctrl / B  Crouch   Space / A  Jump");
        ImGui::TextUnformatted("F / Y  Enter or exit   E / X  Carry   C / R3  Camera");
        ImGui::TextUnformatted("Hold G  Wave while moving");
        ImGui::TextUnformatted("Orange stairs and tunnel west   |   Blue wet skidpad east");
        const auto* car = engine.GetRegistry().TryGet<VehicleComponent>(driver.vehicle);
        if (car && (driver.phase == DriverPhase::Driving || driver.phase == DriverPhase::Exiting)) {
            const auto telemetry = engine.GetPhysics().GetVehicleTelemetry(car->vehicle);
            ImGui::Text("%.0f km/h   Gear %d   Contact %d/4   Damage %.0f%%", telemetry.speedKmh, telemetry.gear,
                        telemetry.wheelsInContact, car->damage * 100.0f);
            ImGui::TextUnformatted("Space / A handbrake   |   Triggers accelerate and brake");
        }
    }
    ImGui::End();
}

} // namespace mage
