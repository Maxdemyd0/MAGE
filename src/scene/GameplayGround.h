// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Camera.h"
#include "gameplay/GameplayDriver.h"
#include <array>

namespace mage {

class MAGE_API GameplayGround {
public:
    void Build(Engine& engine);
    void EnableCheck(bool requireScripts) { checkStage = 1; checkScripts = requireScripts; }
    bool CheckPassed() const { return checkStage == 9; }
    void Update(Engine& engine, float dt, bool mouseAllowed);
    void FixedUpdate(Engine& engine, float dt);
    void Draw(Engine& engine);
    const GameplayDriver& Driver() const { return driver; }

private:
    void Check(Engine& engine, float dt);
    GameplayDriver driver;
    int checkStage = 0;
    bool checkScripts = false;
    Entity probe = NullEntity, pickupProbe = NullEntity;
    int pickupStage = 0;
    std::array<Entity, 2> barriers{};
    float checkTime = 0.0f;
    ThirdPersonCameraController camera;
    Entity platform = NullEntity;
    std::array<Entity, 3> cars{};
    float seconds = 0.0f;
    float savedZoom = 7.2f;
    bool firstPerson = false;
    bool wasDriving = false;
};

} // namespace mage
