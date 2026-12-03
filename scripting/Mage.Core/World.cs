// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
using System;
using Mage.Interop;

namespace Mage
{
    public enum WeatherType { Clear = 0, PartlyCloudy, Overcast, Rain, HeavyRain, Thunderstorm, Snow, Fog }

    public enum AudioBus { Music = 0, Effects, Ambience, Voice, UI, Vehicles, Footsteps }

    /// <summary>The world clock: time of day, its speed, the sun.</summary>
    public static class WorldClock
    {
        /// <summary>Hours, 0..24.</summary>
        public static float TimeOfDay
        {
            get => InternalCalls.EnvState().TimeOfDay;
            set => InternalCalls.EnvSetTime(value);
        }

        /// <summary>Game seconds per real second (0 stops the clock).</summary>
        public static float TimeScale
        {
            get => InternalCalls.EnvState().TimeScale;
            set => InternalCalls.EnvSetTimeScale(value);
        }

        public static int DayOfYear => InternalCalls.EnvState().DayOfYear;
        /// <summary>Unit vector towards the sun (+X east, +Y up, +Z north).</summary>
        public static Vector3 SunDirection => InternalCalls.EnvState().SunDirection;
        public static bool IsNight => InternalCalls.EnvState().SunDirection.Y < -0.05f;
    }

    /// <summary>What a surface is like right now (from the environment's surface field).</summary>
    public readonly struct SurfaceInfo
    {
        public readonly bool Valid, UnderRoof;
        public readonly float Wetness, PuddleMm, SnowMm, Temperature, Grip;
        internal SurfaceInfo(NativeSurfaceSample s)
        {
            Valid = s.Valid != 0; UnderRoof = s.Exposed == 0; Wetness = s.Wetness; PuddleMm = s.Puddle; SnowMm = s.Snow;
            Temperature = s.Temperature; Grip = s.Friction;
        }
    }

    public readonly struct WaterInfo
    {
        public readonly bool Inside;
        public readonly float SurfaceHeight, Depth;
        public readonly Vector3 Normal;
        internal WaterInfo(NativeWaterSample s) { Inside = s.Inside != 0; SurfaceHeight = s.SurfaceHeight; Depth = s.Depth; Normal = s.Normal; }
    }

    /// <summary>Weather, atmosphere and surface queries.</summary>
    public static class Weather
    {
        public static WeatherType Current => (WeatherType)InternalCalls.EnvState().Weather;
        public static WeatherType Target => (WeatherType)InternalCalls.EnvState().TargetWeather;

        /// <param name="transitionGameSeconds">Blend time in game seconds; negative uses the configured default.</param>
        public static void Set(WeatherType weather, float transitionGameSeconds = -1f) => InternalCalls.EnvSetWeather((int)weather, transitionGameSeconds);

        /// <summary>Rain intensity 0..1.</summary>
        public static float Rain => InternalCalls.EnvState().Rain;
        public static float Snow => InternalCalls.EnvState().Snow;
        /// <summary>Wind velocity (m/s, blowing towards), gusts included.</summary>
        public static Vector3 Wind => InternalCalls.EnvState().Wind;
        public static float Temperature => InternalCalls.EnvState().Temperature;
        public static float Humidity => InternalCalls.EnvState().Humidity;
        /// <summary>Meteorological visibility in metres.</summary>
        public static float Visibility => InternalCalls.EnvState().Visibility;
        /// <summary>Average surface wetness around the player, 0..1.</summary>
        public static float GroundWetness => InternalCalls.EnvState().Wetness;
        public static float LightningFlash => InternalCalls.EnvState().Lightning;

        public static SurfaceInfo Surface(Vector3 position) => new(InternalCalls.EnvSampleSurface(position));
        public static WaterInfo Water(Vector3 position) => new(InternalCalls.EnvSampleWater(position));
        /// <summary>A strike at a position: the flash now, the thunder after distance / 343 m/s.</summary>
        public static void Lightning(Vector3 position) => InternalCalls.EnvLightning(position);
    }

    /// <summary>A positional (or flat) sound. Dispose / Stop releases it; one-shots release themselves.</summary>
    public sealed class SoundEmitter : IDisposable
    {
        public uint Handle { get; private set; }
        private Vector3 _position;
        private float _volume, _pitch;

        internal SoundEmitter(uint handle, Vector3 position, float volume, float pitch) { Handle = handle; _position = position; _volume = volume; _pitch = pitch; }

        public bool IsPlaying => Handle != 0 && InternalCalls.AudioIsPlaying(Handle);
        public Vector3 Position { get => _position; set { _position = value; Push(); } }
        public float Volume { get => _volume; set { _volume = value; Push(); } }
        /// <summary>Playback speed (also changes the pitch).</summary>
        public float Pitch { get => _pitch; set { _pitch = value; Push(); } }

        private void Push() { if (Handle != 0) InternalCalls.AudioUpdate(Handle, _position, _volume, _pitch); }
        public void Stop() { if (Handle != 0) InternalCalls.AudioDestroy(Handle); Handle = 0; }
        public void Dispose() => Stop();
    }

    /// <summary>Spatial audio (.wav .mp3 .flac .ogg or built-in "mage://" sounds): emitters, buses, listener.</summary>
    public static class Audio
    {
        /// <summary>v1 API. position: world position for 3D sound, or null for flat playback. Returns a handle, 0 on failure.</summary>
        public static uint Play(string path, float volume = 1f, float pitch = 1f, bool loop = false, Vector3? position = null) =>
            InternalCalls.PlayAudio(path, volume, pitch, loop, position);

        public static void Stop(uint sound) => InternalCalls.StopAudio(sound);

        /// <summary>Plays a sound file or a built-in "mage://..." sound at a position (3D, occluded by walls).</summary>
        public static SoundEmitter? PlayAt(string file, Vector3 position, float volume = 1f, float pitch = 1f, bool loop = false,
                                           float minDistance = 2f, float maxDistance = 60f, AudioBus bus = AudioBus.Effects, bool outdoor = false)
        {
            int flags = (loop ? 1 : 0) | 2 | (outdoor ? 4 : 0) | 8;
            uint h = InternalCalls.AudioCreate(file, position, volume, pitch, flags, minDistance, maxDistance, (int)bus);
            return h == 0 ? null : new SoundEmitter(h, position, volume, pitch);
        }

        /// <summary>Plays a sound without position (music, interface).</summary>
        public static SoundEmitter? PlayFlat(string file, float volume = 1f, bool loop = false, AudioBus bus = AudioBus.Music)
        {
            uint h = InternalCalls.AudioCreate(file, default, volume, 1f, loop ? 1 : 0, 1f, 2f, (int)bus);
            return h == 0 ? null : new SoundEmitter(h, default, volume, 1f);
        }

        public static void SetBusVolume(AudioBus bus, float volume) => InternalCalls.AudioSetBus((int)bus, volume);
        /// <summary>Hear the world from the camera again (after Entity.MakeAudioListener).</summary>
        public static void ListenFromCamera() => InternalCalls.SetListener(InternalCalls.InvalidEntity);
    }
}
