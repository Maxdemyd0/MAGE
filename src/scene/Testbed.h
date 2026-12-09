// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - vertical-slice testbed scene: checkerboard ground, ramps, props and a drivable
// 4-wheel raycast vehicle controlled from C# (GameScripts.TestVehicleScript).
// Shared by MAGE_Runtime and MAGE_Editor.

#include "core/Camera.h"
#include "core/ECS.h"
#include "physics/PhysicsWorld.h"

namespace mage {

class Engine;

class MAGE_API Testbed {
public:
    static constexpr const char* kVehicleScript = "GameScripts.TestVehicleScript";
    static constexpr const char* kPlayerScript = "GameScripts.PlayerScript";
    static constexpr const char* kPedestrianScript = "GameScripts.PedestrianScript";
    bool nativePlayer = false; // city supplies GameplayDriver and owns its input
    bool startOnFoot = false; // set before Build
    bool environmentDemo = false; // the world comes from the demo sectors: no test ground, ramps or props
    int pedestrians = 0;      // spawned around the plaza once its navigation mesh is ready
    bool customSpawn = false; // use spawnPosition / spawnYawDegrees / playerOffset instead of the defaults (city demo)
    glm::vec3 spawnPosition{0.0f, 1.2f, -20.0f};
    float spawnYawDegrees = 0.0f;
    glm::vec3 playerOffset{-3.0f, -1.2f, 0.0f};

    void Build(Engine& engine);
    void Update(Engine& engine, float dt, bool cameraInputAllowed = true);
    void FixedUpdate(Engine& engine, float dt);   // native controller fallback (no .NET)

    void ResetVehicle(Engine& engine);
    void DrawTuningWindow(Engine& engine, bool* open = nullptr);
    void DrawHud(Engine& engine);
    void DrawPathTracerWindow(Engine& engine, bool* open = nullptr);

    Entity Vehicle() const { return m_vehicle; }
    Entity Player() const { return m_player; }
    bool UsingNativeController(Engine& engine) const;

    enum class CameraMode { Chase, Fly };
    CameraMode cameraMode = CameraMode::Chase;
    ChaseCameraController chaseCamera;
    ThirdPersonCameraController thirdPersonCamera;
    FlyCameraController flyCamera;

private:
    void BuildGround(Engine& engine);
    void BuildRamps(Engine& engine);
    void BuildProps(Engine& engine);

    Entity m_vehicle = NullEntity;
    Entity m_player = NullEntity;
    Entity m_lastTarget = NullEntity;
    int m_spawnedPedestrians = 0;
    glm::vec3 m_spawnPosition{0.0f, 1.2f, -20.0f};
    float m_nativeSteer = 0.0f;
    float m_previousForward = 1.0f;
};

} // namespace mage
