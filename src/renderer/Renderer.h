// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE v1 - forward PBR renderer (OpenGL 4.x core).
//
//   * Cook-Torrance GGX directional sun + hemispheric ambient, ACES tonemapping
//   * Directional shadow map (camera-following, texel-snapped, 3x3 PCF)
//   * Procedural sky dome with sun disc + distance fog
//   * Camera frustum culling of every draw command (world AABB vs 6 planes)
//   * Immediate-mode debug lines (used by the Jolt physics debug renderer)

#include <cstdint>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "core/Camera.h"
#include "renderer/Material.h"
#include "renderer/Mesh.h"
#include "renderer/Texture.h"
#include "renderer/Shader.h"
#include "raytracing/PathTracer.h"
#include "renderer/EnvironmentGeometry.h"
#include "renderer/vk/VulkanRaster.h"

namespace mage::vk { class Context; }

namespace mage {

// A mesh deformed on the CPU this frame. Owned by the animation system; must stay alive until EndFrame.
struct SkinnedGeometry {
    uint64_t id = 0;                 // unique per deforming mesh instance, 0 = none
    uint64_t version = 0;            // changes whenever 'vertices' changes
    const std::vector<Vertex>* vertices = nullptr; // same count and index buffer as DrawCommand::mesh
    AABB bounds;
};

struct DrawCommand {
    MeshHandle mesh = InvalidMesh;
    glm::mat4 model{1.0f};
    Material material;
    bool castShadows = true;
    const SkinnedGeometry* skinned = nullptr;

    const AABB& Bounds(const Mesh& m) const { return skinned ? skinned->bounds : m.bounds; }
};

struct LightingSettings {
    glm::vec3 sunDirection = glm::normalize(glm::vec3(0.45f, 0.75f, 0.35f)); // points *towards* the sun
    glm::vec3 sunColor{1.0f, 0.95f, 0.88f};
    float sunIntensity = 3.4f;
    glm::vec3 skyZenith{0.16f, 0.34f, 0.70f};
    glm::vec3 skyHorizon{0.68f, 0.78f, 0.90f};
    glm::vec3 groundColor{0.30f, 0.28f, 0.26f};
    float ambientIntensity = 0.65f;
    float fogDensity = 0.0028f;
    float exposure = 1.0f;
    bool shadows = true;
    float shadowDistance = 70.0f;
};

struct EnvironmentRenderStats {
    bool active = false;
    uint32_t grassInstances = 0, bushInstances = 0, treeInstances = 0, vegetationDraws = 0;
    uint32_t waterBodies = 0, particles = 0, precipitation = 0, emitterSpawns = 0;
    bool gpuParticles = false;
    uint32_t ptTrees = 0, ptWater = 0, ptGrass = 0;   // extra path traced instances
};

struct RenderStats {
    uint32_t submitted = 0;
    uint32_t drawn = 0;
    uint32_t culled = 0;
    uint32_t shadowCasters = 0;
    uint32_t lineVertices = 0;
    bool pathTraced = false;
};

struct RenderTarget {
    uint32_t fbo = 0;
    uint32_t color = 0;
    uint32_t depth = 0;
    int width = 0;
    int height = 0;
};

class MAGE_API Renderer {
public:
    struct EnvGpu; // GPU resources of the environment render path (RendererEnvironment.cpp)
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // shaderDirectory: compiled SPIR-V for the Vulkan backends (optional; the GL raster works without it).
    // 'vulkanDisplay': the shared Vulkan device is created with presentation support so AttachVulkanDisplay can present to a window.
    bool Init(const std::filesystem::path& shaderDirectory = {}, bool enablePathTracer = true, bool vulkanDisplay = false);
    void Shutdown();

    MeshLibrary& Meshes() { return m_meshes; }
    TextureLibrary& Textures() { return m_textures; }

    void BeginFrame(const Camera& camera, int width, int height);
    void Submit(const DrawCommand& command);
    void DrawLine(const glm::vec3& a, const glm::vec3& b, const glm::vec3& color);
    // Local point / spot lights of this frame (cleared by BeginFrame). Shaded by the Vulkan renderer only (clustered, up to
    // 256); the OpenGL renderer ignores them.
    void SubmitLight(const LocalLight& light);
    // A material decal for this frame (Vulkan raster only, at most 64; see Decal).
    void SubmitDecal(const Decal& decal) { m_decals.push_back(decal); }
    // Temporal anti-aliasing of the Vulkan raster path (off by default; the OpenGL renderer ignores it).
    void SetTemporalAA(bool enabled) { m_temporalAA = enabled; }
    bool TemporalAA() const { return m_temporalAA; }
    // Bloom / auto exposure of the Vulkan raster path (off by default).
    void SetPost(const PostSettings& post) { m_post = post; }
    const PostSettings& Post() const { return m_post; }
    void DrawWireBox(const AABB& box, const glm::vec3& color);
    void EndFrame(uint32_t targetFramebuffer);

    // Off-screen colour target used by the editor viewport (created / resized on demand).
    RenderTarget& GetViewportTarget(int width, int height);

    const RenderStats& Stats() const { return m_stats; }
    const EnvironmentRenderStats& EnvironmentStats() const { return m_envStats; }
    const glm::mat4& ViewProjection() const { return m_viewProj; }

    // Native Vulkan raster backend (M3 workstream 2). Runs beside the OpenGL path until parity is verified.
    VulkanRaster* GetVulkanRaster() { return m_vkRaster.get(); }
    bool VulkanRasterAvailable() const;
    // Renders the draw list of the current frame (valid from BeginFrame until the next BeginFrame) with the
    // Vulkan backend into an RGBA8 image, top row first; used for GL/Vulkan parity screenshots.
    // 'warmupFrames' extra frames are rendered first so the GPU particle simulation (rain, snow, splashes) has a history.
    bool CaptureVulkan(int width, int height, std::vector<uint8_t>& rgba, int warmupFrames = 0);

    // Vulkan as the display path: the window (created without a client API) is presented by a swapchain and Dear ImGui is
    // drawn over the frame by its Vulkan backend. The GL context stays alive only for the resources GL still owns.
    // AttachVulkanDisplay needs an ImGui context (the GLFW backend initialised) for the UI; without one only the scene shows.
    bool AttachVulkanDisplay(GLFWwindow* window, bool vsync);
    bool VulkanDisplayActive() const { return m_vulkanDisplay; }
    // Renders the submitted frame into the window and presents it (ImGui::Render() must have been called for the UI).
    // 'capture' also reads the presented frame (UI included) back as RGBA, top row first.
    bool PresentVulkan(std::vector<uint8_t>* capture = nullptr);
    void ShutdownVulkanDisplay();   // before the ImGui context is destroyed
    bool RebuildVulkanFonts();
    void VulkanImGuiNewFrame();
    // Editor viewport: the scene renders into a width x height image shown as an ImGui texture (call before ImGui::NewFrame).
    bool SetVulkanEditorViewport(int width, int height);
    uint64_t VulkanViewportTexture() const;

    // Hardware path tracer (unavailable when the GPU or the build lacks Vulkan ray queries).
    PathTracer* GetPathTracer() { return m_pathTracer.get(); }
    bool PathTracingAvailable() const;
    bool pathTracing = true; // use the path tracer when available, otherwise the raster pipeline
    bool pathTracedGrass = true; // grass as traced instances (shadows, reflections, GI); false: raster overlay on top of the traced image

    LightingSettings lighting;
    const struct EnvRenderSettings* environment = nullptr; // set every frame by the engine (null = no environment)
    bool frustumCulling = true;
    glm::vec3 clearColor{0.1f, 0.1f, 0.12f};

private:
    struct LineVertex {
        glm::vec3 position;
        glm::vec3 color;
    };

    void SetLightingUniforms(Shader& s);
    void RenderShadowPass(const glm::mat4& lightVP);
    void DrawOpaque(const glm::mat4& lightVP, bool environment);
    // Environment render path (RendererEnvironment.cpp).
    std::unique_ptr<EnvGpu> m_env;
    bool EnsureEnvironmentGpu();
    void EnsureVegetationMeshes();
    envgeo::VegetationMeshes m_vegMeshes; // meshes of the environment vegetation (shared by the GL and Vulkan paths)
    void ShutdownEnvironmentGpu();
    void BindWeatherUniforms(Shader& s, int unit);
    void RenderRasterEnvironment(uint32_t target);
    void OverlayPathTracedEnvironment(uint32_t target);
    void SubmitEnvironmentPathTraced();
    void UpdateVegetationBuffers();
    void DrawVegetation(const glm::mat4& lightVP, bool grassOnly);
    void DrawVegetationShadows(const glm::mat4& lightVP);
    void DrawEnvironmentSky();
    void DrawWater(const glm::mat4& lightVP);
    void SimulateParticles();
    void DrawParticles();
    void Composite(uint32_t target, const glm::mat4& lightVP, bool overlay);
    bool CreateShadowMap(int size);
    void DestroyRenderTarget(RenderTarget& rt);
    glm::mat4 ComputeLightViewProjection() const;
    void DrawMesh(const DrawCommand& command);
    struct SkinnedBuffer { uint32_t vao = 0, vbo = 0; uint64_t version = 0, lastUsed = 0; };
    std::unordered_map<uint64_t, SkinnedBuffer> m_skinnedBuffers;
    uint64_t m_frameIndex = 0;
    void DrawLines();
    void EndFrameGl(uint32_t targetFramebuffer);
    void PrepareVulkanFrame();
    bool m_vulkanDisplay = false, m_vulkanDisplayRequested = false;
    bool m_parityDone = false;

    MeshLibrary m_meshes;
    TextureLibrary m_textures;
    Shader m_pbrShader;
    Shader m_shadowShader;
    Shader m_skyShader;
    Shader m_lineShader;
    Shader m_blitShader;
    std::shared_ptr<vk::Context> m_vkContext;   // shared Vulkan device (raster backend + path tracer)
    std::unique_ptr<VulkanRaster> m_vkRaster;
    std::unique_ptr<PathTracer> m_pathTracer;

    uint32_t m_emptyVao = 0;
    uint32_t m_lineVao = 0;
    uint32_t m_lineVbo = 0;
    size_t m_lineVboCapacity = 0;

    uint32_t m_shadowFbo = 0;
    uint32_t m_shadowTex = 0;
    int m_shadowSize = 2048;

    RenderTarget m_viewport;

    std::vector<DrawCommand> m_commands;
    std::vector<uint32_t> m_visible;
    std::vector<LineVertex> m_lines;
    std::vector<LocalLight> m_localLights;
    std::vector<Decal> m_decals;
    bool m_temporalAA = false;
    PostSettings m_post;

    Camera m_camera;
    glm::mat4 m_view{1.0f};
    glm::mat4 m_proj{1.0f};
    glm::mat4 m_viewProj{1.0f};
    Frustum m_frustum;
    int m_width = 1;
    int m_height = 1;
    RenderStats m_stats;
    EnvironmentRenderStats m_envStats;
    bool m_initialized = false;
};

} // namespace mage
