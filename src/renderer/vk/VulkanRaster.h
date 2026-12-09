// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - native Vulkan raster renderer (Milestone 3, workstream 2).
//
// Runs next to the OpenGL renderer until parity is verified. Shares the Vulkan device with the path tracer.
//   * GPU memory through VMA, async staging uploads (no CPU wait), descriptor allocator, persisted pipeline cache
//   * a render graph (rg::RenderGraph) derives barriers and drops dead passes
//   * every frame: instances are sorted per draw, a compute pass frustum-culls them into per-draw ranges and
//     writes the indirect draw commands, the scene is drawn with vkCmdDrawIndexedIndirect into an RGBA16F
//     target (sun + hemispheric PBR, fog, procedural sky), then a tonemap pass writes the 8-bit output
//   * targets: an off-screen RGBA8 image with readback (tests, screenshots, editor viewport) or a swapchain

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct GLFWwindow;

namespace mage::vk { class Context; }
namespace mage::envgeo { struct VegetationMeshes; }

namespace mage {

class Camera;
class MeshLibrary;
class TextureLibrary;
struct DrawCommand;
struct LightingSettings;
struct EnvRenderSettings;

// A local light (point or spot) for the Vulkan renderer: clustered shading, optional shadow map for spots.
struct LocalLight {
    float position[3] = {0, 0, 0};
    float radius = 10.0f;            // influence range in metres (the intensity falls to zero there)
    float color[3] = {1, 1, 1};
    float intensity = 10.0f;         // multiplies the colour; falls off with the inverse square of the distance
    bool spot = false;
    float direction[3] = {0, -1, 0}; // spot: where it points
    float innerAngle = 0.35f, outerAngle = 0.6f; // spot cone half angles in radians
    bool castShadow = false;         // spots only; the strongest MaxShadowLights spots in view get a shadow map
};

// A projected material decal (road paint, stains, posters). 'transform' (column-major) places the unit box -0.5..0.5 in the
// world: it is projected along the box's Y axis onto surfaces facing +Y of the box, with UVs from its X and Z axes.
struct Decal {
    float transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float color[4] = {1, 1, 1, 1};   // tint and opacity
    uint32_t texture = 0;            // TextureHandle; its alpha is the coverage (0 = plain colour)
    float roughness = -1.0f;         // < 0 keeps the surface's roughness
};

// Post processing of the scene before the final tonemap (raster path; path traced frames have their own).
struct PostSettings {
    bool bloom = false;
    float bloomIntensity = 0.06f;    // share of the blurred bright areas added back (HDR)
    bool autoExposure = false;       // average scene luminance drives the exposure (eye adaptation)
    float exposureKey = 0.25f;       // target average luminance after exposure
    float adaptation = 0.05f;        // 0..1 per frame
    bool ssao = false;               // screen-space ambient occlusion (multiplies the HDR colour)
    float aoRadius = 0.7f;           // metres
    float aoIntensity = 1.0f;
    bool ibl = false;                // image based ambient lighting from the sky (replaces the hemisphere approximation)
};

struct VulkanRasterStats {
    bool available = false;
    std::string device;
    bool sharedDevice = false;       // the device is shared with the path tracer
    bool rayTracingDevice = false;
    uint32_t submitted = 0;          // draw commands received
    uint32_t drawn = 0;              // instances that survived GPU culling (read back from the indirect args)
    uint32_t culled = 0;
    uint32_t skipped = 0;            // commands this backend cannot draw yet (skinned meshes)
    uint32_t drawCalls = 0;          // indirect draws recorded (one per mesh x cull mode)
    uint32_t residentMeshes = 0, residentTextures = 0;
    uint64_t uploadedBytes = 0;
    uint32_t pendingUploads = 0;     // staging transfers still in flight
    uint32_t shadowCasters = 0, lineVertices = 0;
    uint32_t sunCascades = 0;  // sharp sun shadow maps near the camera, besides the large one
    bool taa = false;
    float exposure = 1.0f;           // auto exposure multiplier (state before the current frame)
    float averageLuminance = 0.0f;   // average scene luminance the exposure was derived from
    uint32_t bloomLevels = 0;
    bool ibl = false;
    uint32_t decals = 0;
    uint32_t localLights = 0, shadowedLights = 0;   // submitted this frame / with a shadow map
    // Environment path (weather, sky, vegetation, water, particles, fog composite).
    bool environment = false;
    uint32_t vegetationDraws = 0, grassInstances = 0, bushInstances = 0, treeInstances = 0;
    uint32_t waterBodies = 0, particles = 0, precipitation = 0, emitterSpawns = 0;
    uint32_t livePasses = 0, culledPasses = 0, barriers = 0;
    uint32_t pipelines = 0;
    uint32_t descriptorPools = 0;
    uint64_t pipelineCacheLoadedBytes = 0;
    double gpuMs = 0.0;              // GPU time of the last frame (timestamps)
    double cpuMs = 0.0;              // CPU time to record + submit the last frame
    uint64_t frames = 0;
};

class MAGE_API VulkanRaster {
public:
    VulkanRaster();
    ~VulkanRaster();
    VulkanRaster(const VulkanRaster&) = delete;
    VulkanRaster& operator=(const VulkanRaster&) = delete;

    // Creates its own device when 'shared' is null (graphics + compute, ray queries optional). A shared
    // device must have been created with InitOptions::graphics.
    // 'presentToWindows': an own device also gets VK_KHR_swapchain + presentation support (for AttachWindow).
    bool Init(const std::filesystem::path& shaderDirectory, vk::Context* shared = nullptr, std::string* error = nullptr, bool presentToWindows = false);
    void Shutdown();
    bool Available() const;

    // Textures referenced by materials are uploaded on first use from the library's CPU mip chains (set once, must outlive the backend).
    void SetTextureLibrary(const TextureLibrary* textures);
    // Sun shadow map for the next frames: 'lightViewProj' is the 16 column-major floats of the OpenGL-convention
    // (clip z -1..1) light view-projection used by the GL renderer; commands with castShadows write the map.
    // Immediate-mode debug lines for the next frame (pairs of {x,y,z,r,g,b} vertices, 6 floats each), drawn depth-tested
    // over the tonemapped image like the GL line renderer.
    void SetDebugLines(const float* vertices, uint32_t vertexCount);
    // Local lights for the next frames (replaces the previous list; at most 256 are used). Valid until the next call.
    void SetLocalLights(const LocalLight* lights, uint32_t count);
    // Temporal anti-aliasing of the HDR scene (sub-pixel jitter + reprojected history with neighbourhood clamp). Camera motion
    // only: objects that move on their own are cleaned up by the clamp. Off by default; ignored for path traced frames.
    void SetTemporalAA(bool enabled);
    void SetPost(const PostSettings& post);
    // Decals for the next frames (replaces the list; at most 64). Raster only: path traced frames do not show them.
    void SetDecals(const Decal* decals, uint32_t count);
    void SetShadows(bool enabled, const float* lightViewProj, int mapSize = 2048);
    // Environment for the next frames (null = off): procedural sky, weather on materials, instanced vegetation with wind,
    // Gerstner water (refraction, screen-space reflections), GPU rain / snow / emitters, ray-marched fog with light shafts
    // and the underwater tint, all in HDR with the composite replacing the plain tonemap. The settings (and the vegetation
    // meshes, registered in the MeshLibrary passed to the render call) must stay valid until the render call returns.
    void SetEnvironment(const EnvRenderSettings* environment, const envgeo::VegetationMeshes* vegetation);

    // Renders the draw list into an RGBA8 image (top row first) and reads it back (synchronous).
    bool RenderToImage(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                       const LightingSettings& lighting, int width, int height, std::vector<uint8_t>& rgba, bool frustumCulling = true);

    // Swapchain output. The window must have been created without a client API (GLFW_NO_API).
    bool AttachWindow(GLFWwindow* window, bool vsync);
    void DetachWindow();
    // 'drawImGui': records the current ImGui draw data over the composited frame (the display path). 'capture': also
    // reads the presented frame back (RGBA, top row first, UI included; synchronous) for screenshots and tests.
    bool RenderToWindow(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                        const LightingSettings& lighting, bool frustumCulling = true, bool drawImGui = false,
                        std::vector<uint8_t>* capture = nullptr);
    // Dear ImGui through its Vulkan backend (dynamic rendering into the swapchain). Call after AttachWindow with an
    // ImGui context and the GLFW backend initialised; InitImGui also builds the font atlas.
    // Editor: the scene renders into a w x h image (not the swapchain size) that ImGui shows as a texture; the swapchain
    // then carries only the UI. Call every frame before ImGui::NewFrame (0 x 0 = off). The texture id is valid after a
    // successful call and changes when the size does.
    bool SetEditorViewport(uint32_t width, uint32_t height);
    uint64_t EditorViewportTexture() const;
    // Path traced display: the newest finished frame (RGBA8, display-ready, rows bottom-up like the GL texture it used to
    // become) replaces the shaded scene in RenderToWindow; raster particles / precipitation are composited on top and
    // debug lines are depth-tested against the raster depth. The pixels must stay valid until RenderToWindow returns;
    // 'sequence' changes when the frame does (uploads are skipped otherwise). Pass null to switch back to raster.
    void SetPathTracedFrame(const uint8_t* rgba, uint32_t width, uint32_t height, uint64_t sequence);
    bool InitImGui();
    void ShutdownImGui();
    bool ImGuiReady() const;
    void ImGuiNewFrame();
    bool RebuildImGuiFonts();          // after adding fonts, outside an ImGui frame
    uint32_t SwapchainWidth() const;
    uint32_t SwapchainHeight() const;

    const VulkanRasterStats& Stats() const;
    vk::Context* Context();

    // Self test: opens a hidden window without a client API, renders 'frames' frames through a swapchain, resizes the
    // window and keeps rendering. skipped = no usable Vulkan presentation (headless machine).
    struct SwapchainTestResult { bool skipped = false; std::string reason; int presented = 0; uint32_t drawn = 0; int presentedAfterResize = 0; uint32_t swapExtentW = 0; };
    static SwapchainTestResult RunSwapchainSelfTest(const std::filesystem::path& shaderDirectory, int frames);

    // Self test of the display path: a hidden window, the scene plus an ImGui window through the Vulkan backend, the
    // presented frame read back with and without the UI.
    struct ImGuiTestResult {
        bool skipped = false; std::string reason;
        bool imguiReady = false; int presented = 0;
        uint32_t width = 0, height = 0;
        double uiPixelFraction = 0.0;      // share of pixels the UI changed relative to the scene-only frame
        std::vector<uint8_t> scene, withUi;
    };
    static ImGuiTestResult RunImGuiSelfTest(const std::filesystem::path& shaderDirectory);

    // Instance extensions / presentation check a context needs to present to GLFW windows.
    static bool CreateSharedContext(vk::Context& context, std::string& error, bool swapchain, bool rayTracing);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace mage
