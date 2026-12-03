// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - spatial audio engine on miniaudio's node graph.
//
//   emitter (ma_sound: decoded / streamed / async, resampled for pitch + Doppler)
//     -> voice node (distance + cone gain, occlusion low-pass, air absorption,
//                    binaural HRTF (headphones) or pairwise panning (speakers), reverb send)
//        |- dry  -> bus group (Music, Effects, Ambience, Voice, UI, Vehicles, Footsteps)
//        '- send -> reverb node (Freeverb + pre-delay, parameters blended from acoustic zones)
//   buses + reverb -> master low-pass (underwater / muffling) -> device or null sink or offline pull
//
// The main thread only writes atomics and starts / stops sounds; all mixing happens on the audio
// thread. Emitters beyond the voice budget, or too quiet to hear, are virtualized: their sound is
// released and a virtual play cursor keeps running, so they resume at the right sample.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace mage {

using SoundHandle = uint32_t;   // 0 = invalid (emitter handles and one-shot sound handles share this space)
using EmitterHandle = uint32_t; // 0 = invalid
using ZoneHandle = uint32_t;    // 0 = invalid

enum class AudioBus : uint8_t { Music, Effects, Ambience, Voice, UI, Vehicles, Footsteps, Count };
MAGE_API const char* AudioBusName(AudioBus bus);

enum class AudioOutput : uint8_t {
    Device,   // the default playback device
    Null,     // real-time mixing without an audible device (automated runs)
    Offline   // nothing mixes until RenderOffline() is called (tests)
};

enum class SpatialMode : uint8_t { Auto, Binaural, Speakers }; // Auto: binaural on stereo output

enum class Attenuation : uint8_t { None, Inverse, Linear, Exponential, Custom };

struct AttenuationCurve {
    Attenuation model = Attenuation::Inverse;
    float minDistance = 1.5f;      // full volume inside
    float maxDistance = 80.0f;     // silent (Linear / Custom) or clamped (Inverse / Exponential) beyond
    float rolloff = 1.0f;
    std::vector<glm::vec2> points; // Custom: (distance, gain), sorted by distance
};

struct SoundCone {               // directional emitters (loudspeakers, engines)
    float innerAngleDeg = 360.0f;  // full volume inside
    float outerAngleDeg = 360.0f;  // outerGain outside, interpolated between
    float outerGain = 1.0f;
    float outerLowpassHz = 20000.0f; // behind the source it also sounds duller
};

struct ReverbParams {
    float roomSize = 0.35f;        // 0..1
    float damping = 0.5f;          // 0..1 high-frequency absorption of the walls
    float wet = 0.12f;             // send level of the room
    float width = 1.0f;
    float preDelayMs = 8.0f;
    float outdoorGain = 1.0f;      // gain of emitters marked 'outdoor' while the listener is in this zone
    float outdoorLowpassHz = 20000.0f;
};
MAGE_API ReverbParams ReverbPreset(const std::string& name); // outdoor, street, room, hall, garage, tunnel, underwater
MAGE_API ReverbParams LerpReverb(const ReverbParams& a, const ReverbParams& b, float t);

struct EmitterDesc {
    std::string file;              // path, or "mage://..." for the built-in sound bank
    AudioBus bus = AudioBus::Effects;
    float volume = 1.0f;
    float pitch = 1.0f;            // playback speed (also changes pitch)
    bool loop = false;
    uint64_t loopStartFrame = 0, loopEndFrame = 0; // sample-accurate loop region (end 0 = file end)
    bool spatial = true;           // false: plays flat (music, UI)
    bool autoPlay = true;
    bool stream = false;           // force streaming (large files stream automatically)
    bool async = true;             // decode on the resource manager's threads
    bool occlusion = true;         // trace geometry between source and listener
    bool outdoor = false;          // gets the listener zone's outdoorGain (rain, wind, city)
    bool destroyWhenDone = false;  // one-shots
    int priority = 128;            // higher wins the voice budget
    float startDelay = 0.0f;       // seconds, sample accurate (thunder)
    float fadeIn = 0.0f;           // seconds
    float reverbSend = 1.0f;
    float dopplerScale = 1.0f;
    float spread = 0.0f;           // 0 point .. 1 enveloping (area / ambience emitters)
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    glm::vec3 forward{0.0f, 0.0f, 1.0f};
    glm::vec3 areaHalfExtents{0.0f}; // > 0: box emitter (sound comes from its closest point)
    AttenuationCurve attenuation;
    SoundCone cone;
};

struct AcousticZoneDesc {
    std::string name;
    glm::vec3 min{0.0f}, max{0.0f};
    ReverbParams reverb;
    float fade = 2.0f;             // metres of blending at the edges
    int priority = 0;              // inner zones win over outer ones
    bool indoor = true;
};

struct OcclusionResult {
    float gain = 1.0f;             // transmitted fraction (1 = clear line of sight)
    float lowpassHz = 20000.0f;
};
// Called by the engine for a few emitters per frame (main thread).
using OcclusionQuery = std::function<OcclusionResult(const glm::vec3& listener, const glm::vec3& source)>;

struct AudioStats {
    bool ready = false;
    bool binaural = false;
    uint32_t sampleRate = 0, channels = 0;
    uint32_t emitters = 0, realVoices = 0, virtualVoices = 0, streaming = 0, pendingLoads = 0;
    uint32_t occlusionQueries = 0;  // last frame
    uint64_t virtualizations = 0, devirtualizations = 0;
    uint32_t zones = 0;
    std::string zone;               // strongest zone around the listener
    float mixMs = 0.0f;             // average audio-thread mix time per callback
    float mixPeakMs = 0.0f;
    float periodMs = 0.0f;          // callback period (budget)
    uint64_t callbacks = 0, lateCallbacks = 0; // mix took longer than the period (dropout risk)
    float limiterReductionDb = 0.0f;  // deepest master limiter gain reduction since the last Stats() call
    uint64_t clippedSamples = 0;      // output samples above full scale (the limiter keeps this at 0)
};

// ---- Pure math (shared with tests) -------------------------------------------------------------
MAGE_API float EvaluateAttenuation(const AttenuationCurve& curve, float distance);
MAGE_API float EvaluateCone(const SoundCone& cone, const glm::vec3& emitterForward, const glm::vec3& toListener, float* lowpassHz = nullptr);
// Pitch factor of a moving source heard by a moving listener (c = speed of sound).
MAGE_API float DopplerFactor(const glm::vec3& listener, const glm::vec3& listenerVelocity, const glm::vec3& source,
                             const glm::vec3& sourceVelocity, float speedOfSound = 343.0f, float scale = 1.0f);
// Brown-Duda spherical head: interaural delays (seconds) and head-shadow alpha per ear for a direction
// in listener space (x right, y up, -z forward). alpha 2 = +6 dB boost, 0.1 = deep shadow.
struct BinauralCues { float delayLeft, delayRight, alphaLeft, alphaRight; float azimuth, elevation; };
MAGE_API BinauralCues ComputeBinauralCues(const glm::vec3& directionListenerSpace, float headRadius = 0.0875f);

class MAGE_API AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool Init(AudioOutput output, uint32_t sampleRate = 48000, uint32_t channels = 0 /*device default*/);
    bool Init(bool silent) { return Init(silent ? AudioOutput::Null : AudioOutput::Device); } // v1 compatibility
    void Shutdown();
    bool Ready() const;
    static bool Validate(const std::filesystem::path& file, std::string& error);

    // Resources. Files are reference counted by the resource manager; Preload decodes in the background.
    void SetAssetDirectory(const std::filesystem::path& dir); // relative paths resolve against it
    bool Preload(const std::string& file);
    void Unload(const std::string& file);
    // Registers PCM (mono or stereo float) under a name usable as EmitterDesc::file. The engine keeps a copy.
    bool RegisterSound(const std::string& name, std::vector<float> samples, uint32_t channels, uint32_t sampleRate);
    bool HasSound(const std::string& name) const;
    float SoundLength(const std::string& name) const; // seconds, 0 if unknown
    uint64_t StreamThresholdBytes = 2u * 1024u * 1024u; // larger files stream from disk

    // Emitters.
    EmitterHandle CreateEmitter(const EmitterDesc& desc);
    void DestroyEmitter(EmitterHandle emitter);
    bool IsValid(EmitterHandle emitter) const;
    void PlayEmitter(EmitterHandle emitter);
    void StopEmitter(EmitterHandle emitter);       // keeps the emitter (Play restarts it)
    void SetEmitterPaused(EmitterHandle emitter, bool paused);
    bool IsPlaying(EmitterHandle emitter) const;   // true while virtual, too
    bool IsVirtual(EmitterHandle emitter) const;
    void SetEmitterTransform(EmitterHandle emitter, const glm::vec3& position, const glm::vec3& forward);
    void SetEmitterVelocity(EmitterHandle emitter, const glm::vec3& velocity);
    void SetEmitterVolume(EmitterHandle emitter, float volume);
    void SetEmitterPitch(EmitterHandle emitter, float pitch);
    void SetEmitterLowpass(EmitterHandle emitter, float hz);   // extra filtering (e.g. engine load)
    void SetEmitterArea(EmitterHandle emitter, const glm::vec3& halfExtents);
    EmitterDesc* EditEmitter(EmitterHandle emitter);           // other fields; applied on the next Update
    float EmitterAudibility(EmitterHandle emitter) const;      // last computed gain (0..)
    float EmitterTime(EmitterHandle emitter) const;            // seconds played (follows virtual cursors)
    std::vector<EmitterHandle> Emitters() const;

    // v1 convenience: one-shot / looping sound, destroyed when it ends.
    SoundHandle Play(const std::filesystem::path& file, float volume = 1.0f, float pitch = 1.0f, bool loop = false,
                     const glm::vec3* position = nullptr);
    void Stop(SoundHandle sound) { DestroyEmitter(sound); }
    size_t ActiveCount() const;

    // Listener.
    void SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up, const glm::vec3& velocity);
    glm::vec3 ListenerPosition() const;

    // Mixing.
    void SetMasterVolume(float volume);
    void SetBusVolume(AudioBus bus, float volume);
    float BusVolume(AudioBus bus) const;
    void SetBusMuted(AudioBus bus, bool muted);
    void SetMasterLowpass(float hz);               // 20000 = off (underwater ~700)
    void SetSpatialMode(SpatialMode mode);
    bool Binaural() const;
    uint32_t maxRealVoices = 48;
    float virtualizeBelowGain = 0.0008f;           // ~ -62 dB
    float speedOfSound = 343.0f;
    int occlusionQueriesPerFrame = 12;

    // Acoustic zones (indoor rooms, tunnels, streets). The listener's zone sets the reverb.
    ZoneHandle AddZone(const AcousticZoneDesc& zone);
    void UpdateZone(ZoneHandle zone, const AcousticZoneDesc& desc);
    void RemoveZone(ZoneHandle zone);
    std::vector<std::pair<ZoneHandle, AcousticZoneDesc>> Zones() const;
    ReverbParams outdoorReverb = ReverbPreset("outdoor"); // used outside every zone
    ReverbParams CurrentReverb() const;
    bool ListenerIndoor() const;
    void SetOcclusionQuery(OcclusionQuery query);

    // Once per frame on the main thread: listener-relative gains, Doppler, occlusion, virtualization.
    void Update(float dt);
    void Update(const glm::vec3& listener, const glm::vec3& forward); // v1 compatibility

    // Offline output only: mixes 'frames' frames into 'out' (interleaved, channels() wide).
    bool RenderOffline(float* out, uint32_t frames);
    uint32_t SampleRate() const;
    uint32_t Channels() const;
    uint64_t TimeFrames() const;                   // engine clock in output frames

    AudioStats Stats() const;

    // Debug: emitters as (position, audibility, virtual) for visualization.
    struct DebugEmitter { glm::vec3 position; float audibility; float occlusion; bool real; bool spatial; std::string file; };
    std::vector<DebugEmitter> DebugEmitters() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace mage
