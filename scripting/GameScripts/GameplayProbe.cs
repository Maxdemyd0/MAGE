// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
using System;
using Mage;

namespace GameScripts
{
    // Instantiated only by the runtime gameplay verification scenario.
    public sealed class GameplayProbe : Entity
    {
        public override void OnCreate()
        {
            if (!float.IsFinite(Camera.FieldOfView) || !ApplyImpulse(new Vector3(0, 1, 0)))
                throw new InvalidOperationException("Gameplay binding did not return usable values");
            _ = Input.GamepadStick();
        }

        public override void OnCollisionEnter(uint other, float approachSpeed)
        {
            if (other == uint.MaxValue || approachSpeed < 1f) return;
            Log.Info("[GameplayCheck] Managed impulse, FOV, input and collision callback passed");
            Destroy(ID);
        }
    }
}
