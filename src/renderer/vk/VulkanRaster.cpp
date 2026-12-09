// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "renderer/vk/VulkanRaster.h"

#ifdef MAGE_HAS_VULKAN_RT

#include "core/Camera.h"
#include "core/Log.h"
#include "raytracing/VulkanContext.h"
#include "renderer/EnvironmentGeometry.h"
#include "renderer/Renderer.h"
#include "renderer/vk/RenderGraph.h"

#define IMGUI_IMPL_VULKAN_USE_VOLK
#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace mage {

namespace {

constexpr uint32_t kFramesInFlight = 2;
constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat kOffscreenFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr uint32_t kMaxWaterBodies = 16;
constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

struct InstanceGpu {
    glm::mat4 model;
    glm::vec4 normalCol0, normalCol1, normalCol2;
    glm::vec4 albedoMetal, emissiveRough, params, boundsCenter, boundsExtent;
    glm::uvec4 info;
    glm::uvec4 tex;
};
static_assert(sizeof(InstanceGpu) == 224, "InstanceGpu must match raster_common.glsl (std430)");

struct FrameUbo {
    glm::mat4 viewProj, invViewProj;
    glm::vec4 cameraFog, sunDirInt, sunColorExp, skyZenith, skyHorizon, groundAmb;
    glm::vec4 planes[6];
    glm::uvec4 counts;
    glm::mat4 lightViewProj;
    glm::vec4 shadowParams;
};
static_assert(sizeof(FrameUbo) == 416, "FrameUbo must match raster_common.glsl (std140)");

struct WaterBodyGpu { glm::vec4 bounds, levelTurb, absorption, scatter, waveA[4], waveB[4]; };
struct EnvUbo { // mirrors EnvData in raster_env.glsl (std140: mat4 / vec4 only)
    glm::mat4 view, proj, invProj;
    glm::vec4 fieldParams, envGlobal, flags, wind, screen;
    glm::vec4 layerColor[16];
    glm::vec4 sunDirStrength, moonDirStrength, sunColorPhase, skyA, skyB, cloudOffset, fogColorDensity, fogParams, compParams;
    glm::vec4 fogMin[8], fogMax[8], fogVolColor[8];
    glm::vec4 waterAbsorption, waterScatter, partA, partB, cameraRight, cameraUp;
    WaterBodyGpu water[kMaxWaterBodies];
};
static_assert(sizeof(EnvUbo) == 4224, "EnvUbo must match raster_env.glsl (std140)");
struct PushConstants { uint32_t u[4]; float f[4]; };
static_assert(sizeof(PushConstants) == 32, "push constant block");

struct GpuMesh {
    vk::Buffer vertices, indices;
    uint32_t indexCount = 0;
    bool resident = false;
};

struct DrawInfo {
    uint32_t mesh = 0;
    bool doubleSided = false;
    uint32_t first = 0, count = 0;
    bool skinned = false;       // vertices come from the per-frame dynamic buffer
    uint32_t vertexBase = 0;    // first vertex of this draw inside that buffer
};
constexpr uint32_t kMaxTextures = 1024; // TextureLibrary::kMaxTextures

// ---- descriptor allocator: grows by adding pools, Reset() recycles everything (per frame slot) -------------
class DescriptorAllocator {
public:
    void Init(VkDevice device) { m_device = device; }
    VkDescriptorSet Allocate(VkDescriptorSetLayout layout) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (m_current >= m_pools.size()) AddPool();
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = m_pools[m_current];
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &layout;
            VkDescriptorSet set = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(m_device, &ai, &set) == VK_SUCCESS) return set;
            ++m_current; // pool exhausted or fragmented: move on to (or create) the next one
        }
        return VK_NULL_HANDLE;
    }
    void Reset() {
        for (VkDescriptorPool p : m_pools) vkResetDescriptorPool(m_device, p, 0);
        m_current = 0;
    }
    void Shutdown() {
        for (VkDescriptorPool p : m_pools) vkDestroyDescriptorPool(m_device, p, nullptr);
        m_pools.clear();
    }
    uint32_t PoolCount() const { return static_cast<uint32_t>(m_pools.size()); }
    uint32_t setsPerPool = 8;

private:
    void AddPool() {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, setsPerPool},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, setsPerPool * 4},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, setsPerPool * 3},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, setsPerPool * 4}};
        VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        ci.maxSets = setsPerPool;
        ci.poolSizeCount = 4;
        ci.pPoolSizes = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        vkCreateDescriptorPool(m_device, &ci, nullptr, &pool);
        m_pools.push_back(pool);
        m_current = static_cast<uint32_t>(m_pools.size() - 1);
    }
    VkDevice m_device = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> m_pools;
    uint32_t m_current = 0;
};

std::vector<uint32_t> ReadSpirv(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const size_t size = static_cast<size_t>(f.tellg());
    std::vector<uint32_t> code(size / 4);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
    return code;
}

// ---- render-graph executor context --------------------------------------------------------------------------
struct GraphImage { VkImage image = VK_NULL_HANDLE; VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT; uint32_t layers = 1; };
struct ExecContext {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<GraphImage> images; // by resource id (image resources)
};

struct StateInfo { VkImageLayout layout; VkPipelineStageFlags stage; VkAccessFlags access; };
StateInfo Describe(rg::State s) {
    using rg::State;
    switch (s) {
    case State::ColorAttachment: return {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    case State::DepthAttachment: return {VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case State::ShaderReadFragment: return {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
    case State::ShaderReadCompute: return {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
    case State::ShaderReadVertex: return {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
    case State::StorageWriteCompute: return {VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT};
    case State::StorageReadWriteCompute: return {VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    case State::TransferSrc: return {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    case State::TransferDst: return {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    case State::IndirectArgs: return {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
    case State::HostRead: return {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT};
    case State::Present: return {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0};
    case State::Undefined: break;
    }
    return {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
}

void EmitTransitions(const std::vector<rg::Transition>& transitions, void* user, const rg::RenderGraph& graph) {
    ExecContext& ctx = *static_cast<ExecContext*>(user);
    std::vector<VkImageMemoryBarrier> imageBarriers;
    VkPipelineStageFlags srcStages = 0, dstStages = 0;
    VkMemoryBarrier mem{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    bool memUsed = false;
    for (const rg::Transition& t : transitions) {
        const StateInfo from = Describe(t.from), to = Describe(t.to);
        VkAccessFlags srcAccess = from.access;
        VkPipelineStageFlags srcStage = from.stage;
        if (t.from == rg::State::Undefined) { srcStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; srcAccess = VK_ACCESS_MEMORY_WRITE_BIT; }
        if (graph.Resources()[t.resource].kind == rg::Kind::Buffer) {
            mem.srcAccessMask |= srcAccess;
            mem.dstAccessMask |= to.access;
            srcStages |= srcStage;
            dstStages |= to.stage;
            memUsed = true;
            continue;
        }
        const GraphImage& img = ctx.images[t.resource];
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = to.access;
        b.oldLayout = from.layout;
        b.newLayout = to.layout;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img.image;
        b.subresourceRange = {img.aspect, 0, 1, 0, img.layers};
        imageBarriers.push_back(b);
        srcStages |= srcStage;
        dstStages |= to.stage;
    }
    if (!memUsed && imageBarriers.empty()) return;
    vkCmdPipelineBarrier(ctx.cmd, srcStages ? srcStages : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dstStages ? dstStages : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                         memUsed ? 1u : 0u, memUsed ? &mem : nullptr, 0, nullptr, static_cast<uint32_t>(imageBarriers.size()), imageBarriers.data());
}

} // namespace

// ============================================================================ Impl
struct VulkanRaster::Impl {
    vk::Context* ctx = nullptr;
    vk::Context ownCtx;
    bool ownsContext = false;
    VulkanRasterStats stats;
    std::filesystem::path shaderDir;

    // pipelines
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout envLayout = VK_NULL_HANDLE;   // set 2: environment data, weather field, scene copies, particles
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    std::filesystem::path pipelineCachePath;
    std::vector<std::pair<std::string, VkPipeline>> pipelines;
    VkSampler sampler = VK_NULL_HANDLE;
    VkSampler shadowSampler = VK_NULL_HANDLE;  // hardware depth compare (PCF)
    VkSampler nearestSampler = VK_NULL_HANDLE; // depth copies
    VkSampler textureSampler = VK_NULL_HANDLE; // repeat, trilinear (matches the GL texture state)

    // textures: one global update-after-bind array, slot i = TextureHandle i (unused slots point at the white texture)
    const TextureLibrary* textureLib = nullptr;
    VkDescriptorSetLayout texLayout = VK_NULL_HANDLE;
    VkDescriptorPool texPool = VK_NULL_HANDLE;
    VkDescriptorSet texSet = VK_NULL_HANDLE;
    std::vector<vk::Image> gpuTextures;
    vk::Image whiteTexture;

    // meshes + uploads
    std::vector<GpuMesh> gpuMeshes;
    struct PendingUpload { vk::Buffer staging; VkCommandBuffer cmd; VkFence fence; };
    std::vector<PendingUpload> pendingUploads;

    // frame slots
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquire = VK_NULL_HANDLE;
        VkQueryPool queries = VK_NULL_HANDLE;
        bool inFlight = false, timed = false;
        vk::Buffer instances, commands, ubo, visible, dynamicVertices, shadowVisible, shadowCommands, lines;
        // environment path (per slot: rewritten every frame / on a version change while the slot is idle)
        vk::Buffer ptStaging;
        vk::Buffer envUbo, fieldStaging, vegBuffer, spawnData, spawnIdx;
        vk::Buffer lightData, clusterData;   // local lights (upload) and their cluster lists (GPU only)
        vk::Buffer spotUbo, spotVisible, spotCommands; // spot shadow passes: frame data copies and caster lists
        vk::Image fieldImage;
        uint32_t fieldSize = 0;
        uint64_t vegVersion = ~0ull;
        DescriptorAllocator descriptors;
        uint32_t drawCount = 0, instanceCount = 0;
    };
    std::array<Slot, kFramesInFlight> slots;
    uint64_t frameIndex = 0;

    // targets
    vk::Image hdr, depth, ldr, shadowMap;
    vk::Image hdrCopy, depthCopy;      // opaque scene copies (water refraction / reflections, particles, fog composite)
    VkExtent2D copyExtent{};
    // environment path
    const EnvRenderSettings* environment = nullptr;
    envgeo::VegetationMeshes vegMeshes;
    bool vegMeshesValid = false;
    std::vector<float> vegData;
    std::vector<envgeo::VegetationCluster> vegClusters;
    uint64_t vegVersion = ~0ull;
    vk::Buffer waterVertices, waterIndices, particleBuffer, dummyBuffer;
    uint32_t waterIndexCount = 0, particleCapacity = 0, particlePrecip = 0, particleRing = 0, particleRng = 1;
    bool particleReset = false;
    float particleSimTime = 0.0f;
    std::unordered_map<uint64_t, float> emitterAccum;
    std::vector<float> debugLines;
    std::vector<LocalLight> localLights;
    static constexpr uint32_t kSpotShadows = 4, kSpotShadowSize = 1024;
    static constexpr uint32_t kSunCascades = 2, kShadowLayers = kSpotShadows + kSunCascades; // sun cascades use the layers after the spots
    static constexpr uint32_t kMaxDecals = 64, kIblWidth = 128, kIblHeight = 64, kIblMips = 4;
    std::vector<Decal> decalList;
    vk::Image iblMap;                            // sky radiance (lat-long) and its prefiltered mips, always in GENERAL layout
    VkImageView iblMipViews[kIblMips] = {};
    VkSampler iblSampler = VK_NULL_HANDLE;
    bool iblInit = false;
    vk::Image spotShadow;                        // depth array (view = whole array)
    VkImageView spotLayerViews[kShadowLayers] = {};
    bool shadowsEnabled = false;
    glm::mat4 lightViewProjGl{1.0f};
    int shadowSize = 2048;
    uint32_t shadowMapSize = 0;
    vk::Buffer readback;
    VkExtent2D targetExtent{};

    // swapchain
    GLFWwindow* window = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D swapExtent{};
    std::vector<VkImage> swapImages;
    std::vector<VkImageView> swapViews;
    std::vector<VkSemaphore> renderDone;
    bool vsync = true;
    bool swapDirty = false;
    // editor: the scene renders into a viewport-sized image shown by ImGui; the swapchain only carries the UI
    uint32_t vpW = 0, vpH = 0;
    VkDescriptorSet vpTexture = VK_NULL_HANDLE;
    VkImageView vpView = VK_NULL_HANDLE;
    vk::Buffer captureBuffer;  // swapchain readback
    // path traced frame (Vulkan display): a CPU copy of the newest finished frame, uploaded when its sequence changes
    const uint8_t* ptPixels = nullptr;
    uint32_t ptSrcW = 0, ptSrcH = 0, ptW = 0, ptH = 0;
    uint64_t ptSeq = 0, ptUploaded = 0;
    vk::Image ptImage;
    bool ptInShaderRead = false;
    PostSettings post;
    vk::Image bloomImg[5];
    uint32_t bloomW = 0, bloomH = 0;
    vk::Buffer exposureBuf;
    bool exposureInit = false;
    vk::Image taaHistory, taaOut, taaDepth;
    uint32_t taaW = 0, taaH = 0;
    bool taaEnabled = false, taaHistoryValid = false, havePrevViewProj = false;
    glm::mat4 prevViewProj{1.0f};
    bool ldrInShaderRead = false; // the viewport image already holds a frame in SHADER_READ_ONLY layout
    bool imguiReady = false;   // ImGui's Vulkan backend is initialised for the swapchain format
    bool drawImGui = false;    // record the ImGui draw data into the next swapchain frame

    bool Init(const std::filesystem::path& shaders, vk::Context* shared, std::string* errorOut, bool presentToWindows);
    void Shutdown();
    bool CreateLayoutsAndSampler();
    VkShaderModule LoadShader(const char* name);
    VkPipeline GetPipeline(const std::string& key, VkFormat colorFormat);
    void LoadPipelineCache();
    void SavePipelineCache();

    vk::Image CreateTarget(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    void EnsureTargets(uint32_t w, uint32_t h, bool offscreen);
    void EnsureEnvironmentResources(uint32_t w, uint32_t h);
    struct ParticleFrame { uint32_t spawnCount = 0, active = 0; float dt = 0.0f; };
    ParticleFrame PrepareParticles(Slot& slot, const EnvRenderSettings& e, const glm::vec3& camera);
    void EnsureBuffer(vk::Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, vk::MemoryKind kind);
    void UploadBuffer(vk::Buffer& dst, const void* data, VkDeviceSize size);
    void PollUploads(bool wait);
    void EnsureMesh(MeshHandle handle, const MeshLibrary& meshes);
    void EnsureTexture(TextureHandle handle);
    void SubmitUpload(PendingUpload up);
    void WriteTextureDescriptor(uint32_t slot, VkImageView view);

    bool CreateSwapchain();
    void DestroySwapchain();

    enum class Output { Offscreen, Swapchain };
    bool RenderFrame(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                     const LightingSettings& lighting, uint32_t width, uint32_t height, bool cull, Output output, std::vector<uint8_t>* rgba);
    void CollectSlot(Slot& slot);
};

VkShaderModule VulkanRaster::Impl::LoadShader(const char* name) {
    const auto code = ReadSpirv(shaderDir / (std::string(name) + ".spv"));
    if (code.empty()) {
        Log::Error("Vulkan raster: missing shader {}.spv in {}", name, shaderDir.string());
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size() * 4;
    ci.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    vkCreateShaderModule(ctx->device, &ci, nullptr, &module);
    return module;
}

void VulkanRaster::Impl::LoadPipelineCache() {
    std::vector<char> blob;
    if (std::ifstream f(pipelineCachePath, std::ios::binary | std::ios::ate); f) {
        blob.resize(static_cast<size_t>(f.tellg()));
        f.seekg(0);
        f.read(blob.data(), static_cast<std::streamsize>(blob.size()));
    }
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = blob.size();
    ci.pInitialData = blob.empty() ? nullptr : blob.data();
    if (vkCreatePipelineCache(ctx->device, &ci, nullptr, &pipelineCache) != VK_SUCCESS) {
        ci.initialDataSize = 0; // rejected (different driver / GPU): start empty
        ci.pInitialData = nullptr;
        vkCreatePipelineCache(ctx->device, &ci, nullptr, &pipelineCache);
        blob.clear();
    }
    stats.pipelineCacheLoadedBytes = blob.size();
}

void VulkanRaster::Impl::SavePipelineCache() {
    if (!pipelineCache) return;
    size_t size = 0;
    vkGetPipelineCacheData(ctx->device, pipelineCache, &size, nullptr);
    if (size == 0) return;
    std::vector<char> blob(size);
    vkGetPipelineCacheData(ctx->device, pipelineCache, &size, blob.data());
    std::ofstream f(pipelineCachePath, std::ios::binary | std::ios::trunc);
    if (f) f.write(blob.data(), static_cast<std::streamsize>(size));
}

bool VulkanRaster::Impl::CreateLayoutsAndSampler() {
    const VkShaderStageFlags all = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding b[6]{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, all, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
    b[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, nullptr}; // compute: auto exposure
    b[5] = {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 6;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(ctx->device, &lci, nullptr, &setLayout) != VK_SUCCESS) return false;
    {   // set 1: bindless material textures
        VkDescriptorSetLayoutBinding tb{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        const VkDescriptorBindingFlags flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo fci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 1, &flags};
        VkDescriptorSetLayoutCreateInfo tci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fci};
        tci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        tci.bindingCount = 1;
        tci.pBindings = &tb;
        if (vkCreateDescriptorSetLayout(ctx->device, &tci, nullptr, &texLayout) != VK_SUCCESS) return false;
        const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        dpi.maxSets = 1;
        dpi.poolSizeCount = 1;
        dpi.pPoolSizes = &ps;
        if (vkCreateDescriptorPool(ctx->device, &dpi, nullptr, &texPool) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = texPool;
        dai.descriptorSetCount = 1;
        dai.pSetLayouts = &texLayout;
        if (vkAllocateDescriptorSets(ctx->device, &dai, &texSet) != VK_SUCCESS) return false;
    }
    {   // set 2: environment
        const VkShaderStageFlags frag = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutBinding eb[17]{};
        eb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, all, nullptr};
        eb[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr};
        eb[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr};
        eb[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr};
        eb[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
        eb[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
        eb[6] = {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr};
        eb[7] = {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // path traced frame
        VkDescriptorSetLayoutCreateInfo eci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        eb[8] = {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, frag, nullptr}; // local lights
        eb[9] = {9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, frag, nullptr}; // cluster lists
        eb[10] = {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // spot shadow array
        eb[11] = {11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // TAA history
        eb[12] = {12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // TAA depth copy
        eb[13] = {13, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // bloom
        eb[14] = {14, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, frag, nullptr};         // exposure state
        eb[15] = {15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, frag, nullptr}; // sky IBL
        eb[16] = {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kIblMips, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        eci.bindingCount = 17;
        eci.pBindings = eb;
        if (vkCreateDescriptorSetLayout(ctx->device, &eci, nullptr, &envLayout) != VK_SUCCESS) return false;
    }
    const VkDescriptorSetLayout setLayouts[3] = {setLayout, texLayout, envLayout};
    const VkPushConstantRange push{kPushStages, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo pci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pci.setLayoutCount = 3;
    pci.pSetLayouts = setLayouts;
    pci.pushConstantRangeCount = 1;
    pci.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(ctx->device, &pci, nullptr, &pipelineLayout) != VK_SUCCESS) return false;
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    {
        VkSamplerCreateInfo ssi = sci;
        ssi.compareEnable = VK_TRUE;
        ssi.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        ssi.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        ssi.addressModeU = ssi.addressModeV = ssi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        if (vkCreateSampler(ctx->device, &ssi, nullptr, &shadowSampler) != VK_SUCCESS) return false;
        VkSamplerCreateInfo tsi = sci;
        tsi.addressModeU = tsi.addressModeV = tsi.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        tsi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        tsi.maxLod = VK_LOD_CLAMP_NONE;
        if (vkCreateSampler(ctx->device, &tsi, nullptr, &textureSampler) != VK_SUCCESS) return false;
        VkSamplerCreateInfo nsi = sci;
        nsi.magFilter = nsi.minFilter = VK_FILTER_NEAREST;
        if (vkCreateSampler(ctx->device, &nsi, nullptr, &nearestSampler) != VK_SUCCESS) return false;
    }
    return vkCreateSampler(ctx->device, &sci, nullptr, &sampler) == VK_SUCCESS;
}

namespace {
enum class VertexInput { None, Mesh, Line, MeshInstanced, Water };
struct GraphicsDesc {
    const char* vs; const char* fs;
    VertexInput input = VertexInput::None;
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    bool clockwise = false;          // front face (the shadow map is drawn unflipped)
    bool depthBias = false;
    bool colorTarget = true;         // false: depth only
    bool depthTest = false, depthWrite = false;
    VkCompareOp depthOp = VK_COMPARE_OP_LESS;
    bool premultipliedBlend = false;
    bool lines = false;
    bool noDepth = false;            // pass without the depth attachment (post processing at other sizes)
};
constexpr VkCullModeFlags kBack = VK_CULL_MODE_BACK_BIT, kNoCull = VK_CULL_MODE_NONE;
bool Describe(const std::string& key, GraphicsDesc& d) {
    const bool lessEqual = true;
    if (key == "mesh_back" || key == "mesh_none") d = {"raster_mesh.vert", "raster_mesh.frag", VertexInput::Mesh, key == "mesh_back" ? kBack : kNoCull, false, false, true, true, true, VK_COMPARE_OP_LESS};
    else if (key == "shadow_back" || key == "shadow_none") d = {"raster_shadow.vert", "raster_shadow.frag", VertexInput::Mesh, key == "shadow_back" ? kBack : kNoCull, true, true, false, true, true, VK_COMPARE_OP_LESS};
    else if (key == "sky") d = {"raster_fullscreen.vert", "raster_sky.frag", VertexInput::None, VK_CULL_MODE_NONE, false, false, true, true, false, VK_COMPARE_OP_LESS_OR_EQUAL};
    else if (key == "envsky") d = {"raster_fullscreen.vert", "raster_envsky.frag", VertexInput::None, VK_CULL_MODE_NONE, false, false, true, true, false, VK_COMPARE_OP_LESS_OR_EQUAL};
    else if (key == "bloom" || key == "bloomadd") { d = {"raster_fullscreen.vert", "raster_bloom.frag"}; d.noDepth = true; d.premultipliedBlend = key == "bloomadd"; }
    else if (key == "ssao") { d = {"raster_fullscreen.vert", "raster_ssao.frag"}; d.noDepth = true; }
    else if (key == "taa") d = {"raster_fullscreen.vert", "raster_taa.frag"};
    else if (key == "tonemap") d = {"raster_fullscreen.vert", "raster_tonemap.frag"};
    else if (key == "composite") d = {"raster_fullscreen.vert", "raster_composite.frag"};
    else if (key == "ptcomposite") d = {"raster_fullscreen.vert", "raster_ptcomposite.frag"};
    else if (key == "line") { d = {"raster_line.vert", "raster_line.frag", VertexInput::Line, VK_CULL_MODE_NONE, false, false, true, true, false, VK_COMPARE_OP_LESS_OR_EQUAL}; d.lines = true; }
    else if (key == "veg") d = {"raster_veg.vert", "raster_veg.frag", VertexInput::MeshInstanced, VK_CULL_MODE_NONE, false, false, true, true, true, VK_COMPARE_OP_LESS};
    else if (key == "vegshadow") d = {"raster_vegshadow.vert", "raster_empty.frag", VertexInput::MeshInstanced, VK_CULL_MODE_NONE, true, true, false, true, true, VK_COMPARE_OP_LESS};
    else if (key == "water") d = {"raster_water.vert", "raster_water.frag", VertexInput::Water, VK_CULL_MODE_NONE, false, false, true, true, true, VK_COMPARE_OP_LESS};
    else if (key == "particle") { d = {"raster_particle.vert", "raster_particle.frag", VertexInput::None, VK_CULL_MODE_NONE, false, false, true, true, false, VK_COMPARE_OP_LESS}; d.premultipliedBlend = true; }
    else return false;
    (void)lessEqual;
    return true;
}
} // namespace

// key: compute "cull" / "particles", graphics see Describe() above (colorFormat only matters for pipelines that write a colour target)
VkPipeline VulkanRaster::Impl::GetPipeline(const std::string& key, VkFormat colorFormat) {
    const std::string full = key + "@" + std::to_string(static_cast<int>(colorFormat));
    for (auto& p : pipelines)
        if (p.first == full) return p.second;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (key == "cull" || key == "particles" || key == "lightcull" || key == "exposure" || key == "ibl") {
        VkShaderModule cs = LoadShader(key == "ibl" ? "raster_ibl.comp" : key == "cull" ? "raster_cull.comp" : key == "lightcull" ? "raster_lightcull.comp" : key == "exposure" ? "raster_exposure.comp" : "raster_particles.comp");
        if (!cs) return VK_NULL_HANDLE;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
        ci.layout = pipelineLayout;
        vkCreateComputePipelines(ctx->device, pipelineCache, 1, &ci, nullptr, &pipeline);
        vkDestroyShaderModule(ctx->device, cs, nullptr);
    } else {
        GraphicsDesc d;
        if (!Describe(key, d)) return VK_NULL_HANDLE;
        VkShaderModule vs = LoadShader(d.vs);
        VkShaderModule fs = LoadShader(d.fs);
        if (!vs || !fs) return VK_NULL_HANDLE;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

        VkVertexInputBindingDescription bindings[2]{};
        VkVertexInputAttributeDescription attrs[5]{};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkVertexInputAttributeDescription meshAttrs[3] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
                                                                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
                                                                {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)}};
        switch (d.input) {
        case VertexInput::Line:
            bindings[0] = {0, 24, VK_VERTEX_INPUT_RATE_VERTEX};
            attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
            attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};
            vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = bindings; vi.vertexAttributeDescriptionCount = 2; vi.pVertexAttributeDescriptions = attrs;
            break;
        case VertexInput::Mesh:
            bindings[0] = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
            std::copy(meshAttrs, meshAttrs + 3, attrs);
            vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = bindings; vi.vertexAttributeDescriptionCount = 3; vi.pVertexAttributeDescriptions = attrs;
            break;
        case VertexInput::MeshInstanced: // binding 1: one {position, scale} + {rotation, tint, layer, seed} pair per instance
            bindings[0] = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
            bindings[1] = {1, envgeo::kInstanceFloats * sizeof(float), VK_VERTEX_INPUT_RATE_INSTANCE};
            std::copy(meshAttrs, meshAttrs + 3, attrs);
            attrs[3] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
            attrs[4] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16};
            vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = bindings; vi.vertexAttributeDescriptionCount = 5; vi.pVertexAttributeDescriptions = attrs;
            break;
        case VertexInput::Water:
            bindings[0] = {0, sizeof(glm::vec3), VK_VERTEX_INPUT_RATE_VERTEX};
            attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
            vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = bindings; vi.vertexAttributeDescriptionCount = 1; vi.pVertexAttributeDescriptions = attrs;
            break;
        case VertexInput::None: break;
        }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = d.lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = d.cull;
        // main view: same as GL, the viewport is flipped with a negative height; the shadow map is drawn unflipped
        rs.frontFace = d.clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        if (d.depthBias) { rs.depthBiasEnable = VK_TRUE; rs.depthBiasConstantFactor = 2.0f; rs.depthBiasSlopeFactor = 3.0f; }
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = d.depthTest ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = d.depthWrite ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = d.depthOp;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (d.premultipliedBlend) {
            att.blendEnable = VK_TRUE;
            att.srcColorBlendFactor = att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            att.dstColorBlendFactor = att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = d.colorTarget ? 1 : 0;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dsi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dsi.dynamicStateCount = 2;
        dsi.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfoKHR rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
        rendering.colorAttachmentCount = d.colorTarget ? 1 : 0;
        rendering.pColorAttachmentFormats = &colorFormat;
        rendering.depthAttachmentFormat = d.noDepth ? VK_FORMAT_UNDEFINED : kDepthFormat; // every graphics pipeline renders with the depth target bound (the final pass keeps it for the lines)

        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dsi;
        ci.layout = pipelineLayout;
        vkCreateGraphicsPipelines(ctx->device, pipelineCache, 1, &ci, nullptr, &pipeline);
        vkDestroyShaderModule(ctx->device, vs, nullptr);
        vkDestroyShaderModule(ctx->device, fs, nullptr);
    }
    if (!pipeline) {
        Log::Error("Vulkan raster: pipeline '{}' failed to build", key);
        return VK_NULL_HANDLE;
    }
    pipelines.emplace_back(full, pipeline);
    stats.pipelines = static_cast<uint32_t>(pipelines.size());
    return pipeline;
}

bool VulkanRaster::Impl::Init(const std::filesystem::path& shaders, vk::Context* shared, std::string* errorOut, bool presentToWindows) {
    shaderDir = shaders;
    std::string error;
    if (shared) {
        ctx = shared;
        stats.sharedDevice = true;
        if (!ctx->Valid() || !ctx->graphics) error = "the shared Vulkan device was created without graphics support";
    } else {
        ownsContext = true;
        ctx = &ownCtx;
        VulkanRaster::CreateSharedContext(ownCtx, error, presentToWindows, true);
    }
    if (!error.empty() || !ctx->Valid()) {
        if (errorOut) *errorOut = error.empty() ? "no Vulkan device" : error;
        stats.available = false;
        if (!shared) ownsContext = false;
        ctx = nullptr;
        return false;
    }
    pipelineCachePath = shaders / "vk_raster_pipeline_cache.bin";
    LoadPipelineCache();
    if (!CreateLayoutsAndSampler()) { if (errorOut) *errorOut = "descriptor layout creation failed"; return false; }

    for (Slot& s : slots) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = ctx->commandPool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(ctx->device, &ai, &s.cmd);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(ctx->device, &fi, nullptr, &s.fence);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(ctx->device, &si, nullptr, &s.acquire);
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2;
        vkCreateQueryPool(ctx->device, &qi, nullptr, &s.queries);
        s.descriptors.Init(ctx->device);
    }
    {   // white fallback texture in every bindless slot
        whiteTexture = ctx->CreateTexture(1, 1, 1, VK_FORMAT_R8G8B8A8_UNORM);
        const uint8_t white[4] = {255, 255, 255, 255};
        PendingUpload up;
        up.staging = ctx->CreateBuffer(4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vk::MemoryKind::Upload);
        std::memcpy(up.staging.mapped, white, 4);
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = ctx->commandPool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(ctx->device, &ai, &up.cmd);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(up.cmd, &bi);
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = whiteTexture.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(up.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {1, 1, 1};
        vkCmdCopyBufferToImage(up.cmd, up.staging.buffer, whiteTexture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(up.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkEndCommandBuffer(up.cmd);
        SubmitUpload(up);
        for (uint32_t i = 0; i < kMaxTextures; ++i) WriteTextureDescriptor(i, whiteTexture.view);
    }
    // Build the pipelines that do not depend on the output format up front (hitches at first use otherwise).
    if (!GetPipeline("cull", VK_FORMAT_UNDEFINED) || !GetPipeline("mesh_back", kHdrFormat) || !GetPipeline("mesh_none", kHdrFormat) ||
        !GetPipeline("sky", kHdrFormat) || !GetPipeline("tonemap", kOffscreenFormat) || !GetPipeline("shadow_back", VK_FORMAT_UNDEFINED) ||
        !GetPipeline("shadow_none", VK_FORMAT_UNDEFINED)) {
        if (errorOut) *errorOut = "raster pipelines failed to build (missing SPIR-V in " + shaders.string() + "?)";
        return false;
    }
    stats.available = true;
    stats.device = ctx->deviceName;
    stats.rayTracingDevice = ctx->rayTracing;
    Log::Info("Vulkan raster renderer ready on {} ({} device, pipeline cache {} bytes loaded)", ctx->deviceName, stats.sharedDevice ? "shared" : "own",
              stats.pipelineCacheLoadedBytes);
    return true;
}

void VulkanRaster::Impl::Shutdown() {
    if (!ctx || !ctx->Valid()) { ctx = nullptr; return; }
    vkDeviceWaitIdle(ctx->device);
    if (vpTexture && imguiReady && ImGui::GetCurrentContext()) ImGui_ImplVulkan_RemoveTexture(vpTexture);
    vpTexture = VK_NULL_HANDLE; vpView = VK_NULL_HANDLE; vpW = vpH = 0;
    ctx->DestroyBuffer(captureBuffer);
    ctx->DestroyImage(ptImage);
    if (imguiReady && ImGui::GetCurrentContext()) ImGui_ImplVulkan_Shutdown();
    imguiReady = false;
    PollUploads(true);
    DestroySwapchain();
    for (Slot& s : slots) {
        s.descriptors.Shutdown();
        if (s.queries) vkDestroyQueryPool(ctx->device, s.queries, nullptr);
        if (s.acquire) vkDestroySemaphore(ctx->device, s.acquire, nullptr);
        if (s.fence) vkDestroyFence(ctx->device, s.fence, nullptr);
        if (s.cmd) vkFreeCommandBuffers(ctx->device, ctx->commandPool, 1, &s.cmd);
        ctx->DestroyBuffer(s.instances);
        ctx->DestroyBuffer(s.commands);
        ctx->DestroyBuffer(s.ubo);
        ctx->DestroyBuffer(s.visible);
        ctx->DestroyBuffer(s.dynamicVertices);
        ctx->DestroyBuffer(s.shadowVisible);
        ctx->DestroyBuffer(s.shadowCommands);
        ctx->DestroyBuffer(s.lines);
        ctx->DestroyBuffer(s.envUbo);
        ctx->DestroyBuffer(s.fieldStaging);
        ctx->DestroyBuffer(s.vegBuffer);
        ctx->DestroyBuffer(s.spawnData);
        ctx->DestroyBuffer(s.spawnIdx);
        ctx->DestroyBuffer(s.lightData);
        ctx->DestroyBuffer(s.clusterData);
        ctx->DestroyBuffer(s.spotUbo);
        ctx->DestroyBuffer(s.spotVisible);
        ctx->DestroyBuffer(s.spotCommands);
        ctx->DestroyBuffer(s.ptStaging);
        ctx->DestroyImage(s.fieldImage);
        s = Slot{};
    }
    for (vk::Image& t : gpuTextures) ctx->DestroyImage(t);
    gpuTextures.clear();
    ctx->DestroyImage(whiteTexture);
    if (texPool) vkDestroyDescriptorPool(ctx->device, texPool, nullptr);
    if (texLayout) vkDestroyDescriptorSetLayout(ctx->device, texLayout, nullptr);
    if (textureSampler) vkDestroySampler(ctx->device, textureSampler, nullptr);
    if (shadowSampler) vkDestroySampler(ctx->device, shadowSampler, nullptr);
    if (nearestSampler) vkDestroySampler(ctx->device, nearestSampler, nullptr);
    shadowSampler = VK_NULL_HANDLE;
    nearestSampler = VK_NULL_HANDLE;
    texPool = VK_NULL_HANDLE; texLayout = VK_NULL_HANDLE; textureSampler = VK_NULL_HANDLE; texSet = VK_NULL_HANDLE;
    for (GpuMesh& m : gpuMeshes) { ctx->DestroyBuffer(m.vertices); ctx->DestroyBuffer(m.indices); }
    gpuMeshes.clear();
    ctx->DestroyImage(hdr);
    ctx->DestroyImage(depth);
    ctx->DestroyImage(ldr);
    ctx->DestroyImage(shadowMap);
    for (VkImageView& v : spotLayerViews) { if (v) vkDestroyImageView(ctx->device, v, nullptr); v = VK_NULL_HANDLE; }
    ctx->DestroyImage(spotShadow);
    for (VkImageView& v : iblMipViews) { if (v) vkDestroyImageView(ctx->device, v, nullptr); v = VK_NULL_HANDLE; }
    ctx->DestroyImage(iblMap);
    if (iblSampler) vkDestroySampler(ctx->device, iblSampler, nullptr);
    iblSampler = VK_NULL_HANDLE;
    iblInit = false;
    for (vk::Image& b : bloomImg) ctx->DestroyImage(b);
    ctx->DestroyBuffer(exposureBuf);
    bloomW = bloomH = 0;
    exposureInit = false;
    ctx->DestroyImage(taaHistory);
    ctx->DestroyImage(taaOut);
    ctx->DestroyImage(taaDepth);
    taaW = taaH = 0;
    ctx->DestroyImage(hdrCopy);
    ctx->DestroyImage(depthCopy);
    ctx->DestroyBuffer(waterVertices);
    ctx->DestroyBuffer(waterIndices);
    ctx->DestroyBuffer(particleBuffer);
    ctx->DestroyBuffer(dummyBuffer);
    copyExtent = {};
    particleCapacity = 0;
    ctx->DestroyBuffer(readback);
    targetExtent = {};
    SavePipelineCache();
    for (auto& p : pipelines) vkDestroyPipeline(ctx->device, p.second, nullptr);
    pipelines.clear();
    if (pipelineCache) vkDestroyPipelineCache(ctx->device, pipelineCache, nullptr);
    if (sampler) vkDestroySampler(ctx->device, sampler, nullptr);
    if (pipelineLayout) vkDestroyPipelineLayout(ctx->device, pipelineLayout, nullptr);
    if (setLayout) vkDestroyDescriptorSetLayout(ctx->device, setLayout, nullptr);
    if (envLayout) vkDestroyDescriptorSetLayout(ctx->device, envLayout, nullptr);
    envLayout = VK_NULL_HANDLE;
    pipelineCache = VK_NULL_HANDLE;
    sampler = VK_NULL_HANDLE;
    pipelineLayout = VK_NULL_HANDLE;
    setLayout = VK_NULL_HANDLE;
    if (ownsContext) ownCtx.Shutdown();
    ctx = nullptr;
    ownsContext = false;
    stats = VulkanRasterStats{};
}

// ---------------------------------------------------------------------------------------------- resources
vk::Image VulkanRaster::Impl::CreateTarget(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    vk::Image img;
    img.format = format;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    if (vmaCreateImage(ctx->allocator, &ici, &aci, &img.image, &img.allocation, nullptr) != VK_SUCCESS) return vk::Image{};
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = img.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCreateImageView(ctx->device, &vci, nullptr, &img.view);
    return img;
}

void VulkanRaster::Impl::EnsureTargets(uint32_t w, uint32_t h, bool offscreen) {
    if (targetExtent.width != w || targetExtent.height != h || !hdr.image || (offscreen && !ldr.image)) {
        vkDeviceWaitIdle(ctx->device);
        ctx->DestroyImage(hdr);
        ctx->DestroyImage(depth);
        ctx->DestroyImage(ldr);
        ctx->DestroyBuffer(readback);
        hdr = CreateTarget(w, h, kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        depth = CreateTarget(w, h, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        targetExtent = {w, h};
        ldrInShaderRead = false;
        if (offscreen) {
            ldr = CreateTarget(w, h, kOffscreenFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }
    if (offscreen && !readback.buffer)
        readback = ctx->CreateBuffer(static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::Readback);
}

// Scene copies for water / particles / fog, the water grid and a dummy storage buffer (created on first use of the environment).
void VulkanRaster::Impl::EnsureEnvironmentResources(uint32_t w, uint32_t h) {
    if (!dummyBuffer.buffer) dummyBuffer = ctx->CreateBuffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::GpuOnly);
    if (!waterVertices.buffer) {
        const int n = envgeo::kWaterGrid;
        std::vector<glm::vec3> grid;
        std::vector<uint32_t> idx;
        grid.reserve(static_cast<size_t>(n + 1) * (n + 1));
        for (int z = 0; z <= n; ++z)
            for (int x = 0; x <= n; ++x) grid.emplace_back(static_cast<float>(x) / n, 0.0f, static_cast<float>(z) / n);
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {
                const uint32_t a = static_cast<uint32_t>(z * (n + 1) + x), b = a + 1, c = a + n + 1, d = c + 1;
                for (uint32_t i : {a, c, b, b, c, d}) idx.push_back(i);
            }
        waterIndexCount = static_cast<uint32_t>(idx.size());
        waterVertices = ctx->CreateBuffer(grid.size() * sizeof(glm::vec3), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::GpuOnly);
        waterIndices = ctx->CreateBuffer(idx.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::GpuOnly);
        UploadBuffer(waterVertices, grid.data(), grid.size() * sizeof(glm::vec3));
        UploadBuffer(waterIndices, idx.data(), idx.size() * sizeof(uint32_t));
    }
    if (!hdrCopy.image || copyExtent.width != w || copyExtent.height != h) {
        vkDeviceWaitIdle(ctx->device);
        ctx->DestroyImage(hdrCopy);
        ctx->DestroyImage(depthCopy);
        hdrCopy = CreateTarget(w, h, kHdrFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        depthCopy = CreateTarget(w, h, kDepthFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        copyExtent = {w, h};
    }
}

void VulkanRaster::Impl::EnsureBuffer(vk::Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, vk::MemoryKind kind) {
    if (b.buffer && b.size >= size) return;
    ctx->DestroyBuffer(b); // the slot's fence has been waited on: the GPU no longer uses the old buffer
    b = ctx->CreateBuffer(std::max<VkDeviceSize>(size, 256) * 3 / 2, usage, kind);
}

void VulkanRaster::Impl::UploadBuffer(vk::Buffer& dst, const void* data, VkDeviceSize size) {
    PendingUpload up;
    up.staging = ctx->CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vk::MemoryKind::Upload);
    std::memcpy(up.staging.mapped, data, static_cast<size_t>(size));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = ctx->commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(ctx->device, &ai, &up.cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(up.cmd, &bi);
    const VkBufferCopy copy{0, 0, size};
    vkCmdCopyBuffer(up.cmd, up.staging.buffer, dst.buffer, 1, &copy);
    vkEndCommandBuffer(up.cmd);
    stats.uploadedBytes += size;
    SubmitUpload(up);
}

void VulkanRaster::Impl::SubmitUpload(PendingUpload up) {
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(ctx->device, &fi, nullptr, &up.fence);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &up.cmd;
    vkQueueSubmit(ctx->queue, 1, &si, up.fence); // no wait: the frame's barrier + queue order make it visible
    pendingUploads.push_back(up);
}

void VulkanRaster::Impl::WriteTextureDescriptor(uint32_t slot, VkImageView view) {
    VkDescriptorImageInfo info{textureSampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, texSet, 0, slot, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &info, nullptr, nullptr};
    vkUpdateDescriptorSets(ctx->device, 1, &w, 0, nullptr);
}

// Uploads a texture's CPU mip chain (async, fenced) and publishes it in the bindless array.
void VulkanRaster::Impl::EnsureTexture(TextureHandle handle) {
    if (handle == 0 || !textureLib || handle >= kMaxTextures) return;
    if (handle >= gpuTextures.size()) gpuTextures.resize(handle + 1);
    if (gpuTextures[handle].image) return;
    const Texture* t = textureLib->Get(handle);
    if (!t || t->mips.empty()) return;
    const VkFormat format = t->srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    vk::Image img = ctx->CreateTexture(static_cast<uint32_t>(t->mips[0].width), static_cast<uint32_t>(t->mips[0].height),
                                       static_cast<uint32_t>(t->mips.size()), format);
    if (!img.image) return;
    VkDeviceSize total = 0;
    for (const TextureMip& m : t->mips) total += m.rgba.size();
    PendingUpload up;
    up.staging = ctx->CreateBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vk::MemoryKind::Upload);
    std::vector<VkBufferImageCopy> regions;
    VkDeviceSize offset = 0;
    for (uint32_t i = 0; i < t->mips.size(); ++i) {
        std::memcpy(static_cast<uint8_t*>(up.staging.mapped) + offset, t->mips[i].rgba.data(), t->mips[i].rgba.size());
        VkBufferImageCopy r{};
        r.bufferOffset = offset;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
        r.imageExtent = {static_cast<uint32_t>(t->mips[i].width), static_cast<uint32_t>(t->mips[i].height), 1};
        regions.push_back(r);
        offset += t->mips[i].rgba.size();
    }
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = ctx->commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(ctx->device, &ai, &up.cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(up.cmd, &bi);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32_t>(t->mips.size()), 0, 1};
    vkCmdPipelineBarrier(up.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkCmdCopyBufferToImage(up.cmd, up.staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(regions.size()), regions.data());
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(up.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkEndCommandBuffer(up.cmd);
    stats.uploadedBytes += total;
    SubmitUpload(up);
    gpuTextures[handle] = img;
    WriteTextureDescriptor(handle, img.view);
    ++stats.residentTextures;
}

void VulkanRaster::Impl::PollUploads(bool wait) {
    for (size_t i = 0; i < pendingUploads.size();) {
        PendingUpload& u = pendingUploads[i];
        const VkResult r = wait ? vkWaitForFences(ctx->device, 1, &u.fence, VK_TRUE, UINT64_MAX) : vkGetFenceStatus(ctx->device, u.fence);
        if (r == VK_SUCCESS) {
            vkDestroyFence(ctx->device, u.fence, nullptr);
            vkFreeCommandBuffers(ctx->device, ctx->commandPool, 1, &u.cmd);
            ctx->DestroyBuffer(u.staging);
            pendingUploads.erase(pendingUploads.begin() + static_cast<std::ptrdiff_t>(i));
        } else ++i;
    }
    stats.pendingUploads = static_cast<uint32_t>(pendingUploads.size());
}

void VulkanRaster::Impl::EnsureMesh(MeshHandle handle, const MeshLibrary& meshes) {
    if (handle >= gpuMeshes.size()) gpuMeshes.resize(handle + 1);
    GpuMesh& m = gpuMeshes[handle];
    if (m.resident) return;
    const MeshData* data = meshes.GetData(handle);
    if (!data || data->vertices.empty() || data->indices.empty()) return;
    m.vertices = ctx->CreateBuffer(data->vertices.size() * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::GpuOnly);
    m.indices = ctx->CreateBuffer(data->indices.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::GpuOnly);
    if (!m.vertices.buffer || !m.indices.buffer) return;
    UploadBuffer(m.vertices, data->vertices.data(), data->vertices.size() * sizeof(Vertex));
    UploadBuffer(m.indices, data->indices.data(), data->indices.size() * sizeof(uint32_t));
    m.indexCount = static_cast<uint32_t>(data->indices.size());
    m.resident = true;
    ++stats.residentMeshes;
}

// ---------------------------------------------------------------------------------------------- swapchain
bool VulkanRaster::Impl::CreateSwapchain() {
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->physicalDevice, surface, &caps);
    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(window, &fbw, &fbh);
    if (fbw <= 0 || fbh <= 0) return false; // minimised
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->physicalDevice, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->physicalDevice, surface, &n, formats.data());
    VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : formats[0];
    for (const auto& f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) chosen = f; // UNORM: gamma is applied by the tonemap pass
    n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->physicalDevice, surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->physicalDevice, surface, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        for (VkPresentModeKHR pm : modes) if (pm == VK_PRESENT_MODE_MAILBOX_KHR) mode = pm;
        for (VkPresentModeKHR pm : modes) if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = pm;
    }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        extent.width = std::clamp(static_cast<uint32_t>(fbw), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(static_cast<uint32_t>(fbh), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    uint32_t imageCount = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);

    VkSwapchainKHR old = swapchain;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = imageCount;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = old;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(ctx->device, &ci, nullptr, &created) != VK_SUCCESS) return false;
    vkDeviceWaitIdle(ctx->device);
    for (VkImageView v : swapViews) vkDestroyImageView(ctx->device, v, nullptr);
    for (VkSemaphore s : renderDone) vkDestroySemaphore(ctx->device, s, nullptr);
    swapViews.clear();
    renderDone.clear();
    if (old) vkDestroySwapchainKHR(ctx->device, old, nullptr);
    swapchain = created;
    swapFormat = chosen.format;
    swapExtent = extent;
    n = 0;
    vkGetSwapchainImagesKHR(ctx->device, swapchain, &n, nullptr);
    swapImages.resize(n);
    vkGetSwapchainImagesKHR(ctx->device, swapchain, &n, swapImages.data());
    for (VkImage img : swapImages) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = img;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = swapFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(ctx->device, &vci, nullptr, &view);
        swapViews.push_back(view);
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore sem = VK_NULL_HANDLE;
        vkCreateSemaphore(ctx->device, &si, nullptr, &sem);
        renderDone.push_back(sem);
    }
    swapDirty = false;
    return true;
}

void VulkanRaster::Impl::DestroySwapchain() {
    if (!ctx || !ctx->Valid()) return;
    vkDeviceWaitIdle(ctx->device);
    for (VkImageView v : swapViews) vkDestroyImageView(ctx->device, v, nullptr);
    for (VkSemaphore s : renderDone) vkDestroySemaphore(ctx->device, s, nullptr);
    swapViews.clear();
    renderDone.clear();
    swapImages.clear();
    if (swapchain) vkDestroySwapchainKHR(ctx->device, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
    if (surface) vkDestroySurfaceKHR(ctx->instance, surface, nullptr);
    surface = VK_NULL_HANDLE;
    window = nullptr;
}

// ---------------------------------------------------------------------------------------------- frame
void VulkanRaster::Impl::CollectSlot(Slot& s) {
    if (!s.inFlight) return;
    vkWaitForFences(ctx->device, 1, &s.fence, VK_TRUE, UINT64_MAX);
    s.inFlight = false;
    if (s.commands.mapped && s.drawCount) {
        uint64_t visible = 0;
        const uint32_t* cmds = static_cast<const uint32_t*>(s.commands.mapped);
        for (uint32_t d = 0; d < s.drawCount; ++d) visible += cmds[d * 5 + 1];
        stats.drawn = static_cast<uint32_t>(visible);
        stats.culled = s.instanceCount - stats.drawn;
    } else {
        stats.drawn = 0;
        stats.culled = s.instanceCount;
    }
    if (s.timed) {
        uint64_t t[2] = {};
        if (vkGetQueryPoolResults(ctx->device, s.queries, 0, 2, sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            stats.gpuMs = static_cast<double>(t[1] - t[0]) * ctx->timestampPeriodNs * 1e-6;
    }
}

// CPU side of the particle system: spawn requests of emitters (continuous) and bursts (splashes, sparks) go to the slot's spawn
// buffers; the compute shader applies them and simulates the persistent particle buffer (same rules as the OpenGL path).
VulkanRaster::Impl::ParticleFrame VulkanRaster::Impl::PrepareParticles(Slot& slot, const EnvRenderSettings& e, const glm::vec3& cam) {
    using namespace envgeo;
    ParticleFrame pf;
    const uint32_t capacity = static_cast<uint32_t>(std::clamp(e.quality.maxParticles, 4096, 262144));
    if (capacity != particleCapacity || !particleBuffer.buffer) {
        vkDeviceWaitIdle(ctx->device);
        ctx->DestroyBuffer(particleBuffer);
        particleBuffer = ctx->CreateBuffer(static_cast<VkDeviceSize>(capacity) * kParticleFloats * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::GpuOnly);
        particleCapacity = capacity;
        particlePrecip = std::min(capacity / 2u, 40000u);
        particleRing = 0;
        particleReset = true;
    }
    pf.dt = std::clamp(e.realDt, 0.0f, 0.1f);
    particleSimTime += pf.dt;
    std::vector<float> spawnData;
    std::vector<uint32_t> spawnIndex;
    const int emitterSlots = static_cast<int>(particleCapacity) - static_cast<int>(particlePrecip);
    auto spawn = [&](int kind, const glm::vec3& pos, const glm::vec3& v, float size, float life, const glm::vec4& color, float gravity, int flags,
                     float growth, float drag, float wind) {
        if (emitterSlots <= 0 || spawnIndex.size() >= 8192) return;
        const float f[kParticleFloats] = {pos.x, pos.y, pos.z, life, v.x, v.y, v.z, size, color.r, color.g, color.b, color.a,
                                          static_cast<float>(kind), life, gravity, static_cast<float>(flags), growth, drag, wind, Rand01(particleRng)};
        spawnData.insert(spawnData.end(), f, f + kParticleFloats);
        spawnIndex.push_back(particlePrecip + particleRing);
        particleRing = (particleRing + 1) % static_cast<uint32_t>(emitterSlots);
    };
    auto jitter = [&](float amount) { return glm::vec3(Rand01(particleRng) - 0.5f, Rand01(particleRng) - 0.5f, Rand01(particleRng) - 0.5f) * 2.0f * amount; };
    for (const ParticleEmitterDesc& em : e.emitters) {
        if (!em.enabled || glm::distance(em.position, cam) > 250.0f) continue;
        const uint64_t key = (static_cast<uint64_t>(std::hash<std::string>{}(em.name)) * 31u) ^ static_cast<uint64_t>(std::hash<float>{}(em.position.x * 3.1f + em.position.z));
        float rate = em.rate;
        if (em.weatherScaled) rate *= std::clamp(e.rain + glm::length(e.wind) / 12.0f, 0.0f, 2.0f);
        float& acc = emitterAccum[key];
        acc += rate * pf.dt;
        const int n = std::min(static_cast<int>(acc), 400);
        acc -= static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            const glm::vec3 pos = em.position + jitter(1.0f) * em.areaHalfExtents;
            const glm::vec3 v = em.velocity + jitter(em.velocityJitter);
            spawn(3 + static_cast<int>(em.kind), pos, v, em.size * (0.7f + 0.6f * Rand01(particleRng)), em.lifetime * (0.7f + 0.6f * Rand01(particleRng)), em.color,
                  em.gravity, (em.collide ? 1 : 0) | (em.emissive ? 2 : 0), em.kind == ParticleKind::Sparks ? 0.0f : em.sizeGrowth, em.drag, em.windInfluence);
        }
    }
    if (emitterAccum.size() > 512) emitterAccum.clear();
    for (const ParticleBurst& b : e.bursts) {
        for (int i = 0; i < std::min(b.count, 400); ++i) {
            glm::vec3 v = b.velocity;
            if (b.kind == ParticleKind::Splash) {
                const float a = Rand01(particleRng) * 6.2832f, r = 0.4f + 1.4f * Rand01(particleRng);
                v += glm::vec3(std::cos(a) * r, Rand01(particleRng) * 1.5f, std::sin(a) * r);
                spawn(7, b.position + jitter(0.1f), v, b.size * (0.6f + 0.8f * Rand01(particleRng)), 0.5f + 0.6f * Rand01(particleRng), b.color, 1.0f, 1, 0.0f, 0.4f, 0.2f);
            } else {
                v += jitter(1.0f);
                spawn(3 + static_cast<int>(b.kind), b.position + jitter(0.2f), v, b.size, 1.0f + Rand01(particleRng), b.color,
                      b.kind == ParticleKind::Sparks ? 1.0f : 0.0f, b.kind == ParticleKind::Sparks ? 3 : 0, 0.1f, 0.5f, 0.5f);
            }
        }
    }
    pf.spawnCount = static_cast<uint32_t>(spawnIndex.size());
    EnsureBuffer(slot.spawnData, std::max<size_t>(spawnData.size() * sizeof(float), 256), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.spawnIdx, std::max<size_t>(spawnIndex.size() * sizeof(uint32_t), 256), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    if (!spawnData.empty() && slot.spawnData.mapped && slot.spawnIdx.mapped) {
        std::memcpy(slot.spawnData.mapped, spawnData.data(), spawnData.size() * sizeof(float));
        std::memcpy(slot.spawnIdx.mapped, spawnIndex.data(), spawnIndex.size() * sizeof(uint32_t));
    } else {
        pf.spawnCount = 0;
    }
    const float precipAmount = std::clamp(std::max(e.rain, e.snow * 1.3f), 0.0f, 1.0f);
    pf.active = static_cast<uint32_t>(static_cast<float>(particlePrecip) * precipAmount * std::clamp(e.quality.renderScale * 1.5f, 0.4f, 1.0f));
    stats.particles = particleCapacity;
    stats.precipitation = pf.active;
    stats.emitterSpawns = pf.spawnCount;
    return pf;
}

bool VulkanRaster::Impl::RenderFrame(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                                     const LightingSettings& lighting, uint32_t width, uint32_t height, bool cull, Output output,
                                     std::vector<uint8_t>* rgba) {
    using clock = std::chrono::steady_clock;
    const auto cpuStart = clock::now();
    if (!stats.available || width == 0 || height == 0) return false;
    Slot& slot = slots[frameIndex % kFramesInFlight];
    CollectSlot(slot);
    PollUploads(false);
    slot.descriptors.Reset();

    // ---- swapchain image --------------------------------------------------------------------------------
    uint32_t imageIndex = 0;
    if (output == Output::Swapchain) {
        if (!swapchain || swapDirty) { if (!CreateSwapchain()) return false; }
        const VkResult r = vkAcquireNextImageKHR(ctx->device, swapchain, UINT64_MAX, slot.acquire, VK_NULL_HANDLE, &imageIndex);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { swapDirty = true; return false; }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return false;
        width = swapExtent.width;
        height = swapExtent.height;
    }
    const uint32_t outW = width, outH = height;                       // swapchain size
    const bool viewportMode = output == Output::Swapchain && vpW > 0; // scene -> viewport image, UI -> swapchain
    if (viewportMode) { width = vpW; height = vpH; }
    const bool toLdr = output == Output::Offscreen || viewportMode;

    // ---- build instances, sorted per draw ---------------------------------------------------------------
    struct Item { uint32_t key; uint32_t command; };
    std::vector<Item> items;
    items.reserve(commands.size());
    stats.submitted = static_cast<uint32_t>(commands.size());
    stats.skipped = 0;
    uint64_t skinnedVertices = 0;
    for (uint32_t i = 0; i < commands.size(); ++i) {
        const DrawCommand& c = commands[i];
        const Mesh* mesh = meshes.Get(c.mesh);
        if (!mesh) continue;
        if (c.skinned && (!c.skinned->vertices || c.skinned->vertices->empty())) { ++stats.skipped; continue; }
        EnsureMesh(c.mesh, meshes);
        if (c.mesh >= gpuMeshes.size() || !gpuMeshes[c.mesh].resident) continue;
        const Material& mat = c.material;
        EnsureTexture(mat.baseColorTexture);
        EnsureTexture(mat.metallicRoughnessTexture);
        EnsureTexture(mat.normalTexture);
        EnsureTexture(mat.emissiveTexture);
        if (c.skinned) {
            skinnedVertices += c.skinned->vertices->size();
            items.push_back({0x80000000u | i, i}); // every skinned instance is its own draw (own vertex range)
        } else {
            items.push_back({(c.mesh << 1) | (mat.doubleSided ? 1u : 0u), i});
        }
    }
    EnsureBuffer(slot.dynamicVertices, std::max<uint64_t>(skinnedVertices, 1) * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vk::MemoryKind::Upload);
    if (!slot.dynamicVertices.buffer) return false;
    uint32_t dynamicCursor = 0;
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.key < b.key; });

    std::vector<InstanceGpu> inst(items.size());
    std::vector<DrawInfo> draws;
    std::vector<AABB> worldBounds(items.size());
    uint32_t lastKey = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < items.size(); ++i) {
        const DrawCommand& c = commands[items[i].command];
        const Mesh& mesh = *meshes.Get(c.mesh);
        InstanceGpu& g = inst[i];
        g.model = c.model;
        const glm::mat3 nm = glm::inverseTranspose(glm::mat3(c.model));
        g.normalCol0 = glm::vec4(nm[0], 0.0f);
        g.normalCol1 = glm::vec4(nm[1], 0.0f);
        g.normalCol2 = glm::vec4(nm[2], 0.0f);
        g.albedoMetal = glm::vec4(c.material.albedo, c.material.metallic);
        g.emissiveRough = glm::vec4(c.material.emissive, c.material.roughness);
        g.params = glm::vec4(c.material.checkerScale, c.material.alpha, 0.0f, 0.0f);
        const AABB world = c.Bounds(mesh).Transformed(c.model);
        worldBounds[i] = world;
        g.boundsCenter = glm::vec4((world.min + world.max) * 0.5f, 0.0f);
        g.boundsExtent = glm::vec4((world.max - world.min) * 0.5f, 0.0f);
        g.tex = glm::uvec4(c.material.baseColorTexture, c.material.metallicRoughnessTexture, c.material.normalTexture, c.material.emissiveTexture);
        g.params.z = c.material.normalScale;
        g.params.w = c.material.alphaCutoff;
        if (items[i].key != lastKey) {
            DrawInfo d{c.mesh, c.material.doubleSided, i, 0};
            if (c.skinned) {
                d.skinned = true;
                d.vertexBase = dynamicCursor;
                const auto& v = *c.skinned->vertices;
                std::memcpy(static_cast<Vertex*>(slot.dynamicVertices.mapped) + dynamicCursor, v.data(), v.size() * sizeof(Vertex));
                dynamicCursor += static_cast<uint32_t>(v.size());
            }
            draws.push_back(d);
            lastKey = items[i].key;
        }
        g.info = glm::uvec4(static_cast<uint32_t>(draws.size() - 1), 0, 0, 0);
        ++draws.back().count;
    }
    const uint32_t instanceCount = static_cast<uint32_t>(inst.size());
    const uint32_t drawCount = static_cast<uint32_t>(draws.size());

    // ---- frame uniforms -----------------------------------------------------------------------------------
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const glm::mat4 glViewProj = camera.Projection(aspect) * camera.View();
    const glm::mat4 zRemap(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0.5f, 1); // GL clip z [-1,1] -> Vulkan [0,1]
    Frustum frustum;
    frustum.Extract(glViewProj);
    const bool taaOn = taaEnabled && !(output == Output::Swapchain && ptPixels && ptSrcW > 0 && ptSrcH > 0);
    stats.taa = taaOn;
    const bool aoOn = post.ssao && !(output == Output::Swapchain && ptPixels && ptSrcW > 0 && ptSrcH > 0);
    const bool depthCopyOn = taaOn || aoOn;
    const bool postOn = (post.bloom || post.autoExposure) && !(output == Output::Swapchain && ptPixels && ptSrcW > 0 && ptSrcH > 0);
    stats.bloomLevels = postOn ? 5 : 0;
    FrameUbo ubo{};
    ubo.viewProj = zRemap * glViewProj;
    if (taaOn) { // sub-pixel jitter (Halton 2,3 over 8 frames) in clip space
        const auto halton = [](uint32_t i, uint32_t base) { float f = 1.0f, r = 0.0f; while (i) { f /= static_cast<float>(base); r += f * static_cast<float>(i % base); i /= base; } return r; };
        const uint32_t n = static_cast<uint32_t>(frameIndex % 8) + 1;
        glm::mat4 jitter(1.0f);
        jitter[3][0] = (halton(n, 2) - 0.5f) * 2.0f / static_cast<float>(width);
        jitter[3][1] = (halton(n, 3) - 0.5f) * 2.0f / static_cast<float>(height);
        ubo.viewProj = jitter * ubo.viewProj;
    }
    ubo.invViewProj = glm::inverse(glViewProj);
    ubo.cameraFog = glm::vec4(camera.position, lighting.fogDensity);
    ubo.sunDirInt = glm::vec4(glm::normalize(lighting.sunDirection), lighting.sunIntensity);
    ubo.sunColorExp = glm::vec4(lighting.sunColor, lighting.exposure);
    ubo.skyZenith = glm::vec4(lighting.skyZenith, 0.0f);
    ubo.skyHorizon = glm::vec4(lighting.skyHorizon, 0.0f);
    ubo.groundAmb = glm::vec4(lighting.groundColor, lighting.ambientIntensity);
    for (int p = 0; p < 6; ++p) ubo.planes[p] = cull ? frustum.planes[p] : glm::vec4(0, 0, 0, 1);
    ubo.counts = glm::uvec4(instanceCount, 0, 0, 0);
    const glm::mat4 lightVp = zRemap * lightViewProjGl;
    ubo.lightViewProj = lightVp;
    ubo.shadowParams = glm::vec4(shadowsEnabled ? 1.0f : 0.0f, 1.0f / static_cast<float>(shadowSize), postOn && post.bloom ? post.bloomIntensity : 0.0f, postOn && post.autoExposure ? 1.0f : 0.0f);

    // ---- shadow caster lists: CPU-culled against the light frustum, one range per draw (same layout as the camera list) ----
    EnsureBuffer(slot.shadowVisible, std::max<size_t>(inst.size(), 1) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.shadowCommands, std::max<size_t>(draws.size(), 1) * 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, vk::MemoryKind::Upload);
    if (!slot.shadowVisible.buffer || !slot.shadowCommands.buffer) return false;
    std::vector<uint32_t> shadowCounts(draws.size(), 0);
    stats.shadowCasters = 0;
    if (shadowsEnabled) {
        Frustum lightFrustum;
        lightFrustum.Extract(lightViewProjGl);
        uint32_t* sv = static_cast<uint32_t*>(slot.shadowVisible.mapped);
        for (uint32_t d = 0; d < drawCount; ++d)
            for (uint32_t k = 0; k < draws[d].count; ++k) {
                const uint32_t i = draws[d].first + k;
                if (!commands[items[i].command].castShadows) continue;
                if (!lightFrustum.IntersectsAABB(worldBounds[i].min, worldBounds[i].max)) continue;
                sv[draws[d].first + shadowCounts[d]++] = i;
                ++stats.shadowCasters;
            }
    }
    {
        uint32_t* sc = static_cast<uint32_t*>(slot.shadowCommands.mapped);
        for (uint32_t d = 0; d < drawCount; ++d) {
            sc[d * 5 + 0] = gpuMeshes[draws[d].mesh].indexCount;
            sc[d * 5 + 1] = shadowCounts[d];
            sc[d * 5 + 2] = 0;
            sc[d * 5 + 3] = draws[d].vertexBase;
            sc[d * 5 + 4] = draws[d].first;
        }
    }

    EnsureBuffer(slot.instances, std::max<size_t>(inst.size(), 1) * sizeof(InstanceGpu), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.commands, std::max<size_t>(draws.size(), 1) * 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, vk::MemoryKind::Readback);
    EnsureBuffer(slot.visible, std::max<size_t>(inst.size(), 1) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::GpuOnly);
    if (!slot.ubo.buffer) slot.ubo = ctx->CreateBuffer(sizeof(FrameUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, vk::MemoryKind::Upload);
    if (!slot.instances.buffer || !slot.commands.buffer || !slot.visible.buffer || !slot.ubo.buffer) return false;
    if (!inst.empty()) std::memcpy(slot.instances.mapped, inst.data(), inst.size() * sizeof(InstanceGpu));
    {
        uint32_t* cmds = static_cast<uint32_t*>(slot.commands.mapped);
        for (uint32_t d = 0; d < drawCount; ++d) {
            cmds[d * 5 + 0] = gpuMeshes[draws[d].mesh].indexCount;
            cmds[d * 5 + 1] = 0; // instanceCount: incremented by the culling shader
            cmds[d * 5 + 2] = 0;
            cmds[d * 5 + 3] = draws[d].vertexBase; // baseVertex into the dynamic buffer for skinned draws
            cmds[d * 5 + 4] = draws[d].first;
        }
    }
    std::memcpy(slot.ubo.mapped, &ubo, sizeof(ubo));
    slot.drawCount = drawCount;
    slot.instanceCount = instanceCount;

    if (!shadowMap.image || shadowMapSize != static_cast<uint32_t>(shadowSize)) {
        vkDeviceWaitIdle(ctx->device);
        ctx->DestroyImage(shadowMap);
        shadowMap = CreateTarget(static_cast<uint32_t>(shadowSize), static_cast<uint32_t>(shadowSize), kDepthFormat,
                                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        shadowMapSize = static_cast<uint32_t>(shadowSize);
    }
    EnsureTargets(width, height, toLdr);
    if (!exposureBuf.buffer) {
        exposureBuf = ctx->CreateBuffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::Readback); // the GPU writes it, the host reads the state for the stats
        exposureInit = false;
        if (!exposureBuf.buffer) return false;
    }
    if (exposureBuf.mapped && exposureInit) { stats.exposure = static_cast<const float*>(exposureBuf.mapped)[0]; stats.averageLuminance = static_cast<const float*>(exposureBuf.mapped)[1]; }
    if (postOn && (!bloomImg[0].image || bloomW != width || bloomH != height)) {
        vkDeviceWaitIdle(ctx->device);
        for (uint32_t i = 0; i < 5; ++i) {
            ctx->DestroyImage(bloomImg[i]);
            bloomImg[i] = CreateTarget(std::max(width >> (i + 1), 1u), std::max(height >> (i + 1), 1u), kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
            if (!bloomImg[i].image) return false;
        }
        bloomW = width; bloomH = height;
    }
    if (depthCopyOn && (!taaHistory.image || taaW != width || taaH != height)) {
        vkDeviceWaitIdle(ctx->device);
        ctx->DestroyImage(taaHistory);
        ctx->DestroyImage(taaOut);
        ctx->DestroyImage(taaDepth);
        taaHistory = CreateTarget(width, height, kHdrFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        taaOut = CreateTarget(width, height, kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        taaDepth = CreateTarget(width, height, kDepthFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        taaW = width; taaH = height;
        taaHistoryValid = false;
        if (!taaHistory.image || !taaOut.image || !taaDepth.image) return false;
    }
    const bool capture = output == Output::Swapchain && rgba != nullptr; // read the presented frame back
    if (capture && (!captureBuffer.buffer || captureBuffer.size < static_cast<VkDeviceSize>(outW) * outH * 4)) {
        ctx->DestroyBuffer(captureBuffer);
        captureBuffer = ctx->CreateBuffer(static_cast<VkDeviceSize>(outW) * outH * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::Readback);
    }
    if (!hdr.image || !depth.image || (toLdr && (!ldr.image || !readback.buffer)) || (capture && !captureBuffer.buffer)) return false;
    if (viewportMode && ldr.view != vpView) return false; // SetEditorViewport must run after the last resize
    const bool overlay = output == Output::Swapchain && drawImGui && imguiReady;
    // path traced frame -> texture (re-uploaded when a newer frame arrived)
    const bool ptOn = output == Output::Swapchain && ptPixels && ptSrcW > 0 && ptSrcH > 0;
    bool ptUpload = false;
    if (ptOn) {
        if (!ptImage.image || ptW != ptSrcW || ptH != ptSrcH) {
            vkDeviceWaitIdle(ctx->device);
            ctx->DestroyImage(ptImage);
            ptImage = CreateTarget(ptSrcW, ptSrcH, kOffscreenFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
            ptW = ptSrcW; ptH = ptSrcH; ptInShaderRead = false; ptUploaded = 0;
        }
        if (!ptImage.image) return false;
        if (ptSeq != ptUploaded || !ptInShaderRead) {
            EnsureBuffer(slot.ptStaging, static_cast<VkDeviceSize>(ptW) * ptH * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vk::MemoryKind::Upload);
            if (!slot.ptStaging.buffer) return false;
            std::memcpy(slot.ptStaging.mapped, ptPixels, static_cast<size_t>(ptW) * ptH * 4);
            ptUpload = true;
            ptUploaded = ptSeq;
        }
    }

    // ---- environment inputs -------------------------------------------------------------------------------
    const EnvRenderSettings* env = environment;
    const bool envOn = env != nullptr;
    stats.environment = envOn;
    stats.vegetationDraws = stats.grassInstances = stats.bushInstances = stats.treeInstances = stats.waterBodies = stats.particles = stats.precipitation = stats.emitterSpawns = 0;
    struct VegDraw { MeshHandle mesh; uint32_t kind; float maxDistance; uint32_t first, count; };
    std::vector<VegDraw> vegDraws, vegShadowDraws;
    std::vector<uint32_t> waterDraws;
    bool fieldPresent = false, particlesOn = false;
    ParticleFrame pf;
    if (!dummyBuffer.buffer) dummyBuffer = ctx->CreateBuffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::GpuOnly);
    EnsureBuffer(slot.spawnData, 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.spawnIdx, 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.envUbo, sizeof(EnvUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, vk::MemoryKind::Upload);
    constexpr uint32_t kClusters = 16 * 9 * 24, kClusterStride = 65, kMaxLights = 256, kLightHeader = 352 + kSunCascades * 64 + kMaxDecals * 112;
    EnsureBuffer(slot.lightData, kLightHeader + kMaxLights * 64ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
    EnsureBuffer(slot.clusterData, kClusters * kClusterStride * 4ull, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::GpuOnly);
    if (!slot.lightData.buffer || !slot.clusterData.buffer) return false;
    const uint32_t lightCount = static_cast<uint32_t>(localLights.size());

    // Image based lighting resources (created on first use).
    const bool iblOn = post.ibl && !ptOn;
    if (iblOn && !iblMap.image) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        ici.extent = {kIblWidth, kIblHeight, 1};
        ici.mipLevels = kIblMips;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        iblMap.format = ici.format;
        if (vmaCreateImage(ctx->allocator, &ici, &aci, &iblMap.image, &iblMap.allocation, nullptr) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = iblMap.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = ici.format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kIblMips, 0, 1};
        vkCreateImageView(ctx->device, &vci, nullptr, &iblMap.view);
        for (uint32_t k = 0; k < kIblMips; ++k) {
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, k, 1, 0, 1};
            vkCreateImageView(ctx->device, &vci, nullptr, &iblMipViews[k]);
        }
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = VK_LOD_CLAMP_NONE;
        vkCreateSampler(ctx->device, &sci, nullptr, &iblSampler);
        iblInit = false;
    }
    stats.ibl = iblOn;
    const uint32_t decalCount = static_cast<uint32_t>(std::min<size_t>(decalList.size(), kMaxDecals));
    stats.decals = decalCount;
    for (uint32_t i = 0; i < decalCount; ++i) EnsureTexture(decalList[i].texture);

    // Spot shadows: the nearest shadow casting spots get one layer of the depth array each.
    if (!spotShadow.image) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = kDepthFormat;
        ici.extent = {kSpotShadowSize, kSpotShadowSize, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = kShadowLayers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        spotShadow.format = kDepthFormat;
        if (vmaCreateImage(ctx->allocator, &ici, &aci, &spotShadow.image, &spotShadow.allocation, nullptr) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = spotShadow.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vci.format = kDepthFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, kShadowLayers};
        vkCreateImageView(ctx->device, &vci, nullptr, &spotShadow.view);
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        for (uint32_t k = 0; k < kShadowLayers; ++k) {
            vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, k, 1};
            vkCreateImageView(ctx->device, &vci, nullptr, &spotLayerViews[k]);
        }
    }
    glm::mat4 spotVP[kShadowLayers], spotGl[kShadowLayers];
    for (uint32_t k = 0; k < kShadowLayers; ++k) spotVP[k] = spotGl[k] = glm::mat4(1.0f);
    std::vector<int> lightLayer(lightCount, -1);
    uint32_t spotCount = 0;
    {
        std::vector<std::pair<float, uint32_t>> candidates;
        for (uint32_t i = 0; i < lightCount; ++i) {
            const LocalLight& l = localLights[i];
            if (!l.spot || !l.castShadow || !shadowsEnabled) continue;
            const glm::vec3 d = glm::vec3(l.position[0], l.position[1], l.position[2]) - camera.position;
            candidates.emplace_back(glm::dot(d, d), i);
        }
        std::sort(candidates.begin(), candidates.end());
        for (size_t c = 0; c < candidates.size() && spotCount < kSpotShadows; ++c) {
            const LocalLight& l = localLights[candidates[c].second];
            const glm::vec3 pos(l.position[0], l.position[1], l.position[2]);
            glm::vec3 dir(l.direction[0], l.direction[1], l.direction[2]);
            dir = glm::length(dir) > 1e-6f ? glm::normalize(dir) : glm::vec3(0, -1, 0);
            const glm::vec3 up = std::abs(dir.y) > 0.95f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
            const glm::mat4 view = glm::lookAt(pos, pos + dir, up);
            const float fov = std::min(l.outerAngle * 2.0f + 0.05f, 3.0f);
            spotVP[spotCount] = glm::perspectiveRH_ZO(fov, 1.0f, 0.1f, std::max(l.radius, 0.5f)) * view;
            spotGl[spotCount] = glm::perspectiveRH_NO(fov, 1.0f, 0.1f, std::max(l.radius, 0.5f)) * view;
            lightLayer[candidates[c].second] = static_cast<int>(spotCount++);
        }
    }
    stats.shadowedLights = spotCount;
    // Sun cascades: two sharp orthographic maps around what the camera looks at (14 m and 40 m half width); the large sun map
    // stays as the outer cascade. The box is snapped to whole texels in light space so edges do not shimmer as the camera moves.
    uint32_t cascadeCount = 0;
    const glm::vec3 toSun = glm::normalize(lighting.sunDirection);
    if (shadowsEnabled && lighting.sunIntensity > 0.0f && toSun.y > 0.02f) {
        const glm::vec3 ahead = glm::normalize(camera.target - camera.position);
        const glm::mat4 lightView = glm::lookAt(toSun, glm::vec3(0.0f), std::abs(toSun.y) > 0.95f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0));
        const float halfWidth[kSunCascades] = {14.0f, 40.0f};
        for (uint32_t c = 0; c < kSunCascades; ++c) {
            const float r = halfWidth[c], texel = 2.0f * r / static_cast<float>(kSpotShadowSize), reach = 250.0f;
            glm::vec3 centre = glm::vec3(lightView * glm::vec4(camera.position + ahead * (r * 0.8f), 1.0f));
            centre.x = std::floor(centre.x / texel) * texel;
            centre.y = std::floor(centre.y / texel) * texel;
            const uint32_t k = kSpotShadows + c;
            spotVP[k] = glm::orthoRH_ZO(centre.x - r, centre.x + r, centre.y - r, centre.y + r, -centre.z - reach, -centre.z + reach) * lightView;
            spotGl[k] = glm::orthoRH_NO(centre.x - r, centre.x + r, centre.y - r, centre.y + r, -centre.z - reach, -centre.z + reach) * lightView;
        }
        cascadeCount = kSunCascades;
    }
    stats.sunCascades = cascadeCount;
    std::vector<uint32_t> shadowLayers;
    for (uint32_t k = 0; k < spotCount; ++k) shadowLayers.push_back(k);
    for (uint32_t c = 0; c < cascadeCount; ++c) shadowLayers.push_back(kSpotShadows + c);
    {   // caster lists and frame data copies per spot (same layout as the sun's; instance ranges offset per spot)
        const size_t n = std::max<size_t>(inst.size(), 1);
        EnsureBuffer(slot.spotVisible, n * kShadowLayers * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vk::MemoryKind::Upload);
        EnsureBuffer(slot.spotCommands, std::max<size_t>(draws.size(), 1) * kShadowLayers * 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, vk::MemoryKind::Upload);
        EnsureBuffer(slot.spotUbo, 512ull * kShadowLayers, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, vk::MemoryKind::Upload);
        if (!slot.spotVisible.buffer || !slot.spotCommands.buffer || !slot.spotUbo.buffer) return false;
        uint32_t* sv = static_cast<uint32_t*>(slot.spotVisible.mapped);
        uint32_t* sc = static_cast<uint32_t*>(slot.spotCommands.mapped);
        for (uint32_t k : shadowLayers) {
            Frustum fr;
            fr.Extract(spotGl[k]);
            std::vector<uint32_t> counts(draws.size(), 0);
            for (uint32_t d = 0; d < drawCount; ++d)
                for (uint32_t q = 0; q < draws[d].count; ++q) {
                    const uint32_t i = draws[d].first + q;
                    if (!commands[items[i].command].castShadows) continue;
                    if (!fr.IntersectsAABB(worldBounds[i].min, worldBounds[i].max)) continue;
                    sv[k * n + draws[d].first + counts[d]++] = i;
                }
            for (uint32_t d = 0; d < drawCount; ++d) {
                uint32_t* c = sc + (static_cast<size_t>(k) * drawCount + d) * 5;
                c[0] = gpuMeshes[draws[d].mesh].indexCount;
                c[1] = counts[d];
                c[2] = 0;
                c[3] = draws[d].vertexBase;
                c[4] = static_cast<uint32_t>(k * n) + draws[d].first;
            }
            FrameUbo copy = ubo;
            copy.lightViewProj = spotVP[k];
            std::memcpy(static_cast<uint8_t*>(slot.spotUbo.mapped) + 512ull * k, &copy, sizeof(copy));
        }
    }
    {   // header {count}, {width, height, near, far}, 4 spot matrices, then 4 vec4 per light
        float* f = static_cast<float*>(slot.lightData.mapped);
        reinterpret_cast<uint32_t*>(f)[0] = lightCount;
        reinterpret_cast<uint32_t*>(f)[1] = cascadeCount;
        reinterpret_cast<uint32_t*>(f)[2] = decalCount;
        reinterpret_cast<uint32_t*>(f)[3] = (iblOn ? 1u : 0u) | (ptOn ? 2u : 0u);
        for (uint32_t i = 0; i < decalCount; ++i) {
            const Decal& d = decalList[i];
            glm::mat4 world;
            std::memcpy(&world[0][0], d.transform, sizeof(world));
            const glm::mat4 toDecal = glm::inverse(world);
            const glm::vec3 axis = glm::normalize(glm::vec3(world[1]));
            float* o = f + 24 + 16 * kShadowLayers + i * 28;
            std::memcpy(o, &toDecal[0][0], 64);
            std::memcpy(o + 16, d.color, 16);
            o[20] = axis.x; o[21] = axis.y; o[22] = axis.z; o[23] = d.roughness;
            const uint32_t tex[4] = {d.texture < kMaxTextures ? d.texture : 0u, 0, 0, 0};
            std::memcpy(o + 24, tex, 16);
        }
        f[4] = static_cast<float>(width); f[5] = static_cast<float>(height);
        f[6] = std::max(camera.nearPlane, 0.01f); f[7] = std::min(camera.farPlane, 300.0f);
        const glm::mat4 prev = havePrevViewProj ? prevViewProj : zRemap * glViewProj;
        std::memcpy(f + 8, &prev, sizeof(prev));
        std::memcpy(f + 24, spotVP, sizeof(spotVP));
        for (uint32_t i = 0; i < lightCount; ++i) {
            const LocalLight& l = localLights[i];
            float* o = f + kLightHeader / 4 + i * 16;
            o[0] = l.position[0]; o[1] = l.position[1]; o[2] = l.position[2]; o[3] = std::max(l.radius, 0.01f);
            o[4] = l.color[0] * l.intensity; o[5] = l.color[1] * l.intensity; o[6] = l.color[2] * l.intensity; o[7] = 0.0f;
            const float dl = std::sqrt(l.direction[0] * l.direction[0] + l.direction[1] * l.direction[1] + l.direction[2] * l.direction[2]);
            o[8] = l.direction[0] / std::max(dl, 1e-6f); o[9] = l.direction[1] / std::max(dl, 1e-6f); o[10] = l.direction[2] / std::max(dl, 1e-6f);
            o[11] = l.spot ? std::cos(l.outerAngle) : -2.0f;
            o[12] = std::cos(l.innerAngle); o[13] = static_cast<float>(lightLayer[i]); o[14] = 0.0f; o[15] = 0.0f;
        }
    }
    stats.localLights = lightCount;
    if (!slot.envUbo.buffer || !dummyBuffer.buffer || !slot.spawnData.buffer || !slot.spawnIdx.buffer) return false;
    EnvUbo eu{};
    eu.view = camera.View();
    eu.proj = camera.Projection(aspect);
    eu.invProj = glm::inverse(eu.proj);
    eu.screen = glm::vec4(static_cast<float>(width), static_cast<float>(height), 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    if (envOn) {
        const EnvRenderSettings& e = *env;
        EnsureEnvironmentResources(width, height);
        if (!hdrCopy.image || !depthCopy.image || !waterVertices.buffer) return false;
        // vegetation: clusters are rebuilt when the version changes; every slot copies the packed instances when it is idle
        if (e.vegetation && vegMeshesValid) {
            for (MeshHandle h : {vegMeshes.grass, vegMeshes.bush, vegMeshes.trunk, vegMeshes.canopy, vegMeshes.canopyLow}) EnsureMesh(h, meshes);
            if (e.vegetationVersion != vegVersion) {
                envgeo::BuildVegetationClusters(e, vegData, vegClusters);
                vegVersion = e.vegetationVersion;
            }
            if (!vegData.empty() && slot.vegVersion != vegVersion) {
                EnsureBuffer(slot.vegBuffer, vegData.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vk::MemoryKind::Upload);
                if (!slot.vegBuffer.buffer) return false;
                std::memcpy(slot.vegBuffer.mapped, vegData.data(), vegData.size() * sizeof(float));
                slot.vegVersion = vegVersion;
            }
            const QualitySettings& q = e.quality;
            const glm::vec2 cam2(camera.position.x, camera.position.z);
            Frustum lightFrustum;
            lightFrustum.Extract(lightViewProjGl);
            for (const envgeo::VegetationCluster& c : vegClusters) {
                const float maxD = c.kind == 0 ? q.grassDistance : c.kind == 1 ? std::min(q.treeDistance, 220.0f) : q.treeDistance;
                const glm::vec2 closest = glm::clamp(cam2, glm::vec2(c.min.x, c.min.z), glm::vec2(c.max.x, c.max.z));
                const float d = glm::distance(closest, cam2);
                if (d <= maxD && frustum.IntersectsAABB(c.min, c.max)) {
                    if (c.kind == 0) { vegDraws.push_back({vegMeshes.grass, 0, maxD, c.first, c.count}); stats.grassInstances += c.count; }
                    else if (c.kind == 1) { vegDraws.push_back({vegMeshes.bush, 1, maxD, c.first, c.count}); stats.bushInstances += c.count; }
                    else {
                        vegDraws.push_back({vegMeshes.trunk, 2, maxD, c.first, c.count});
                        vegDraws.push_back({d < 110.0f ? vegMeshes.canopy : vegMeshes.canopyLow, 3, maxD, c.first, c.count});
                        stats.treeInstances += c.count;
                    }
                }
                if (shadowsEnabled && c.kind != 0 && lightFrustum.IntersectsAABB(c.min, c.max)) {
                    if (c.kind == 1) vegShadowDraws.push_back({vegMeshes.bush, 1, maxD, c.first, c.count});
                    else { vegShadowDraws.push_back({vegMeshes.trunk, 2, maxD, c.first, c.count}); vegShadowDraws.push_back({vegMeshes.canopyLow, 3, maxD, c.first, c.count}); }
                }
            }
            stats.vegetationDraws = static_cast<uint32_t>(vegDraws.size());
        } else {
            vegClusters.clear();
            vegData.clear();
            vegVersion = ~0ull;
        }
        // surface field (wetness, puddles, snow, ground height), uploaded every frame into the slot's own image
        if (e.field && e.fieldSize > 0) {
            const uint32_t n = static_cast<uint32_t>(e.fieldSize);
            if (!slot.fieldImage.image || slot.fieldSize != n) {
                ctx->DestroyImage(slot.fieldImage);
                slot.fieldImage = CreateTarget(n, n, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
                slot.fieldSize = n;
            }
            EnsureBuffer(slot.fieldStaging, static_cast<VkDeviceSize>(n) * n * 8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vk::MemoryKind::Upload);
            if (slot.fieldImage.image && slot.fieldStaging.buffer) {
                std::memcpy(slot.fieldStaging.mapped, e.field, static_cast<size_t>(n) * n * 8);
                fieldPresent = true;
            }
        }
        pf = PrepareParticles(slot, e, camera.position);
        particlesOn = particleBuffer.buffer != VK_NULL_HANDLE;
        // water bodies in view
        for (uint32_t i = 0; i < e.water.size() && i < kMaxWaterBodies; ++i) {
            const EnvWaterBody& w = e.water[i];
            WaterBodyGpu& g = eu.water[i];
            g.bounds = glm::vec4(w.min, w.max);
            g.levelTurb = glm::vec4(w.level, w.turbidity, w.flow);
            g.absorption = glm::vec4(w.absorption, 0.0f);
            g.scatter = glm::vec4(w.scatter, 0.0f);
            for (size_t k = 0; k < 4 && k < w.waves.size(); ++k) {
                g.waveA[k] = glm::vec4(w.waves[k].direction, w.waves[k].amplitude, w.waves[k].wavelength);
                g.waveB[k] = glm::vec4(w.waves[k].steepness, w.waves[k].speed, 0.0f, 0.0f);
            }
            if (frustum.IntersectsAABB(glm::vec3(w.min.x, w.level - 2.0f, w.min.y), glm::vec3(w.max.x, w.level + 2.0f, w.max.y))) {
                waterDraws.push_back(i);
                ++stats.waterBodies;
            }
        }
        eu.flags = glm::vec4(1.0f, e.debugField ? 1.0f : 0.0f, e.quality.screenSpaceReflections ? 1.0f : 0.0f, e.underwater ? 1.0f : 0.0f);
        eu.fieldParams = fieldPresent ? glm::vec4(e.fieldOrigin, e.fieldCell, static_cast<float>(e.fieldSize)) : glm::vec4(0.0f);
        eu.envGlobal = glm::vec4(e.globalWetness, e.globalSnow, e.rain, e.realTime);
        eu.wind = glm::vec4(e.wind, 0.0f);
        for (size_t i = 0; i < 16; ++i) eu.layerColor[i] = i < e.vegetationLayers.size() ? glm::vec4(e.vegetationLayers[i].color, 1.0f) : glm::vec4(0.3f, 0.45f, 0.15f, 1.0f);
        eu.sunDirStrength = glm::vec4(glm::normalize(e.sunDirection), e.sunStrength);
        eu.moonDirStrength = glm::vec4(glm::normalize(e.moonDirection), e.moonStrength);
        eu.sunColorPhase = glm::vec4(e.sunColor, e.moonPhase);
        eu.skyA = glm::vec4(e.starVisibility, e.cloudCover, e.cloudDarkness, e.haze);
        eu.skyB = glm::vec4(e.gameTime, e.lightning, e.nightBrightness, 0.0f);
        eu.cloudOffset = glm::vec4(e.cloudOffset, 0.0f, 0.0f);
        eu.fogColorDensity = glm::vec4(e.fogColor, e.fogDensity);
        eu.fogParams = glm::vec4(e.fogHeightFalloff, e.fogBaseHeight, e.volumetricStrength, static_cast<float>(std::clamp(e.quality.volumetricSteps, 4, 96)));
        const uint32_t fogCount = static_cast<uint32_t>(std::min<size_t>(e.fogVolumes.size(), 8));
        eu.compParams = glm::vec4(150.0f, shadowsEnabled ? 1.0f : 0.0f, static_cast<float>(fogCount), 0.0f);
        for (uint32_t i = 0; i < fogCount; ++i) {
            eu.fogMin[i] = glm::vec4(e.fogVolumes[i].min, e.fogVolumes[i].density);
            eu.fogMax[i] = glm::vec4(e.fogVolumes[i].max, e.fogVolumes[i].edgeFade);
            eu.fogVolColor[i] = glm::vec4(e.fogVolumes[i].color, 0.0f);
        }
        const bool under = e.underwater && e.underwaterBody >= 0 && e.underwaterBody < static_cast<int>(e.water.size());
        if (under) {
            const EnvWaterBody& w = e.water[static_cast<size_t>(e.underwaterBody)];
            eu.waterAbsorption = glm::vec4(w.absorption, 1.0f);
            eu.waterScatter = glm::vec4(w.scatter, 0.0f);
        }
        eu.partA = glm::vec4(pf.dt, particleSimTime, e.rain, e.snow);
        eu.partB = glm::vec4(static_cast<float>(particleCapacity), static_cast<float>(particlePrecip), static_cast<float>(pf.active), static_cast<float>(pf.spawnCount));
        const glm::mat4 invView = glm::inverse(eu.view);
        eu.cameraRight = glm::vec4(glm::vec3(invView[0]), 0.0f);
        eu.cameraUp = glm::vec4(glm::vec3(invView[1]), 0.0f);
    }
    std::memcpy(slot.envUbo.mapped, &eu, sizeof(eu));

    if (ptOn) { waterDraws.clear(); stats.waterBodies = 0; } // water is traced
    // A traced frame only needs the raster depth (particle occlusion, debug lines): no shadow maps, shading or sky.
    if (ptOn) { shadowLayers.clear(); vegShadowDraws.clear(); }
    // ---- descriptors --------------------------------------------------------------------------------------
    VkDescriptorSet set = slot.descriptors.Allocate(setLayout);
    if (!set) return false;
    stats.descriptorPools = slots[0].descriptors.PoolCount() + slots[1].descriptors.PoolCount();
    VkDescriptorSet shadowSet = slot.descriptors.Allocate(setLayout);
    if (!shadowSet) return false;
    VkDescriptorBufferInfo bufs[4] = {{slot.ubo.buffer, 0, sizeof(FrameUbo)},
                                      {slot.instances.buffer, 0, VK_WHOLE_SIZE},
                                      {slot.visible.buffer, 0, VK_WHOLE_SIZE},
                                      {slot.commands.buffer, 0, VK_WHOLE_SIZE}};
    VkDescriptorImageInfo hdrInfo{sampler, hdr.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo shadowInfo{shadowSampler, shadowMap.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo shadowBufs[4] = {bufs[0], bufs[1], {slot.shadowVisible.buffer, 0, VK_WHOLE_SIZE}, {slot.shadowCommands.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[12]{};
    uint32_t nw = 0;
    for (VkDescriptorSet target : {set, shadowSet}) {
        const VkDescriptorBufferInfo* b = target == set ? bufs : shadowBufs;
        for (uint32_t i = 0; i < 4; ++i)
            writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, target, i, 0, 1,
                            i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b[i], nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, target, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &hdrInfo, nullptr, nullptr};
        writes[nw++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, target, 5, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shadowInfo, nullptr, nullptr};
    }
    vkUpdateDescriptorSets(ctx->device, nw, writes, 0, nullptr);
    VkDescriptorSet spotSets[kShadowLayers] = {};
    for (uint32_t k : shadowLayers) {
        spotSets[k] = slot.descriptors.Allocate(setLayout);
        if (!spotSets[k]) return false;
        const VkDescriptorBufferInfo sb[4] = {{slot.spotUbo.buffer, 512ull * k, sizeof(FrameUbo)}, bufs[1], {slot.spotVisible.buffer, 0, VK_WHOLE_SIZE}, {slot.spotCommands.buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet sw[6]{};
        for (uint32_t i = 0; i < 4; ++i)
            sw[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, spotSets[k], i, 0, 1, i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sb[i], nullptr};
        sw[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, spotSets[k], 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &hdrInfo, nullptr, nullptr};
        sw[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, spotSets[k], 5, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shadowInfo, nullptr, nullptr};
        vkUpdateDescriptorSets(ctx->device, 6, sw, 0, nullptr);
    }
    VkDescriptorSet envSet = slot.descriptors.Allocate(envLayout);
    if (!envSet) return false;
    {
        const VkDescriptorBufferInfo ubo{slot.envUbo.buffer, 0, sizeof(EnvUbo)};
        const VkImageView fieldView = fieldPresent ? slot.fieldImage.view : whiteTexture.view;
        const VkDescriptorImageInfo fieldInfo{sampler, fieldView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo colorInfo{sampler, envOn ? hdrCopy.view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo depthInfo{nearestSampler, envOn ? depthCopy.view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo particleInfo{envOn && particleBuffer.buffer ? particleBuffer.buffer : dummyBuffer.buffer, 0, VK_WHOLE_SIZE};
        const VkDescriptorBufferInfo spawnInfo{slot.spawnData.buffer, 0, VK_WHOLE_SIZE}, spawnIdxInfo{slot.spawnIdx.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet ew[17]{};
        const VkDescriptorImageInfo iblInfo{iblOn ? iblSampler : sampler, iblOn ? iblMap.view : whiteTexture.view,
                                            iblOn ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo iblStorage[kIblMips];
        for (uint32_t k = 0; k < kIblMips; ++k) iblStorage[k] = {VK_NULL_HANDLE, iblMipViews[k], VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo bloomInfo{sampler, postOn ? bloomImg[0].view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo exposureInfo{exposureBuf.buffer, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo taaHistInfo{sampler, depthCopyOn ? taaHistory.view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo taaDepthInfo{nearestSampler, depthCopyOn ? taaDepth.view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo spotInfo{shadowSampler, spotShadow.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo lightInfo{slot.lightData.buffer, 0, VK_WHOLE_SIZE}, clusterInfo{slot.clusterData.buffer, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo ptInfo{sampler, ptOn ? ptImage.view : whiteTexture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        ew[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo, nullptr};
        ew[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &fieldInfo, nullptr, nullptr};
        ew[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &colorInfo, nullptr, nullptr};
        ew[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depthInfo, nullptr, nullptr};
        ew[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &particleInfo, nullptr};
        ew[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &spawnInfo, nullptr};
        ew[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 6, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &spawnIdxInfo, nullptr};
        ew[7] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 7, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ptInfo, nullptr, nullptr};
        ew[8] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &lightInfo, nullptr};
        ew[9] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 9, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &clusterInfo, nullptr};
        ew[10] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 10, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &spotInfo, nullptr, nullptr};
        ew[11] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 11, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &taaHistInfo, nullptr, nullptr};
        ew[12] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 12, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &taaDepthInfo, nullptr, nullptr};
        ew[13] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 13, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &bloomInfo, nullptr, nullptr};
        ew[14] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 14, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &exposureInfo, nullptr};
        ew[15] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 15, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &iblInfo, nullptr, nullptr};
        ew[16] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, envSet, 16, 0, kIblMips, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, iblStorage, nullptr, nullptr};
        vkUpdateDescriptorSets(ctx->device, iblOn ? 17 : 16, ew, 0, nullptr);
    }

    // ---- pipelines for this output format -----------------------------------------------------------------
    const VkFormat outFormat = output == Output::Swapchain ? swapFormat : kOffscreenFormat;
    VkPipeline cullPipeline = GetPipeline("cull", VK_FORMAT_UNDEFINED);
    VkPipeline meshBack = GetPipeline("mesh_back", kHdrFormat), meshNone = GetPipeline("mesh_none", kHdrFormat);
    VkPipeline shadowBack = GetPipeline("shadow_back", VK_FORMAT_UNDEFINED), shadowNone = GetPipeline("shadow_none", VK_FORMAT_UNDEFINED);
    if (!shadowBack || !shadowNone) return false;
    const uint32_t lineCount = static_cast<uint32_t>(debugLines.size() / 6) & ~1u;
    stats.lineVertices = lineCount;
    VkPipeline linePipeline = GetPipeline("line", outFormat);
    if (lineCount > 0) {
        EnsureBuffer(slot.lines, lineCount * 24ull, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vk::MemoryKind::Upload);
        if (!slot.lines.buffer || !linePipeline) return false;
        std::memcpy(slot.lines.mapped, debugLines.data(), lineCount * 24ull);
    }
    VkPipeline skyPipeline = GetPipeline("sky", kHdrFormat), tonemapPipeline = GetPipeline("tonemap", outFormat);
    if (!tonemapPipeline || !cullPipeline || !meshBack || !meshNone || !skyPipeline) return false;
    VkPipeline ssaoPipe = aoOn ? GetPipeline("ssao", kHdrFormat) : VK_NULL_HANDLE;
    if (aoOn && !ssaoPipe) return false;
    VkPipeline taaPipe = taaOn ? GetPipeline("taa", kHdrFormat) : VK_NULL_HANDLE;
    if (taaOn && !taaPipe) return false;
    VkPipeline ptPipe = ptOn ? GetPipeline("ptcomposite", outFormat) : VK_NULL_HANDLE;
    if (ptOn && !ptPipe) return false;
    VkPipeline vegPipe = VK_NULL_HANDLE, vegShadowPipe = VK_NULL_HANDLE, waterPipe = VK_NULL_HANDLE, particlePipe = VK_NULL_HANDLE, simPipe = VK_NULL_HANDLE,
               envSkyPipe = VK_NULL_HANDLE, compositePipe = VK_NULL_HANDLE;
    if (envOn) {
        vegPipe = GetPipeline("veg", kHdrFormat);
        vegShadowPipe = GetPipeline("vegshadow", VK_FORMAT_UNDEFINED);
        waterPipe = GetPipeline("water", kHdrFormat);
        particlePipe = GetPipeline("particle", kHdrFormat);
        simPipe = GetPipeline("particles", VK_FORMAT_UNDEFINED);
        envSkyPipe = GetPipeline("envsky", kHdrFormat);
        compositePipe = GetPipeline("composite", outFormat);
        if (!vegPipe || !vegShadowPipe || !waterPipe || !particlePipe || !simPipe || !envSkyPipe || !compositePipe) return false;
    }

    VkPipeline iblPipe = iblOn ? GetPipeline("ibl", VK_FORMAT_UNDEFINED) : VK_NULL_HANDLE;
    if (iblOn && !iblPipe) return false;

    // ---- record -------------------------------------------------------------------------------------------
    vkResetFences(ctx->device, 1, &slot.fence);
    vkResetCommandBuffer(slot.cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(slot.cmd, &bi);
    vkCmdResetQueryPool(slot.cmd, slot.queries, 0, 2);
    vkCmdWriteTimestamp(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot.queries, 0);
    {   // staging uploads submitted earlier (same queue) -> geometry reads of this frame
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT};
        vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // ---- render graph -------------------------------------------------------------------------------------
    using rg::State;
    rg::RenderGraph graph;
    ExecContext ec;
    ec.cmd = slot.cmd;
    const bool offscreen = output == Output::Offscreen;
    VkImage swapImage = output == Output::Swapchain ? swapImages[imageIndex] : VK_NULL_HANDLE;
    VkImageView swapView = output == Output::Swapchain ? swapViews[imageIndex] : VK_NULL_HANDLE;
    VkImage targetImage = toLdr ? ldr.image : swapImage;
    VkImageView targetView = toLdr ? ldr.view : swapView;
    const auto rHdr = graph.AddResource("hdr", rg::Kind::Image);
    const auto rDepth = graph.AddResource("depth", rg::Kind::Image);
    const auto rLdr = graph.AddResource("target", rg::Kind::Image, true, viewportMode && ldrInShaderRead ? State::ShaderReadFragment : State::Undefined, State::Undefined);
    const auto rSwap = graph.AddResource("swapchain", rg::Kind::Image, true, State::Undefined, output == Output::Swapchain ? State::Present : State::Undefined);
    const auto rTarget = toLdr ? rLdr : rSwap;
    const auto rInst = graph.AddResource("instances", rg::Kind::Buffer, true);
    const auto rCmds = graph.AddResource("indirect", rg::Kind::Buffer, true, State::Undefined, State::HostRead);
    const auto rVis = graph.AddResource("visible", rg::Kind::Buffer, true);
    const auto rReadback = graph.AddResource("readback", rg::Kind::Buffer, true, State::Undefined, offscreen || capture ? State::HostRead : State::Undefined);
    VkBuffer readbackBuffer = capture ? captureBuffer.buffer : readback.buffer;
    const auto rShadow = graph.AddResource("shadowMap", rg::Kind::Image);
    ec.images.resize(64);
    const auto rHdrCopy = graph.AddResource("hdrCopy", rg::Kind::Image);
    const auto rDepthCopy = graph.AddResource("depthCopy", rg::Kind::Image);
    const auto rField = graph.AddResource("weatherField", rg::Kind::Image);
    const auto rParticles = graph.AddResource("particles", rg::Kind::Buffer, true);
    const auto rLights = graph.AddResource("lights", rg::Kind::Buffer, true);
    const auto rClusters = graph.AddResource("clusters", rg::Kind::Buffer, true);
    const auto rSpotShadow = graph.AddResource("spotShadows", rg::Kind::Image);
    const bool taaReset = !taaHistoryValid || !havePrevViewProj;
    const auto rTaaHist = graph.AddResource("taaHistory", rg::Kind::Image, true, taaOn && !taaReset ? State::ShaderReadFragment : State::Undefined, taaOn ? State::ShaderReadFragment : State::Undefined);
    const auto rTaaOut = graph.AddResource("taaOut", rg::Kind::Image);
    const auto rTaaDepth = graph.AddResource("taaDepth", rg::Kind::Image);
    rg::ResourceId rBloom[5];
    for (uint32_t i = 0; i < 5; ++i) rBloom[i] = graph.AddResource("bloom", rg::Kind::Image);
    const auto rExposure = graph.AddResource("exposure", rg::Kind::Buffer, true);
    const auto rPt = graph.AddResource("pathTraced", rg::Kind::Image, true, ptInShaderRead ? State::ShaderReadFragment : State::Undefined, State::Undefined);
    ec.images[rShadow] = {shadowMap.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    for (uint32_t i = 0; i < 5; ++i) ec.images[rBloom[i]] = {bloomImg[i].image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rTaaHist] = {taaHistory.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rTaaOut] = {taaOut.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rTaaDepth] = {taaDepth.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    ec.images[rSpotShadow] = {spotShadow.image, VK_IMAGE_ASPECT_DEPTH_BIT, kShadowLayers};
    ec.images[rHdr] = {hdr.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rPt] = {ptImage.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rDepth] = {depth.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    ec.images[rLdr] = {ldr.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rSwap] = {swapImage, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rHdrCopy] = {hdrCopy.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rDepthCopy] = {depthCopy.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    ec.images[rField] = {slot.fieldImage.image, VK_IMAGE_ASPECT_COLOR_BIT};

    const auto pushConstants = [&](uint32_t u0, float f0) {
        PushConstants pc{};
        pc.u[0] = u0;
        pc.f[0] = f0;
        vkCmdPushConstants(slot.cmd, pipelineLayout, kPushStages, 0, sizeof(pc), &pc);
    };
    const auto drawVegetation = [&](const std::vector<VegDraw>& list, bool shadowPass) {
        for (const VegDraw& d : list) {
            if (d.mesh >= gpuMeshes.size() || !gpuMeshes[d.mesh].resident) continue;
            const GpuMesh& gm = gpuMeshes[d.mesh];
            if (!shadowPass) pushConstants(d.kind, d.maxDistance);
            const VkBuffer vbs[2] = {gm.vertices.buffer, slot.vegBuffer.buffer};
            const VkDeviceSize offs[2] = {0, 0};
            vkCmdBindVertexBuffers(slot.cmd, 0, 2, vbs, offs);
            vkCmdBindIndexBuffer(slot.cmd, gm.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(slot.cmd, gm.indexCount, d.count, 0, 0, d.first);
        }
    };

    if (ptUpload) {
        graph.AddPass("ptUpload", {}, {{rPt, State::TransferDst}}, [&](void*) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {ptW, ptH, 1};
            vkCmdCopyBufferToImage(slot.cmd, slot.ptStaging.buffer, ptImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        });
    }
    graph.AddPass("cull", {{rInst, State::ShaderReadCompute}}, {{rCmds, State::StorageReadWriteCompute}, {rVis, State::StorageWriteCompute}}, [&](void*) {
        if (instanceCount == 0) return;
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(slot.cmd, (instanceCount + 63) / 64, 1, 1);
    });
    if (lightCount > 0) {
        VkPipeline lightCullPipe = GetPipeline("lightcull", VK_FORMAT_UNDEFINED);
        graph.AddPass("lightcull", {{rLights, State::ShaderReadCompute}}, {{rClusters, State::StorageWriteCompute}}, [&, lightCullPipe](void*) {
            if (!lightCullPipe) return;
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lightCullPipe);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 2, 1, &envSet, 0, nullptr);
            vkCmdDispatch(slot.cmd, (kClusters + 63) / 64, 1, 1);
        });
    }
    graph.AddPass("shadow", {}, {{rShadow, State::DepthAttachment}}, [&](void*) {
        VkRenderingAttachmentInfoKHR depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        depthAtt.imageView = shadowMap.view;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depthAtt.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
        const uint32_t sz = static_cast<uint32_t>(shadowSize);
        ri.renderArea = {{0, 0}, {sz, sz}};
        ri.layerCount = 1;
        ri.pDepthAttachment = &depthAtt;
        vkCmdBeginRenderingKHR(slot.cmd, &ri);
        const VkViewport vp{0.0f, 0.0f, static_cast<float>(sz), static_cast<float>(sz), 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {sz, sz}};
        vkCmdSetViewport(slot.cmd, 0, 1, &vp);
        vkCmdSetScissor(slot.cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &shadowSet, 0, nullptr);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1, &texSet, 0, nullptr);
        VkPipeline bound = VK_NULL_HANDLE;
        for (uint32_t d = 0; d < (ptOn ? 0u : drawCount); ++d) {
            if (shadowCounts[d] == 0) continue;
            VkPipeline p = draws[d].doubleSided ? shadowNone : shadowBack;
            if (p != bound) { vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound = p; }
            const GpuMesh& gm = gpuMeshes[draws[d].mesh];
            const VkDeviceSize zero = 0;
            const VkBuffer vb = draws[d].skinned ? slot.dynamicVertices.buffer : gm.vertices.buffer;
            vkCmdBindVertexBuffers(slot.cmd, 0, 1, &vb, &zero);
            vkCmdBindIndexBuffer(slot.cmd, gm.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexedIndirect(slot.cmd, slot.shadowCommands.buffer, static_cast<VkDeviceSize>(d) * 20, 1, 20);
        }
        if (!vegShadowDraws.empty()) {
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vegShadowPipe);
            drawVegetation(vegShadowDraws, true);
        }
        vkCmdEndRenderingKHR(slot.cmd);
    });
    graph.AddPass("spotShadow", {}, {{rSpotShadow, State::DepthAttachment}}, [&](void*) {
        for (uint32_t k : shadowLayers) {
            VkRenderingAttachmentInfoKHR depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            depthAtt.imageView = spotLayerViews[k];
            depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depthAtt.clearValue.depthStencil = {1.0f, 0};
            VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
            ri.renderArea = {{0, 0}, {kSpotShadowSize, kSpotShadowSize}};
            ri.layerCount = 1;
            ri.pDepthAttachment = &depthAtt;
            vkCmdBeginRenderingKHR(slot.cmd, &ri);
            const VkViewport vp{0.0f, 0.0f, static_cast<float>(kSpotShadowSize), static_cast<float>(kSpotShadowSize), 0.0f, 1.0f};
            const VkRect2D sc{{0, 0}, {kSpotShadowSize, kSpotShadowSize}};
            vkCmdSetViewport(slot.cmd, 0, 1, &vp);
            vkCmdSetScissor(slot.cmd, 0, 1, &sc);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &spotSets[k], 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1, &texSet, 0, nullptr);
            VkPipeline bound = VK_NULL_HANDLE;
            for (uint32_t d = 0; d < drawCount; ++d) {
                VkPipeline p = draws[d].doubleSided ? shadowNone : shadowBack;
                if (p != bound) { vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound = p; }
                const GpuMesh& gm = gpuMeshes[draws[d].mesh];
                const VkDeviceSize zero = 0;
                const VkBuffer vb = draws[d].skinned ? slot.dynamicVertices.buffer : gm.vertices.buffer;
                vkCmdBindVertexBuffers(slot.cmd, 0, 1, &vb, &zero);
                vkCmdBindIndexBuffer(slot.cmd, gm.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexedIndirect(slot.cmd, slot.spotCommands.buffer, (static_cast<VkDeviceSize>(k) * drawCount + d) * 20, 1, 20);
            }
            if (k >= kSpotShadows && !vegShadowDraws.empty()) { // vegetation casts sun shadows too
                vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vegShadowPipe);
                drawVegetation(vegShadowDraws, true);
            }
            vkCmdEndRenderingKHR(slot.cmd);
        }
    });
    if (fieldPresent) {
        graph.AddPass("weatherField", {}, {{rField, State::TransferDst}}, [&](void*) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {slot.fieldSize, slot.fieldSize, 1};
            vkCmdCopyBufferToImage(slot.cmd, slot.fieldStaging.buffer, slot.fieldImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        });
    }
    if (envOn && particlesOn && particleBuffer.buffer) {
        std::vector<rg::Access> simReads;
        if (fieldPresent) simReads.push_back({rField, State::ShaderReadCompute});
        graph.AddPass("particleSim", simReads, {{rParticles, State::StorageReadWriteCompute}}, [&](void*) {
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, simPipe);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 2, 1, &envSet, 0, nullptr);
            const uint32_t groups = (particleCapacity + 255) / 256;
            const auto step = [&](uint32_t mode, uint32_t count) {
                pushConstants(mode, 0.0f);
                vkCmdDispatch(slot.cmd, (count + 255) / 256, 1, 1);
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
                vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            };
            if (particleReset) { step(2, particleCapacity); particleReset = false; }
            if (pf.spawnCount > 0) step(0, pf.spawnCount);
            pushConstants(1, 0.0f);
            vkCmdDispatch(slot.cmd, groups, 1, 1);
        });
    }

    // Main scene pass (also reused as a loader for the water / particle passes: they continue on the same targets).
    const auto beginScene = [&](bool clear) {
        VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        color.imageView = hdr.view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingAttachmentInfoKHR depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        depthAtt.imageView = depth.view;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE; // later passes and the line overlay use it
        depthAtt.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
        ri.renderArea = {{0, 0}, {width, height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depthAtt;
        vkCmdBeginRenderingKHR(slot.cmd, &ri);
        const VkViewport vp{0.0f, static_cast<float>(height), static_cast<float>(width), -static_cast<float>(height), 0.0f, 1.0f}; // flipped: GL-style +Y up
        const VkRect2D sc{{0, 0}, {width, height}};
        vkCmdSetViewport(slot.cmd, 0, 1, &vp);
        vkCmdSetScissor(slot.cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1, &texSet, 0, nullptr);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 2, 1, &envSet, 0, nullptr);
    };
    std::vector<rg::Access> sceneReads = {{rCmds, State::IndirectArgs}, {rVis, State::ShaderReadVertex}, {rInst, State::ShaderReadVertex}, {rShadow, State::ShaderReadFragment}, {rSpotShadow, State::ShaderReadFragment}};
    if (lightCount > 0) { sceneReads.push_back({rLights, State::ShaderReadVertex}); sceneReads.push_back({rClusters, State::ShaderReadVertex}); }
    if (fieldPresent) sceneReads.push_back({rField, State::ShaderReadFragment});
    graph.AddPass("scene", sceneReads, {{rHdr, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
        beginScene(true);
        VkPipeline bound = VK_NULL_HANDLE;
        for (uint32_t d = 0; d < drawCount; ++d) {
            VkPipeline p = draws[d].doubleSided ? meshNone : meshBack;
            if (p != bound) { vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound = p; }
            const GpuMesh& gm = gpuMeshes[draws[d].mesh];
            const VkDeviceSize zero = 0;
            const VkBuffer vb = draws[d].skinned ? slot.dynamicVertices.buffer : gm.vertices.buffer;
            vkCmdBindVertexBuffers(slot.cmd, 0, 1, &vb, &zero);
            vkCmdBindIndexBuffer(slot.cmd, gm.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexedIndirect(slot.cmd, slot.commands.buffer, static_cast<VkDeviceSize>(d) * 20, 1, 20);
        }
        if (envOn && !vegDraws.empty()) {
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vegPipe);
            drawVegetation(vegDraws, false);
        }
        if (!ptOn) {
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, envOn ? envSkyPipe : skyPipeline);
            vkCmdDraw(slot.cmd, 3, 1, 0, 0);
        }
        vkCmdEndRenderingKHR(slot.cmd);
    });

    if (envOn) {
        // Water reads a copy of the opaque scene (refraction, reflections); particles and the fog composite read the depth.
        const bool water = !waterDraws.empty();
        const auto copyImage = [&](VkImage src, VkImage dst, VkImageAspectFlags aspect) {
            VkImageCopy rc{};
            rc.srcSubresource = {aspect, 0, 0, 1};
            rc.dstSubresource = {aspect, 0, 0, 1};
            rc.extent = {width, height, 1};
            vkCmdCopyImage(slot.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
        };
        if (water) {
            graph.AddPass("copyScene", {{rHdr, State::TransferSrc}, {rDepth, State::TransferSrc}}, {{rHdrCopy, State::TransferDst}, {rDepthCopy, State::TransferDst}}, [&](void*) {
                copyImage(hdr.image, hdrCopy.image, VK_IMAGE_ASPECT_COLOR_BIT);
                copyImage(depth.image, depthCopy.image, VK_IMAGE_ASPECT_DEPTH_BIT);
            });
            graph.AddPass("water", {{rHdrCopy, State::ShaderReadFragment}, {rDepthCopy, State::ShaderReadFragment}}, {{rHdr, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
                beginScene(false);
                vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipe);
                const VkDeviceSize zero = 0;
                vkCmdBindVertexBuffers(slot.cmd, 0, 1, &waterVertices.buffer, &zero);
                vkCmdBindIndexBuffer(slot.cmd, waterIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
                for (uint32_t body : waterDraws) {
                    pushConstants(body, 0.0f);
                    vkCmdDrawIndexed(slot.cmd, waterIndexCount, 1, 0, 0, 0);
                }
                vkCmdEndRenderingKHR(slot.cmd);
            });
            graph.AddPass("copyDepth", {{rDepth, State::TransferSrc}}, {{rDepthCopy, State::TransferDst}}, [&](void*) { // particles fade against the water surface too
                copyImage(depth.image, depthCopy.image, VK_IMAGE_ASPECT_DEPTH_BIT);
            });
        } else {
            graph.AddPass("copyDepth", {{rDepth, State::TransferSrc}}, {{rDepthCopy, State::TransferDst}}, [&](void*) {
                copyImage(depth.image, depthCopy.image, VK_IMAGE_ASPECT_DEPTH_BIT);
            });
        }
        if (ptOn) { // the traced frame replaces the shaded scene: only the particle layer (premultiplied, alpha = coverage) is kept in the HDR target
            graph.AddPass("clearHdr", {}, {{rHdr, State::TransferDst}}, [&](void*) {
                const VkClearColorValue zero{};
                const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdClearColorImage(slot.cmd, hdr.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
            });
        }
        if (particlesOn && particleBuffer.buffer) {
            graph.AddPass("particles", {{rDepthCopy, State::ShaderReadFragment}, {rParticles, State::ShaderReadVertex}}, {{rHdr, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
                beginScene(false);
                vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, particlePipe);
                vkCmdDraw(slot.cmd, particleCapacity * 6, 1, 0, 0);
                vkCmdEndRenderingKHR(slot.cmd);
            });
        }
    }

    std::vector<rg::Access> finalReads;
    if (!ptOn || envOn) finalReads.push_back({rHdr, State::ShaderReadFragment});
    if (ptOn) finalReads.push_back({rPt, State::ShaderReadFragment});
    if (envOn) { finalReads.push_back({rDepthCopy, State::ShaderReadFragment}); finalReads.push_back({rShadow, State::ShaderReadFragment}); }
    if (depthCopyOn) {
        graph.AddPass("taaDepth", {{rDepth, State::TransferSrc}}, {{rTaaDepth, State::TransferDst}}, [&](void*) {
            VkImageCopy rc{};
            rc.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            rc.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            rc.extent = {width, height, 1};
            vkCmdCopyImage(slot.cmd, depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, taaDepth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
        });
    }
    if (aoOn) {
        graph.AddPass("ssao", {{rHdr, State::ShaderReadFragment}, {rTaaDepth, State::ShaderReadFragment}}, {{rTaaOut, State::ColorAttachment}}, [&](void*) {
            VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            color.imageView = taaOut.view;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
            ri.renderArea = {{0, 0}, {width, height}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            vkCmdBeginRenderingKHR(slot.cmd, &ri);
            const VkViewport vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
            const VkRect2D sc{{0, 0}, {width, height}};
            vkCmdSetViewport(slot.cmd, 0, 1, &vp);
            vkCmdSetScissor(slot.cmd, 0, 1, &sc);
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ssaoPipe);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 2, 1, &envSet, 0, nullptr);
            PushConstants pc{};
            pc.f[0] = std::max(post.aoRadius, 0.05f);
            pc.f[1] = std::max(post.aoIntensity, 0.0f);
            vkCmdPushConstants(slot.cmd, pipelineLayout, kPushStages, 0, sizeof(pc), &pc);
            vkCmdDraw(slot.cmd, 3, 1, 0, 0);
            vkCmdEndRenderingKHR(slot.cmd);
        });
        graph.AddPass("ssaoResolve", {{rTaaOut, State::TransferSrc}}, {{rHdr, State::TransferDst}}, [&](void*) {
            VkImageCopy rc{};
            rc.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            rc.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            rc.extent = {width, height, 1};
            vkCmdCopyImage(slot.cmd, taaOut.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hdr.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
        });
    }
    if (taaOn) {
        graph.AddPass("taa", {{rHdr, State::ShaderReadFragment}, {rTaaHist, State::ShaderReadFragment}, {rTaaDepth, State::ShaderReadFragment}},
                      {{rTaaOut, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
            VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            color.imageView = taaOut.view;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingAttachmentInfoKHR depthKeep{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            depthKeep.imageView = depth.view;
            depthKeep.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthKeep.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depthKeep.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
            ri.renderArea = {{0, 0}, {width, height}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            ri.pDepthAttachment = &depthKeep;
            vkCmdBeginRenderingKHR(slot.cmd, &ri);
            const VkViewport vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
            const VkRect2D sc{{0, 0}, {width, height}};
            vkCmdSetViewport(slot.cmd, 0, 1, &vp);
            vkCmdSetScissor(slot.cmd, 0, 1, &sc);
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, taaPipe);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 2, 1, &envSet, 0, nullptr);
            pushConstants(taaReset ? 1u : 0u, 0.9f);
            vkCmdDraw(slot.cmd, 3, 1, 0, 0);
            vkCmdEndRenderingKHR(slot.cmd);
        });
        graph.AddPass("taaResolve", {{rTaaOut, State::TransferSrc}}, {{rHdr, State::TransferDst}, {rTaaHist, State::TransferDst}}, [&](void*) {
            VkImageCopy rc{};
            rc.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            rc.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            rc.extent = {width, height, 1};
            vkCmdCopyImage(slot.cmd, taaOut.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, hdr.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
            vkCmdCopyImage(slot.cmd, taaOut.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, taaHistory.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
        });
    }
    if (postOn) {
        VkPipeline bloomDownPipe = GetPipeline("bloom", kHdrFormat), bloomAddPipe = GetPipeline("bloomadd", kHdrFormat);
        VkPipeline exposurePipe = post.autoExposure ? GetPipeline("exposure", VK_FORMAT_UNDEFINED) : VK_NULL_HANDLE;
        if (!bloomDownPipe || !bloomAddPipe || (post.autoExposure && !exposurePipe)) return false;
        const auto sourceSet = [&](VkImageView view) {   // a copy of set 0 whose hdr sampler (binding 4) points at 'view'
            VkDescriptorSet s = slot.descriptors.Allocate(setLayout);
            if (!s) return s;
            const VkDescriptorImageInfo src{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet w[5]{};
            for (uint32_t i = 0; i < 4; ++i)
                w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, i, 0, 1, i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bufs[i], nullptr};
            w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &src, nullptr, nullptr};
            vkUpdateDescriptorSets(ctx->device, 5, w, 0, nullptr);
            return s;
        };
        VkDescriptorSet downSets[5], upSets[4];
        downSets[0] = sourceSet(hdr.view);
        for (uint32_t i = 1; i < 5; ++i) downSets[i] = sourceSet(bloomImg[i - 1].view);
        for (uint32_t i = 0; i < 4; ++i) upSets[i] = sourceSet(bloomImg[i + 1].view);
        VkDescriptorSet exposureSet = post.autoExposure ? sourceSet(bloomImg[4].view) : VK_NULL_HANDLE;
        for (VkDescriptorSet s : downSets) if (!s) return false;
        for (VkDescriptorSet s : upSets) if (!s) return false;
        const auto bloomPass = [&](uint32_t level, VkDescriptorSet src, VkPipeline pipe, uint32_t mode, bool load) {
            const uint32_t bw = std::max(width >> (level + 1), 1u), bh = std::max(height >> (level + 1), 1u);
            VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            color.imageView = bloomImg[level].view;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
            ri.renderArea = {{0, 0}, {bw, bh}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            vkCmdBeginRenderingKHR(slot.cmd, &ri);
            const VkViewport vp{0.0f, 0.0f, static_cast<float>(bw), static_cast<float>(bh), 0.0f, 1.0f};
            const VkRect2D sc{{0, 0}, {bw, bh}};
            vkCmdSetViewport(slot.cmd, 0, 1, &vp);
            vkCmdSetScissor(slot.cmd, 0, 1, &sc);
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &src, 0, nullptr);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 2, 1, &envSet, 0, nullptr);
            PushConstants pc{};
            pc.u[0] = mode;
            pc.f[0] = 1.0f;
            pc.f[1] = static_cast<float>(bw);
            pc.f[2] = static_cast<float>(bh);
            vkCmdPushConstants(slot.cmd, pipelineLayout, kPushStages, 0, sizeof(pc), &pc);
            vkCmdDraw(slot.cmd, 3, 1, 0, 0);
            vkCmdEndRenderingKHR(slot.cmd);
        };
        for (uint32_t i = 0; i < 5; ++i)
            graph.AddPass("bloomDown", {{i == 0 ? rHdr : rBloom[i - 1], State::ShaderReadFragment}}, {{rBloom[i], State::ColorAttachment}},
                          [&, i](void*) { bloomPass(i, downSets[i], bloomDownPipe, i == 0 ? 0u : 1u, false); });
        for (int i = 3; i >= 0; --i)
            graph.AddPass("bloomUp", {{rBloom[i + 1], State::ShaderReadFragment}}, {{rBloom[i], State::ColorAttachment}},
                          [&, i](void*) { bloomPass(static_cast<uint32_t>(i), upSets[i], bloomAddPipe, 2u, true); });
        finalReads.push_back({rBloom[0], State::ShaderReadFragment});
        if (post.autoExposure) {
            graph.AddPass("exposure", {{rBloom[4], State::ShaderReadCompute}}, {{rExposure, State::StorageReadWriteCompute}}, [&, exposureSet, exposurePipe](void*) {
                if (!exposureInit) {
                    vkCmdFillBuffer(slot.cmd, exposureBuf.buffer, 0, 16, 0);
                    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
                    vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                }
                vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, exposurePipe);
                vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &exposureSet, 0, nullptr);
                vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 2, 1, &envSet, 0, nullptr);
                PushConstants pc{};
                pc.f[0] = post.exposureKey;
                pc.f[1] = std::clamp(post.adaptation, 0.001f, 1.0f);
                vkCmdPushConstants(slot.cmd, pipelineLayout, kPushStages, 0, sizeof(pc), &pc);
                vkCmdDispatch(slot.cmd, 1, 1, 1);
            });
            finalReads.push_back({rExposure, State::ShaderReadVertex});
            exposureInit = true;
        }
    }
    graph.AddPass(ptOn ? "ptcomposite" : envOn ? "composite" : "tonemap", finalReads, {{rTarget, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
        VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        color.imageView = targetView;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfoKHR depthKeep{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        depthKeep.imageView = depth.view;
        depthKeep.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthKeep.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthKeep.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
        ri.renderArea = {{0, 0}, {width, height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depthKeep;
        vkCmdBeginRenderingKHR(slot.cmd, &ri);
        const VkViewport vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {width, height}};
        vkCmdSetViewport(slot.cmd, 0, 1, &vp);
        vkCmdSetScissor(slot.cmd, 0, 1, &sc);
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ptOn ? ptPipe : envOn ? compositePipe : tonemapPipeline);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 2, 1, &envSet, 0, nullptr);
        if (ptOn) pushConstants(envOn ? 1u : 0u, 0.0f); // 1: a particle layer sits in the HDR target
        vkCmdDraw(slot.cmd, 3, 1, 0, 0);
        if (lineCount > 0) {
            const VkViewport flipped{0.0f, static_cast<float>(height), static_cast<float>(width), -static_cast<float>(height), 0.0f, 1.0f};
            vkCmdSetViewport(slot.cmd, 0, 1, &flipped);
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linePipeline);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(slot.cmd, 0, 1, &slot.lines.buffer, &zero);
            vkCmdDraw(slot.cmd, lineCount, 1, 0, 0);
        }
        vkCmdEndRenderingKHR(slot.cmd);
    });
    if (overlay || viewportMode) {
        // UI over the swapchain image (no depth): the viewport image is sampled by ImGui, or the composite is kept (LOAD).
        std::vector<rg::Access> uiReads;
        if (viewportMode) uiReads.push_back({rLdr, State::ShaderReadFragment});
        graph.AddPass("ui", uiReads, {{rSwap, State::ColorAttachment}}, [&](void*) {
            VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
            color.imageView = swapView;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = viewportMode ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.clearValue.color = {{0.08f, 0.08f, 0.09f, 1.0f}};
            VkRenderingInfoKHR ri{VK_STRUCTURE_TYPE_RENDERING_INFO_KHR};
            ri.renderArea = {{0, 0}, {outW, outH}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            vkCmdBeginRenderingKHR(slot.cmd, &ri);
            if (overlay) ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), slot.cmd); // sets its own viewport / scissor
            vkCmdEndRenderingKHR(slot.cmd);
        });
    }
    if (offscreen || capture) {
        graph.AddPass("readback", {{capture ? rSwap : rLdr, State::TransferSrc}}, {{rReadback, State::TransferDst}}, [&](void*) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {capture ? outW : width, capture ? outH : height, 1};
            vkCmdCopyImageToBuffer(slot.cmd, capture ? swapImage : ldr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer, 1, &region);
        });
    }
    const uint32_t live = graph.Compile();
    stats.livePasses = live;
    stats.culledPasses = static_cast<uint32_t>(graph.Passes().size()) - live;
    stats.barriers = graph.BarrierCount();
    stats.drawCalls = drawCount;
    if (iblOn) {
        const auto barrier = [&](VkPipelineStageFlags from, VkPipelineStageFlags to, VkAccessFlags src, VkAccessFlags dst) {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, src, dst};
            vkCmdPipelineBarrier(slot.cmd, from, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
        };
        if (!iblInit) {
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = iblMap.image;
            ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kIblMips, 0, 1};
            vkCmdPipelineBarrier(slot.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
            iblInit = true;
        }
        barrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, iblPipe);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 2, 1, &envSet, 0, nullptr);
        for (uint32_t mip = 0; mip < kIblMips; ++mip) {
            if (mip == 1) barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            pushConstants(mip, 0.0f);
            vkCmdDispatch(slot.cmd, ((kIblWidth >> mip) + 7) / 8, ((kIblHeight >> mip) + 7) / 8, 1);
        }
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    graph.Execute(&ec, [&](const std::vector<rg::Transition>& t, void* u) { EmitTransitions(t, u, graph); });

    vkCmdWriteTimestamp(slot.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.queries, 1);
    vkEndCommandBuffer(slot.cmd);
    slot.timed = true;

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &slot.cmd;
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (output == Output::Swapchain) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &slot.acquire;
        si.pWaitDstStageMask = &waitStage;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &renderDone[imageIndex];
    }
    ldrInShaderRead = viewportMode;
    taaHistoryValid = taaOn;
    prevViewProj = zRemap * glViewProj;
    havePrevViewProj = true;
    if (ptOn) ptInShaderRead = true;
    vkQueueSubmit(ctx->queue, 1, &si, slot.fence);
    slot.inFlight = true;
    ++frameIndex;
    ++stats.frames;
    stats.cpuMs = std::chrono::duration<double, std::milli>(clock::now() - cpuStart).count();

    if (output == Output::Swapchain) {
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &renderDone[imageIndex];
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain;
        pi.pImageIndices = &imageIndex;
        const VkResult pr = vkQueuePresentKHR(ctx->queue, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) swapDirty = true;
        if (capture) {
            CollectSlot(slot);
            rgba->resize(static_cast<size_t>(outW) * outH * 4);
            std::memcpy(rgba->data(), captureBuffer.mapped, rgba->size());
            if (swapFormat == VK_FORMAT_B8G8R8A8_UNORM || swapFormat == VK_FORMAT_B8G8R8A8_SRGB)
                for (size_t i = 0; i < rgba->size(); i += 4) std::swap((*rgba)[i], (*rgba)[i + 2]);
        }
        return true;
    }

    CollectSlot(slot); // off-screen output is synchronous
    if (rgba) {
        rgba->resize(static_cast<size_t>(width) * height * 4);
        std::memcpy(rgba->data(), readback.mapped, rgba->size());
    }
    return true;
}

// ============================================================================ public API
VulkanRaster::VulkanRaster() : m(std::make_unique<Impl>()) {}
VulkanRaster::~VulkanRaster() { Shutdown(); }

bool VulkanRaster::CreateSharedContext(vk::Context& context, std::string& error, bool swapchain, bool rayTracing) {
    vk::InitOptions o;
    o.graphics = true;
    o.rayTracing = rayTracing ? vk::RayTracing::Optional : vk::RayTracing::Off;
    if (swapchain) {
        if (!glfwInit() || !glfwVulkanSupported()) { error = "GLFW reports no Vulkan loader"; return false; }
        uint32_t n = 0;
        const char** exts = glfwGetRequiredInstanceExtensions(&n);
        for (uint32_t i = 0; i < n; ++i) o.instanceExtensions.emplace_back(exts[i]);
        o.swapchain = true;
        o.presentationSupport = [](VkInstance i, VkPhysicalDevice pd, uint32_t family) { return glfwGetPhysicalDevicePresentationSupport(i, pd, family) == GLFW_TRUE; };
    }
    return context.Init(error, o);
}

bool VulkanRaster::Init(const std::filesystem::path& shaderDirectory, vk::Context* shared, std::string* error, bool presentToWindows) {
    if (m->ctx) return true;
    std::string err;
    const bool ok = m->Init(shaderDirectory, shared, &err, presentToWindows);
    if (!ok) {
        if (error) *error = err;
        Log::Warn("Vulkan raster renderer unavailable: {}", err);
        m->Shutdown();
    }
    return ok;
}

void VulkanRaster::Shutdown() { m->Shutdown(); }
void VulkanRaster::SetLocalLights(const LocalLight* lights, uint32_t count) {
    m->localLights.assign(lights, lights + (lights ? std::min<uint32_t>(count, 256u) : 0u));
}
void VulkanRaster::SetDebugLines(const float* vertices, uint32_t vertexCount) {
    m->debugLines.assign(vertices, vertices + static_cast<size_t>(vertexCount) * 6);
}
void VulkanRaster::SetTemporalAA(bool enabled) { m->taaEnabled = enabled; }
void VulkanRaster::SetDecals(const Decal* decals, uint32_t count) {
    m->decalList.assign(decals, decals + (decals ? count : 0));
}

void VulkanRaster::SetPost(const PostSettings& post) { m->post = post; }
void VulkanRaster::SetShadows(bool enabled, const float* lightViewProj, int mapSize) {
    m->shadowsEnabled = enabled;
    if (lightViewProj) std::memcpy(&m->lightViewProjGl[0][0], lightViewProj, sizeof(float) * 16);
    m->shadowSize = std::clamp(mapSize, 256, 8192);
}
void VulkanRaster::SetTextureLibrary(const TextureLibrary* textures) { m->textureLib = textures; }
void VulkanRaster::SetEnvironment(const EnvRenderSettings* environment, const envgeo::VegetationMeshes* vegetation) {
    m->environment = environment;
    m->vegMeshesValid = vegetation && vegetation->Valid();
    if (m->vegMeshesValid) m->vegMeshes = *vegetation;
}
bool VulkanRaster::Available() const { return m->stats.available; }
const VulkanRasterStats& VulkanRaster::Stats() const { return m->stats; }
vk::Context* VulkanRaster::Context() { return m->ctx; }

bool VulkanRaster::RenderToImage(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                                 const LightingSettings& lighting, int width, int height, std::vector<uint8_t>& rgba, bool frustumCulling) {
    if (width <= 0 || height <= 0) return false;
    return m->RenderFrame(commands, meshes, camera, lighting, static_cast<uint32_t>(width), static_cast<uint32_t>(height), frustumCulling,
                          Impl::Output::Offscreen, &rgba);
}

bool VulkanRaster::AttachWindow(GLFWwindow* window, bool vsync) {
    if (!m->stats.available || !m->ctx->swapchain || !window) return false;
    m->DestroySwapchain();
    if (glfwCreateWindowSurface(m->ctx->instance, window, nullptr, &m->surface) != VK_SUCCESS) return false;
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(m->ctx->physicalDevice, m->ctx->queueFamily, m->surface, &supported);
    if (!supported) {
        vkDestroySurfaceKHR(m->ctx->instance, m->surface, nullptr);
        m->surface = VK_NULL_HANDLE;
        return false;
    }
    m->window = window;
    m->vsync = vsync;
    return m->CreateSwapchain();
}

void VulkanRaster::DetachWindow() { m->DestroySwapchain(); }

bool VulkanRaster::RenderToWindow(const std::vector<DrawCommand>& commands, const MeshLibrary& meshes, const Camera& camera,
                                  const LightingSettings& lighting, bool frustumCulling, bool drawImGui, std::vector<uint8_t>* capture) {
    if (!m->window) return false;
    m->drawImGui = drawImGui;
    const bool ok = m->RenderFrame(commands, meshes, camera, lighting, 1, 1, frustumCulling, Impl::Output::Swapchain, capture);
    m->drawImGui = false;
    return ok;
}

void VulkanRaster::SetPathTracedFrame(const uint8_t* rgba, uint32_t width, uint32_t height, uint64_t sequence) {
    m->ptPixels = rgba; m->ptSrcW = rgba ? width : 0; m->ptSrcH = rgba ? height : 0; m->ptSeq = sequence;
}

bool VulkanRaster::InitImGui() {
    if (m->imguiReady) return true;
    if (!m->stats.available || !m->swapchain || !ImGui::GetCurrentContext()) return false;
    const VkFormat colorFormat = m->swapFormat;
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = m->ctx->apiVersion ? m->ctx->apiVersion : VK_API_VERSION_1_2;
    ii.Instance = m->ctx->instance;
    ii.PhysicalDevice = m->ctx->physicalDevice;
    ii.Device = m->ctx->device;
    ii.QueueFamily = m->ctx->queueFamily;
    ii.Queue = m->ctx->queue;
    ii.PipelineCache = m->pipelineCache;
    ii.MinImageCount = 2;
    ii.ImageCount = std::max<uint32_t>(2, static_cast<uint32_t>(m->swapImages.size()));
    ii.DescriptorPoolSize = 64;
    ii.UseDynamicRendering = true;
    ii.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &colorFormat;
    ii.PipelineRenderingCreateInfo.depthAttachmentFormat = VK_FORMAT_UNDEFINED; // the UI pass has no depth buffer
    ii.CheckVkResultFn = [](VkResult r) { if (r < 0) Log::Error("[ImGui Vulkan] error {}", static_cast<int>(r)); };
    if (!ImGui_ImplVulkan_Init(&ii)) return false;
    m->imguiReady = true;
    return true;
}

void VulkanRaster::ShutdownImGui() {
    if (!m->imguiReady) return;
    vkDeviceWaitIdle(m->ctx->device);
    if (ImGui::GetCurrentContext()) ImGui_ImplVulkan_Shutdown();
    m->imguiReady = false;
}
bool VulkanRaster::ImGuiReady() const { return m->imguiReady; }
void VulkanRaster::ImGuiNewFrame() { if (m->imguiReady) ImGui_ImplVulkan_NewFrame(); }
bool VulkanRaster::RebuildImGuiFonts() {
    if (!m->imguiReady) return false;
    vkDeviceWaitIdle(m->ctx->device);
    ImGui_ImplVulkan_DestroyFontsTexture();
    return ImGui::GetIO().Fonts->Build() && ImGui_ImplVulkan_CreateFontsTexture();
}
bool VulkanRaster::SetEditorViewport(uint32_t w, uint32_t h) {
    Impl& im = *m;
    if (!im.imguiReady) return false;
    if (w == 0 || h == 0) {
        if (im.vpTexture) { vkDeviceWaitIdle(im.ctx->device); ImGui_ImplVulkan_RemoveTexture(im.vpTexture); }
        im.vpTexture = VK_NULL_HANDLE; im.vpView = VK_NULL_HANDLE; im.vpW = im.vpH = 0;
        return true;
    }
    im.EnsureTargets(w, h, true);
    if (!im.ldr.view) return false;
    if (im.vpView != im.ldr.view) {
        vkDeviceWaitIdle(im.ctx->device);
        if (im.vpTexture) ImGui_ImplVulkan_RemoveTexture(im.vpTexture);
        im.vpTexture = ImGui_ImplVulkan_AddTexture(im.sampler, im.ldr.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        im.vpView = im.ldr.view;
    }
    im.vpW = w; im.vpH = h;
    return im.vpTexture != VK_NULL_HANDLE;
}
uint64_t VulkanRaster::EditorViewportTexture() const { return reinterpret_cast<uint64_t>(m->vpTexture); }
uint32_t VulkanRaster::SwapchainWidth() const { return m->swapExtent.width; }
uint32_t VulkanRaster::SwapchainHeight() const { return m->swapExtent.height; }

VulkanRaster::SwapchainTestResult VulkanRaster::RunSwapchainSelfTest(const std::filesystem::path& shaderDirectory, int frames) {
    SwapchainTestResult r;
    if (!glfwInit() || !glfwVulkanSupported()) { r.skipped = true; r.reason = "no GLFW Vulkan support"; return r; }
    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(640, 360, "mage vulkan swapchain self test", nullptr, nullptr);
    if (!window) { r.skipped = true; r.reason = "cannot create a window"; return r; }
    {
        VulkanRaster raster;
        std::string error;
        if (!raster.Init(shaderDirectory, nullptr, &error, true) || !raster.AttachWindow(window, false)) {
            r.skipped = true;
            r.reason = error.empty() ? "cannot attach the window" : error;
        } else {
            MeshLibrary meshes;
            meshes.CreateDefaultPrimitives();
            Camera cam;
            LightingSettings light;
            DrawCommand c;
            c.mesh = meshes.Find("cube");
            c.model = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
            const std::vector<DrawCommand> scene = {c};
            for (int i = 0; i < frames; ++i) r.presented += raster.RenderToWindow(scene, meshes, cam, light) ? 1 : 0;
            r.drawn = raster.Stats().drawn;
            glfwSetWindowSize(window, 800, 450);
            glfwPollEvents();
            for (int i = 0; i < 10; ++i) r.presentedAfterResize += raster.RenderToWindow(scene, meshes, cam, light) ? 1 : 0;
            r.swapExtentW = raster.m->swapExtent.width;
            raster.DetachWindow();
        }
    }
    glfwDestroyWindow(window);
    return r;
}

VulkanRaster::ImGuiTestResult VulkanRaster::RunImGuiSelfTest(const std::filesystem::path& shaderDirectory) {
    ImGuiTestResult r;
    if (!glfwInit() || !glfwVulkanSupported()) { r.skipped = true; r.reason = "no GLFW Vulkan support"; return r; }
    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(640, 360, "mage vulkan imgui self test", nullptr, nullptr);
    if (!window) { r.skipped = true; r.reason = "cannot create a window"; return r; }
    {
        VulkanRaster raster;
        std::string error;
        if (!raster.Init(shaderDirectory, nullptr, &error, true) || !raster.AttachWindow(window, false)) {
            r.skipped = true;
            r.reason = error.empty() ? "cannot attach the window" : error;
        } else {
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(640.0f, 360.0f);
            r.imguiReady = raster.InitImGui();
            MeshLibrary meshes;
            meshes.CreateDefaultPrimitives();
            Camera cam;
            LightingSettings light;
            DrawCommand c;
            c.mesh = meshes.Find("cube");
            c.model = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
            const std::vector<DrawCommand> scene = {c};
            for (int i = 0; i < 3; ++i) raster.RenderToWindow(scene, meshes, cam, light, true, false, &r.scene); // scene only
            if (r.imguiReady) {
                for (int i = 0; i < 3; ++i) {
                    io.DisplaySize = ImVec2(static_cast<float>(raster.SwapchainWidth()), static_cast<float>(raster.SwapchainHeight()));
                    io.DeltaTime = 1.0f / 60.0f;
                    raster.ImGuiNewFrame();
                    ImGui::NewFrame();
                    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f));
                    ImGui::SetNextWindowSize(ImVec2(260.0f, 120.0f));
                    ImGui::Begin("Vulkan UI");
                    ImGui::TextUnformatted("ImGui through the Vulkan backend");
                    ImGui::Button("Button");
                    ImGui::End();
                    ImGui::Render();
                    r.presented += raster.RenderToWindow(scene, meshes, cam, light, true, true, &r.withUi) ? 1 : 0;
                }
                r.width = raster.SwapchainWidth();
                r.height = raster.SwapchainHeight();
                if (r.scene.size() == r.withUi.size() && !r.scene.empty()) {
                    size_t changed = 0;
                    for (size_t i = 0; i < r.scene.size(); i += 4)
                        if (std::abs(int(r.scene[i]) - int(r.withUi[i])) + std::abs(int(r.scene[i + 1]) - int(r.withUi[i + 1])) + std::abs(int(r.scene[i + 2]) - int(r.withUi[i + 2])) > 12) ++changed;
                    r.uiPixelFraction = static_cast<double>(changed) / (static_cast<double>(r.scene.size()) / 4.0);
                }
            }
            raster.ShutdownImGui();
            ImGui::DestroyContext();
            raster.DetachWindow();
        }
    }
    glfwDestroyWindow(window);
    return r;
}

} // namespace mage

#else // ---------------------------------------------------------------------------- no Vulkan build

namespace mage {
struct VulkanRaster::Impl { VulkanRasterStats stats; };
VulkanRaster::VulkanRaster() : m(std::make_unique<Impl>()) {}
VulkanRaster::~VulkanRaster() = default;
bool VulkanRaster::Init(const std::filesystem::path&, vk::Context*, std::string* error, bool) { if (error) *error = "built with MAGE_ENABLE_VULKAN_RT=OFF"; return false; }
void VulkanRaster::Shutdown() {}
void VulkanRaster::SetTextureLibrary(const TextureLibrary*) {}
void VulkanRaster::SetDebugLines(const float*, uint32_t) {}
void VulkanRaster::SetLocalLights(const LocalLight*, uint32_t) {}
void VulkanRaster::SetShadows(bool, const float*, int) {}
void VulkanRaster::SetTemporalAA(bool) {}
void VulkanRaster::SetPost(const PostSettings&) {}
void VulkanRaster::SetDecals(const Decal*, uint32_t) {}
void VulkanRaster::SetEnvironment(const EnvRenderSettings*, const envgeo::VegetationMeshes*) {}
bool VulkanRaster::Available() const { return false; }
bool VulkanRaster::RenderToImage(const std::vector<DrawCommand>&, const MeshLibrary&, const Camera&, const LightingSettings&, int, int, std::vector<uint8_t>&, bool) { return false; }
bool VulkanRaster::AttachWindow(GLFWwindow*, bool) { return false; }
void VulkanRaster::DetachWindow() {}
bool VulkanRaster::RenderToWindow(const std::vector<DrawCommand>&, const MeshLibrary&, const Camera&, const LightingSettings&, bool, bool, std::vector<uint8_t>*) { return false; }
const VulkanRasterStats& VulkanRaster::Stats() const { return m->stats; }
vk::Context* VulkanRaster::Context() { return nullptr; }
bool VulkanRaster::CreateSharedContext(vk::Context&, std::string& error, bool, bool) { error = "built with MAGE_ENABLE_VULKAN_RT=OFF"; return false; }
VulkanRaster::SwapchainTestResult VulkanRaster::RunSwapchainSelfTest(const std::filesystem::path&, int) { SwapchainTestResult r; r.skipped = true; r.reason = "no Vulkan build"; return r; }
bool VulkanRaster::InitImGui() { return false; }
void VulkanRaster::SetPathTracedFrame(const uint8_t*, uint32_t, uint32_t, uint64_t) {}
bool VulkanRaster::SetEditorViewport(uint32_t, uint32_t) { return false; }
uint64_t VulkanRaster::EditorViewportTexture() const { return 0; }
void VulkanRaster::ShutdownImGui() {}
bool VulkanRaster::ImGuiReady() const { return false; }
void VulkanRaster::ImGuiNewFrame() {}
bool VulkanRaster::RebuildImGuiFonts() { return false; }
uint32_t VulkanRaster::SwapchainWidth() const { return 0; }
uint32_t VulkanRaster::SwapchainHeight() const { return 0; }
VulkanRaster::ImGuiTestResult VulkanRaster::RunImGuiSelfTest(const std::filesystem::path&) { ImGuiTestResult r; r.skipped = true; r.reason = "no Vulkan build"; return r; }
} // namespace mage

#endif
