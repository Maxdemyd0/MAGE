// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - real-time hardware path tracer (Vulkan, VK_KHR_ray_query on RT cores).
//
// Runs on its own headless Vulkan device next to the OpenGL renderer:
//   draw list -> BLAS per skinned mesh -> TLAS over per-mesh BLAS -> pathtrace.comp (GGX/Lambert, sun NEE, sky, emission)
//   -> temporal.comp (reprojection, unbounded accumulation while static)
//   -> atrous.comp x N (SVGF-style edge-aware denoise) -> composite.comp (ACES)
//   -> readback -> OpenGL texture displayed by the Renderer.
// Two frames are kept in flight and the CPU never blocks on the GPU: the image on screen is the
// most recently finished path traced frame (typically 1-2 frames behind the simulation).

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mage::vk { class Context; }

namespace mage {

class Camera;
class MeshLibrary;
class TextureLibrary;
struct DrawCommand;
struct LightingSettings;
struct EnvRenderSettings;

// Quality presets (MAGE_PT_PRESET=0..3, the Testbed combo, or PathTracerSettings::ApplyPreset).
enum class PathTracerPreset { Performance, Balanced, Quality, Ultra };

struct PathTracerSettings {
    // Sets only what differs between presets; Balanced is the default.
    void ApplyPreset(PathTracerPreset preset) {
        const int p = static_cast<int>(preset);
        renderScale = p == 0 ? 0.75f : 1.0f;
        maxBounces = p == 0 ? 3 : 6;
        lightSamples = p <= 1 ? 1 : p == 2 ? 2 : 4;
        samplesPerPixel = p == 3 ? 2 : 1;
        disocclusionSamples = p == 0 ? 1 : p == 1 ? 2 : 4;
        atrousIterations = p == 0 ? 5 : 6;
        emitterBounces = p <= 1 ? 2 : p == 2 ? 4 : 63;
    }

    // Light transport
    int maxBounces = 6;
    int samplesPerPixel = 1;
    int disocclusionSamples = 2;       // paths per pixel for surfaces that were hidden last frame
    float renderScale = 1.0f;          // fraction of the output resolution that is traced
    bool dynamicResolution = false;    // lower the traced resolution (down to minRenderScale) while the GPU time exceeds targetGpuMs
    float targetGpuMs = 13.0f;         // path tracer GPU time that still leaves room for 60 traced frames per second
    float minRenderScale = 0.5f;
    bool lightSampling = true;         // next-event estimation of emissive surfaces (+ MIS)
    bool spatialLightSelection = true; // pick emitters by power / distance / orientation (many-light scenes); false: by power only
    int lightSamples = 1;              // emitter samples per shading point with spatial selection (1..8; the cost grows with it)
    int emitterBounces = 2;            // emitter next-event estimation only at the first N path vertices (later hits count in full via BSDF sampling)
    float fireflyClamp = 64.0f;        // max luminance of an indirect sample (radiance units)

    // Denoiser
    bool accumulate = true;            // temporal accumulation (converges while static)
    int maxHistory = 4096;             // frames of accumulation while the scene is static
    float movingMinAlpha = 0.035f;     // history blend while moving (lower = smoother, more ghosting)
    bool denoise = true;
    int atrousIterations = 6;
    float colorSigma = 8.0f;           // luminance edge-stopping strength of the denoiser
    float staticTolerance = 0.002f;    // movement (m) below which the scene still counts as static

    // Sun & atmosphere (physically based; units: km, 1/km)
    float sunAngularDiameterDeg = 0.545f; // the real sun: ~0.53 deg
    float sunIntensity = 1.0f;            // scales the top-of-atmosphere solar irradiance
    float rayleighScale = 1.0f;           // air density
    float hazeDensity = 30.0f;            // aerosol (Mie) density multiplier; 30 ~ typical clear day (turbidity ~3, AOD ~0.15)
    float mieAnisotropy = 0.8f;
    float ozoneScale = 1.0f;
    float groundAlbedo = 0.3f;
    float groundAltitudeKm = 0.05f;
    bool aerialPerspective = true;
    float nightSkyLuminance = 0.05f;      // cd/m^2 (moonlit sky); 0 = pitch black

    // Camera
    bool autoExposure = true;
    float exposureCompensation = 0.5f;    // EV (auto exposure); +0.5 like a photographer on bright scenes
    float manualEV100 = 14.0f;            // EV100 (manual exposure)
    float bloomIntensity = 0.04f;
    bool depthOfField = false;
    float fStop = 2.8f;
    float focusDistance = 0.0f;           // m; 0 = autofocus on the camera target
};

struct PathTracerStats {
    bool available = false;
    std::string device;
    std::string error;
    uint32_t width = 0, height = 0;
    float renderScale = 1.0f;          // traced / output resolution actually in use (dynamic resolution changes it)
    uint32_t instances = 0;
    uint32_t staticFrames = 0;         // consecutive traced frames with an unchanged scene + camera
    uint64_t cameraChanges = 0;        // accumulation restarts caused by camera movement
    uint64_t sceneChanges = 0;         // ... by instances / materials / lights changing
    // Frames that were not "still", by reason (a frame can count under several), and full history drops.
    enum Change { kChangeCamera, kChangeInstanceCount, kChangeObjectMoved, kChangeMaterial, kChangeSun, kChangeSettings, kChangeWeather, kChangeKinds };
    uint64_t stillBreaks[kChangeKinds] = {};
    uint64_t hardResets = 0;
    float motionMs = 0.0f;             // CPU time of matching instances to the previous frame (motion vectors)
    uint64_t framesCompleted = 0;      // path traced frames handed to OpenGL
    double tracedFps = 0.0;            // completed path traced frames per second
    double gpuMs = 0.0;                // GPU execution time of the last frame (timestamps)
    struct PassTimes {                 // GPU time per stage of the last finished frame (ms)
        double skinnedBlasMs = 0, tlasMs = 0, traceMs = 0, temporalMs = 0, atrousMs = 0, compositeMs = 0, otherMs = 0;
    } passes;
    double latencyMs = 0.0;            // submit -> result available on the CPU
    double uploadMs = 0.0;             // readback -> OpenGL texture
    uint32_t lights = 0;               // emissive instances sampled by next-event estimation
    float ev100 = 0.0f;                // current camera exposure
    float sceneLuminance = 0.0f;       // metered average luminance (cd/m^2)
};

// Radiance unit -> luminance (cd/m^2). The solar irradiance in the atmosphere model is
// normalised; this maps it so that a sunlit scene meters at a realistic EV100 of ~14-15.
inline constexpr float kRadianceToLuminance = 25000.0f;

class MAGE_API PathTracer {
public:
    PathTracer();
    ~PathTracer();
    PathTracer(const PathTracer&) = delete;
    PathTracer& operator=(const PathTracer&) = delete;

    // Builds acceleration structures for every mesh. Meshes and textures added later are picked up
    // automatically; both libraries must outlive the path tracer.
    // 'shared' (optional): the Vulkan device owned by the Renderer, shared with the raster backend. It must
    // have been created with ray queries; null = the path tracer creates and owns its own device.
    bool Init(const std::filesystem::path& shaderDirectory, const MeshLibrary& meshes, const TextureLibrary& textures,
              vk::Context* shared = nullptr);
    void Shutdown();
    bool Available() const;

    // Queues a path traced frame of the draw list (if a frame slot is free) and returns an OpenGL
    // texture (GL_RGBA8, display-ready) holding the newest finished frame, or 0 if none is ready yet.
    uint32_t Render(const std::vector<DrawCommand>& commands, const Camera& camera, const LightingSettings& lighting,
                    int outputWidth, int outputHeight);
    void ResetAccumulation();
    // Vulkan display: keep the newest finished frame in CPU memory instead of an OpenGL texture (Render then returns 1
    // once a frame exists). LatestFrame gives RGBA8 pixels (rows bottom-up), their size and a sequence number.
    void SetCpuOutput(bool enabled);
    bool LatestFrame(const uint8_t*& rgba, uint32_t& width, uint32_t& height, uint64_t& sequence) const;
    // Weather for the next frames (wet / snowy materials, overcast sky, lightning); null = none.
    void SetEnvironment(const EnvRenderSettings* environment);

    PathTracerSettings settings;
    const PathTracerStats& Stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace mage
