// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
using System;
using Mage;

namespace GameScripts
{
    /// <summary>
    /// Exercises the C# environment and audio API (used by the environment demo's autoplay run):
    /// reads the clock and weather, samples surfaces and water, plays and moves a sound, and logs
    /// what it saw every few seconds.
    /// </summary>
    public sealed class EnvironmentProbe : Entity
    {
        private float _timer;
        private SoundEmitter? _beep;
        private int _checks, _failed;
        private bool _pondChecked;

        private void Check(bool ok, string what)
        {
            ++_checks;
            if (!ok) { ++_failed; Log.Warn($"[C# probe] check failed: {what}"); }
        }

        public override void OnCreate()
        {
            float time = WorldClock.TimeOfDay;
            Check(time >= 0f && time < 24f, "time of day in 0..24");
            Check(WorldClock.DayOfYear >= 1 && WorldClock.DayOfYear <= 365, "day of year");
            Check(MathF.Abs(WorldClock.SunDirection.Length - 1f) < 0.01f, "sun direction is a unit vector");
            Check(Weather.Visibility > 0f, "visibility");
            SurfaceInfo street = Weather.Surface(new Vector3(0f, 0.3f, -20f));
            Check(street.Grip > 0f && street.Grip <= 2f, "surface grip");
            Check(!Weather.Water(new Vector3(0f, 0f, 0f)).Inside, "no water on the street");
            _beep = Audio.PlayAt("mage://tone_loop", Position, 0.05f, 1f, loop: true, maxDistance: 20f);
            Check(_beep != null && _beep.IsPlaying, "positional sound plays");
            Log.Info($"[C# probe] {time:F2} h, {Weather.Current}, {Weather.Temperature:F1} C, street grip x{street.Grip:F2}");
        }

        public override void OnUpdate(float dt)
        {
            if (_beep != null)
            {
                _beep.Position = Position + new Vector3(MathF.Sin(_timer), 0f, 0f);
                _beep.Pitch = 1f + 0.1f * MathF.Sin(_timer * 2f);
            }
            _timer += dt;
            if (_timer < 10f) return;
            _timer = 0f;
            if (!_pondChecked) { // the park sector (and its pond) streams in after the first frames
                WaterInfo pond = Weather.Water(new Vector3(-26f, -1f, 12f));
                Check(pond.Inside && pond.Depth > 0.3f, "pond sample");
                Log.Info($"[C# probe] pond depth {pond.Depth:F2} m, surface at {pond.SurfaceHeight:F2} m");
                _pondChecked = true;
            }
            SurfaceInfo here = Weather.Surface(Position + new Vector3(0f, 0.3f, 0f));
            Check(here.Wetness >= 0f && here.Wetness <= 1f, "wetness in 0..1");
            Log.Info($"[C# probe] {WorldClock.TimeOfDay:F2} h, {Weather.Current} -> {Weather.Target}, rain {Weather.Rain:F2}, " +
                     $"wind {Weather.Wind.Length:F1} m/s, ground wet {Weather.GroundWetness:F2}, here wet {here.Wetness:F2} grip x{here.Grip:F2}, " +
                     $"checks {_checks - _failed}/{_checks} passed");
        }

        public override void OnDestroy()
        {
            _beep?.Stop();
            Log.Info($"[C# probe] done: {_checks - _failed}/{_checks} checks passed");
        }
    }
}
