// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
using System;
using System.Runtime.InteropServices;

namespace Mage.Interop
{
    // ---------------------------------------------------------------------------------------
    //  C++ <-> C# ABI. Mirrors src/scripting/InteropTypes.h EXACTLY (order, types, sizes).
    // ---------------------------------------------------------------------------------------

    /// <summary>Mirrors <c>mage::interop::NRaycastHit</c> (32 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeRaycastHit
    {
        public Vector3 Point;
        public Vector3 Normal;
        public float Distance;
        public uint Entity;
    }

    /// <summary>Mirrors <c>mage::interop::NVehicleState</c> (20 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeVehicleState
    {
        public float SpeedKmh;
        public float ForwardSpeed;
        public float EngineRPM;
        public int Gear;
        public int WheelsInContact;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct NativeCharacterState
    {
        public Vector3 Velocity;
        public Vector3 GroundNormal;
        public float LandingSpeed;
        public float ImpactSpeed;
        public uint ImpactEntity;
        public int Flags;
    }

    /// <summary>Mirrors <c>mage::interop::NEnvState</c> (72 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeEnvState
    {
        public float TimeOfDay;
        public int DayOfYear;
        public Vector3 SunDirection;
        public int Weather, TargetWeather;
        public float Rain, Snow;
        public Vector3 Wind;
        public float Temperature, Humidity, Visibility;
        public float Wetness;
        public float Lightning;
        public float TimeScale;
    }

    /// <summary>Mirrors <c>mage::interop::NSurfaceSample</c> (32 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeSurfaceSample
    {
        public int Valid, Exposed;
        public float Wetness, Puddle, Snow, Temperature, Friction;
        public int Material;
    }

    /// <summary>Mirrors <c>mage::interop::NWaterSample</c> (24 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct NativeWaterSample
    {
        public int Inside;
        public float SurfaceHeight, Depth;
        public Vector3 Normal;
    }

    /// <summary>Native engine functions handed to C# by ScriptHost.cpp.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct NativeBindings
    {
        public uint StructSize;
        public uint Version;
        public delegate* unmanaged<int, byte*, void> Log;
        public delegate* unmanaged<uint, Vector3*, Quaternion*, void> GetEntityTransform;
        public delegate* unmanaged<uint, Vector3*, Quaternion*, void> SetEntityTransform;
        public delegate* unmanaged<uint, float, float, float, float, void> ApplyVehicleInput;
        public delegate* unmanaged<uint, NativeVehicleState*, int> GetVehicleState;
        public delegate* unmanaged<Vector3*, Vector3*, float, uint, NativeRaycastHit*, int> RaycastWorld;
        public delegate* unmanaged<byte*, Vector3*, Quaternion*, Vector3*, int, uint> SpawnEntity;
        public delegate* unmanaged<uint, void> DestroyEntity;
        public delegate* unmanaged<int, int> IsKeyDown;
        public delegate* unmanaged<int, int> IsKeyPressed;
        public delegate* unmanaged<uint, int> EntityExists;
        public delegate* unmanaged<byte*, Vector3*, Quaternion*, Vector3*, int, uint> SpawnModel;
        public delegate* unmanaged<uint, int, byte*, int> SetEntityTexture;
        public delegate* unmanaged<byte*, float, float, int, Vector3*, uint> PlayAudio;
        public delegate* unmanaged<uint, void> StopAudio;
        public delegate* unmanaged<byte*, float, int> LoadFont;
        public delegate* unmanaged<byte*, float, float, float, uint, int, void> DrawLabel;
        public delegate* unmanaged<uint, byte*, float, int, float, int> PlayAnimation;
        public delegate* unmanaged<uint, void> StopAnimation;
        public delegate* unmanaged<uint, byte*, int> LoadAnimations;
        public delegate* unmanaged<uint, float*, float*, int> AnimationState;
        public delegate* unmanaged<uint, float, int, void> SetAnimation;
        public delegate* unmanaged<uint, byte*, Vector3*, Quaternion*, int> BonePosition;
        public delegate* unmanaged<uint, Vector3*, int, void> SetCharacterMove;
        public delegate* unmanaged<uint, NativeCharacterState*, int> GetCharacterState;
        public delegate* unmanaged<uint, int, Vector3*, int> SetCharacterEnabled;
        public delegate* unmanaged<uint, float, float, int, void> SetCharacterOptions;
        public delegate* unmanaged<uint, Vector3*, float, void> KnockDown;
        public delegate* unmanaged<Vector3*, Vector3*, uint> GetCamera;
        public delegate* unmanaged<uint, void> SetCameraTarget;
        public delegate* unmanaged<uint, Vector3*, float, float, int> NavMoveTo;
        public delegate* unmanaged<uint, void> NavStop;
        public delegate* unmanaged<uint, int> NavStatus;
        public delegate* unmanaged<Vector3*, Vector3*, Vector3*, int, int*, int> NavFindPath;
        public delegate* unmanaged<Vector3*, float, Vector3*, int> NavRandomPoint;
        public delegate* unmanaged<Vector3*, Vector3*, int> NavNearestPoint;
        public delegate* unmanaged<uint, byte*, int> AttachScript;
        public delegate* unmanaged<NativeEnvState*, void> EnvGetState;
        public delegate* unmanaged<float, void> EnvSetTime;
        public delegate* unmanaged<float, void> EnvSetTimeScale;
        public delegate* unmanaged<int, float, void> EnvSetWeather;
        public delegate* unmanaged<Vector3*, NativeSurfaceSample*, void> EnvSampleSurface;
        public delegate* unmanaged<Vector3*, NativeWaterSample*, void> EnvSampleWater;
        public delegate* unmanaged<Vector3*, void> EnvLightning;
        public delegate* unmanaged<byte*, Vector3*, float, float, int, float, float, int, uint> AudioCreate;
        public delegate* unmanaged<uint, Vector3*, float, float, void> AudioUpdate;
        public delegate* unmanaged<uint, void> AudioDestroy;
        public delegate* unmanaged<uint, int> AudioIsPlaying;
        public delegate* unmanaged<int, float, void> AudioSetBus;
        public delegate* unmanaged<uint, byte*, int> SetSurface;
        public delegate* unmanaged<uint, byte*, float, float, int, int> AttachSound;
        public delegate* unmanaged<uint, void> SetListener;
        public delegate* unmanaged<uint, int, int> Crouch;
        public delegate* unmanaged<int, float*, float*, void> GetGamepadStick;
        public delegate* unmanaged<int, int, int> IsGamepadButton;
        public delegate* unmanaged<uint, Vector3*, int> ApplyImpulse;
        public delegate* unmanaged<float, float> CameraFov;
        public delegate* unmanaged<uint, uint*, int> DriverState;
    }

    /// <summary>Managed lifecycle entry points that C# hands back to the engine.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct ManagedCallbacks
    {
        public delegate* unmanaged<uint, byte*, int> CreateScript;
        public delegate* unmanaged<uint, void> DestroyScript;
        public delegate* unmanaged<float, void> OnUpdate;
        public delegate* unmanaged<float, void> OnFixedUpdate;
        public delegate* unmanaged<void> Shutdown;
        public delegate* unmanaged<uint, uint, float, void> OnCollisionEnter;
        public delegate* unmanaged<uint, byte*, void> OnAnimationMarker;
    }

    /// <summary>
    /// Thin, allocation-free wrappers over the native function pointers.
    /// Everything in Mage.Core goes through here; game code uses the friendly APIs instead.
    /// </summary>
    internal static unsafe class InternalCalls
    {
        public const uint InteropVersion = 7;
        public const uint InvalidEntity = 0xFFFFFFFF;

        private static NativeBindings s_native;
        public static bool IsBound { get; private set; }

        internal static void Bind(in NativeBindings bindings)
        {
            s_native = bindings;
            IsBound = true;
        }

        internal static void Unbind()
        {
            IsBound = false;
            s_native = default;
        }

        public static void Log(int level, string message)
        {
            if (!IsBound) { Console.WriteLine(message); return; }
            int max = System.Text.Encoding.UTF8.GetMaxByteCount(message.Length) + 1;
            if (max <= 1024)
            {
                byte* buffer = stackalloc byte[max];
                WriteUtf8(message, buffer, max);
                s_native.Log(level, buffer);
            }
            else
            {
                IntPtr ptr = Marshal.StringToCoTaskMemUTF8(message);
                try { s_native.Log(level, (byte*)ptr); }
                finally { Marshal.FreeCoTaskMem(ptr); }
            }
        }

        public static void GetEntityTransform(uint entity, out Vector3 position, out Quaternion rotation)
        {
            Vector3 p = default;
            Quaternion r = Quaternion.Identity;
            s_native.GetEntityTransform(entity, &p, &r);
            position = p;
            rotation = r;
        }

        public static void SetEntityTransform(uint entity, Vector3 position, Quaternion rotation) =>
            s_native.SetEntityTransform(entity, &position, &rotation);

        public static void ApplyVehicleInput(uint entity, float throttle, float steering, float brake, float handBrake) =>
            s_native.ApplyVehicleInput(entity, throttle, steering, brake, handBrake);

        public static bool GetVehicleState(uint entity, out NativeVehicleState state)
        {
            NativeVehicleState s = default;
            bool ok = s_native.GetVehicleState(entity, &s) != 0;
            state = s;
            return ok;
        }

        public static bool RaycastWorld(Vector3 origin, Vector3 direction, float maxDistance, uint ignoreEntity, out NativeRaycastHit hit)
        {
            NativeRaycastHit h = default;
            bool ok = s_native.RaycastWorld(&origin, &direction, maxDistance, ignoreEntity, &h) != 0;
            hit = h;
            return ok;
        }

        public static uint SpawnEntity(string mesh, Vector3 position, Quaternion rotation, Vector3 scale, bool dynamic)
        {
            IntPtr name = Marshal.StringToCoTaskMemUTF8(mesh);
            try { return s_native.SpawnEntity((byte*)name, &position, &rotation, &scale, dynamic ? 1 : 0); }
            finally { Marshal.FreeCoTaskMem(name); }
        }

        // UTF-8 copy of a string that lives for one native call.
        private readonly ref struct Utf8
        {
            private readonly IntPtr _ptr;
            public Utf8(string text) { _ptr = Marshal.StringToCoTaskMemUTF8(text); }
            public byte* Ptr => (byte*)_ptr;
            public void Dispose() => Marshal.FreeCoTaskMem(_ptr);
        }

        public static uint SpawnModel(string path, Vector3 position, Quaternion rotation, Vector3 scale, int physics)
        {
            using var p = new Utf8(path);
            return s_native.SpawnModel(p.Ptr, &position, &rotation, &scale, physics);
        }

        public static bool SetEntityTexture(uint entity, int slot, string path)
        {
            using var p = new Utf8(path);
            return s_native.SetEntityTexture(entity, slot, p.Ptr) != 0;
        }

        public static uint PlayAudio(string path, float volume, float pitch, bool loop, Vector3? position)
        {
            using var p = new Utf8(path);
            Vector3 pos = position ?? default;
            return s_native.PlayAudio(p.Ptr, volume, pitch, loop ? 1 : 0, position.HasValue ? &pos : null);
        }

        public static void StopAudio(uint sound) => s_native.StopAudio(sound);

        public static bool PlayAnimation(uint entity, string clip, float fade, bool loop, float speed)
        {
            using var c = new Utf8(clip);
            return s_native.PlayAnimation(entity, c.Ptr, fade, loop ? 1 : 0, speed) != 0;
        }

        public static void StopAnimation(uint entity) => s_native.StopAnimation(entity);

        public static int LoadAnimations(uint entity, string path)
        {
            using var p = new Utf8(path);
            return s_native.LoadAnimations(entity, p.Ptr);
        }

        public static int AnimationState(uint entity, out float time, out float duration)
        {
            float t = 0f, d = 0f;
            int state = s_native.AnimationState(entity, &t, &d);
            time = t;
            duration = d;
            return state;
        }

        public static void SetAnimation(uint entity, float speed, bool inPlace) => s_native.SetAnimation(entity, speed, inPlace ? 1 : 0);

        public static bool BonePosition(uint entity, string bone, out Vector3 position, out Quaternion rotation)
        {
            using var b = new Utf8(bone);
            Vector3 p = default;
            Quaternion q = default;
            bool ok = s_native.BonePosition(entity, b.Ptr, &p, &q) != 0;
            position = p;
            rotation = q;
            return ok;
        }

        public static void SetCharacterMove(uint entity, Vector3 velocity, bool jump) => s_native.SetCharacterMove(entity, &velocity, jump ? 1 : 0);

        public static bool GetCharacterState(uint entity, out NativeCharacterState state)
        {
            NativeCharacterState s = default;
            bool ok = s_native.GetCharacterState(entity, &s) != 0;
            state = s;
            return ok;
        }

        public static bool SetCharacterEnabled(uint entity, bool enabled, Vector3 position) => s_native.SetCharacterEnabled(entity, enabled ? 1 : 0, &position) != 0;
        public static void SetCharacterOptions(uint entity, float jumpSpeed, float knockdownSpeed, int autoAnimate) => s_native.SetCharacterOptions(entity, jumpSpeed, knockdownSpeed, autoAnimate);
        public static void KnockDown(uint entity, Vector3 velocity, float seconds) => s_native.KnockDown(entity, &velocity, seconds);

        public static uint GetCamera(out Vector3 position, out Vector3 forward)
        {
            Vector3 p = default, f = default;
            uint target = s_native.GetCamera(&p, &f);
            position = p;
            forward = f;
            return target;
        }

        public static void SetCameraTarget(uint entity) => s_native.SetCameraTarget(entity);

        public static bool NavMoveTo(uint entity, Vector3 target, float speed, float stopDistance) => s_native.NavMoveTo(entity, &target, speed, stopDistance) != 0;
        public static void NavStop(uint entity) => s_native.NavStop(entity);
        public static int NavStatus(uint entity) => s_native.NavStatus(entity);

        public static int NavFindPath(Vector3 from, Vector3 to, Vector3[] points, out int result)
        {
            int r = 0;
            fixed (Vector3* p = points)
            {
                int n = s_native.NavFindPath(&from, &to, p, points.Length, &r);
                result = r;
                return n;
            }
        }

        public static bool NavRandomPoint(Vector3 center, float radius, out Vector3 point)
        {
            Vector3 p = default;
            bool ok = s_native.NavRandomPoint(&center, radius, &p) != 0;
            point = p;
            return ok;
        }

        public static bool NavNearestPoint(Vector3 near, out Vector3 point)
        {
            Vector3 p = default;
            bool ok = s_native.NavNearestPoint(&near, &p) != 0;
            point = p;
            return ok;
        }

        public static bool AttachScript(uint entity, string className)
        {
            using var c = new Utf8(className);
            return s_native.AttachScript(entity, c.Ptr) != 0;
        }

        public static NativeEnvState EnvState()
        {
            NativeEnvState s = default;
            s_native.EnvGetState(&s);
            return s;
        }
        public static void EnvSetTime(float hours) => s_native.EnvSetTime(hours);
        public static void EnvSetTimeScale(float scale) => s_native.EnvSetTimeScale(scale);
        public static void EnvSetWeather(int type, float seconds) => s_native.EnvSetWeather(type, seconds);
        public static NativeSurfaceSample EnvSampleSurface(Vector3 p)
        {
            NativeSurfaceSample s = default;
            s_native.EnvSampleSurface(&p, &s);
            return s;
        }
        public static NativeWaterSample EnvSampleWater(Vector3 p)
        {
            NativeWaterSample s = default;
            s_native.EnvSampleWater(&p, &s);
            return s;
        }
        public static void EnvLightning(Vector3 p) => s_native.EnvLightning(&p);
        public static uint AudioCreate(string file, Vector3 position, float volume, float pitch, int flags, float minDistance, float maxDistance, int bus)
        {
            using var f = new Utf8(file);
            return s_native.AudioCreate(f.Ptr, &position, volume, pitch, flags, minDistance, maxDistance, bus);
        }
        public static void AudioUpdate(uint emitter, Vector3 position, float volume, float pitch) => s_native.AudioUpdate(emitter, &position, volume, pitch);
        public static void AudioDestroy(uint emitter) => s_native.AudioDestroy(emitter);
        public static bool AudioIsPlaying(uint emitter) => s_native.AudioIsPlaying(emitter) != 0;
        public static void AudioSetBus(int bus, float volume) => s_native.AudioSetBus(bus, volume);
        public static bool SetSurface(uint entity, string material)
        {
            using var m = new Utf8(material);
            return s_native.SetSurface(entity, m.Ptr) != 0;
        }
        public static bool AttachSound(uint entity, string file, float volume, float range, bool loop)
        {
            using var f = new Utf8(file);
            return s_native.AttachSound(entity, f.Ptr, volume, range, loop ? 1 : 0) != 0;
        }
        public static bool Crouch(uint entity, int request) => s_native.Crouch(entity, request) != 0;

        public static (float X, float Y) GetGamepadStick(bool right)
        {
            float x, y;
            s_native.GetGamepadStick(right ? 1 : 0, &x, &y);
            return (x, y);
        }

        public static bool IsGamepadButton(int button, bool pressed) => s_native.IsGamepadButton(button, pressed ? 1 : 0) != 0;
        public static bool ApplyImpulse(uint entity, Vector3 impulse) => s_native.ApplyImpulse(entity, &impulse) != 0;
        public static float CameraFov(float degrees) => s_native.CameraFov(degrees);

        public static (DriverPhase Phase, uint Vehicle) DriverState(uint character)
        {
            uint vehicle;
            int phase = s_native.DriverState(character, &vehicle);
            return ((DriverPhase)phase, vehicle);
        }

        public static void SetListener(uint entity) => s_native.SetListener(entity);

        public static int LoadFont(string path, float size)
        {
            using var p = new Utf8(path);
            return s_native.LoadFont(p.Ptr, size);
        }

        public static void DrawLabel(string text, float x, float y, float size, uint rgba, int font)
        {
            using var t = new Utf8(text);
            s_native.DrawLabel(t.Ptr, x, y, size, rgba, font);
        }

        public static void DestroyEntity(uint entity) => s_native.DestroyEntity(entity);
        public static bool IsKeyDown(int key) => s_native.IsKeyDown(key) != 0;
        public static bool IsKeyPressed(int key) => s_native.IsKeyPressed(key) != 0;
        public static bool EntityExists(uint entity) => s_native.EntityExists(entity) != 0;

        // capacity must be >= Encoding.UTF8.GetMaxByteCount(text.Length) + 1.
        private static void WriteUtf8(string text, byte* buffer, int capacity)
        {
            fixed (char* chars = text)
            {
                int written = System.Text.Encoding.UTF8.GetBytes(chars, text.Length, buffer, capacity - 1);
                buffer[written] = 0;
            }
        }
    }
}
