// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "renderer/vk/VulkanRaster.h"

#ifdef MAGE_HAS_VULKAN_RT

#include "core/Camera.h"
#include "core/Log.h"
#include "raytracing/VulkanContext.h"
#include "renderer/Renderer.h"
#include "renderer/vk/RenderGraph.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>

namespace mage {

namespace {

constexpr uint32_t kFramesInFlight = 2;
constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat kOffscreenFormat = VK_FORMAT_R8G8B8A8_UNORM;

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
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, setsPerPool * 2}};
        VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        ci.maxSets = setsPerPool;
        ci.poolSizeCount = 3;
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
struct GraphImage { VkImage image = VK_NULL_HANDLE; VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT; };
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
        b.subresourceRange = {img.aspect, 0, 1, 0, 1};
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
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    std::filesystem::path pipelineCachePath;
    std::vector<std::pair<std::string, VkPipeline>> pipelines;
    VkSampler sampler = VK_NULL_HANDLE;
    VkSampler shadowSampler = VK_NULL_HANDLE;  // hardware depth compare (PCF)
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
        DescriptorAllocator descriptors;
        uint32_t drawCount = 0, instanceCount = 0;
    };
    std::array<Slot, kFramesInFlight> slots;
    uint64_t frameIndex = 0;

    // targets
    vk::Image hdr, depth, ldr, shadowMap;
    std::vector<float> debugLines;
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

    bool Init(const std::filesystem::path& shaders, vk::Context* shared, std::string* errorOut, bool presentToWindows);
    void Shutdown();
    bool CreateLayoutsAndSampler();
    VkShaderModule LoadShader(const char* name);
    VkPipeline GetPipeline(const std::string& key, VkFormat colorFormat);
    void LoadPipelineCache();
    void SavePipelineCache();

    vk::Image CreateTarget(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    void EnsureTargets(uint32_t w, uint32_t h, bool offscreen);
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
    b[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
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
    const VkDescriptorSetLayout setLayouts[2] = {setLayout, texLayout};
    VkPipelineLayoutCreateInfo pci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pci.setLayoutCount = 2;
    pci.pSetLayouts = setLayouts;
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
    }
    return vkCreateSampler(ctx->device, &sci, nullptr, &sampler) == VK_SUCCESS;
}

// key: "cull", "mesh_back", "mesh_none", "sky", "tonemap" (colorFormat only matters for the pass writing the target)
VkPipeline VulkanRaster::Impl::GetPipeline(const std::string& key, VkFormat colorFormat) {
    const std::string full = key + "@" + std::to_string(static_cast<int>(colorFormat));
    for (auto& p : pipelines)
        if (p.first == full) return p.second;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (key == "cull") {
        VkShaderModule cs = LoadShader("raster_cull.comp");
        if (!cs) return VK_NULL_HANDLE;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
        ci.layout = pipelineLayout;
        vkCreateComputePipelines(ctx->device, pipelineCache, 1, &ci, nullptr, &pipeline);
        vkDestroyShaderModule(ctx->device, cs, nullptr);
    } else {
        const bool shadow = key.rfind("shadow", 0) == 0;
        const bool line = key == "line";
        const bool mesh = key.rfind("mesh", 0) == 0 || shadow;
        VkShaderModule vs = LoadShader(line ? "raster_line.vert" : shadow ? "raster_shadow.vert" : mesh ? "raster_mesh.vert" : "raster_fullscreen.vert");
        VkShaderModule fs = LoadShader(line ? "raster_line.frag" : shadow ? "raster_shadow.frag" : mesh ? "raster_mesh.frag" : key == "sky" ? "raster_sky.frag" : "raster_tonemap.frag");
        if (!vs || !fs) return VK_NULL_HANDLE;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

        VkVertexInputBindingDescription lineBinding{0, 24, VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription lineAttrs[2] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}};
        VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[3] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
                                                      {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
                                                      {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (line) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &lineBinding; vi.vertexAttributeDescriptionCount = 2; vi.pVertexAttributeDescriptions = lineAttrs; }
        else if (mesh) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &binding; vi.vertexAttributeDescriptionCount = 3; vi.pVertexAttributeDescriptions = attrs; }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = line ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = (key == "mesh_back" || key == "shadow_back") ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
        // main view: same as GL, the viewport is flipped with a negative height; the shadow map is drawn unflipped
        rs.frontFace = shadow ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        if (shadow) { rs.depthBiasEnable = VK_TRUE; rs.depthBiasConstantFactor = 2.0f; rs.depthBiasSlopeFactor = 3.0f; }
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        const bool usesDepth = mesh || key == "sky" || line;
        ds.depthTestEnable = usesDepth ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = (mesh && !line) ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = (mesh && !line) ? VK_COMPARE_OP_LESS : VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = shadow ? 0 : 1;
        cb.pAttachments = &att;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dsi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dsi.dynamicStateCount = 2;
        dsi.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfoKHR rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
        rendering.colorAttachmentCount = shadow ? 0 : 1;
        rendering.pColorAttachmentFormats = &colorFormat;
        rendering.depthAttachmentFormat = kDepthFormat; // every graphics pipeline renders with the depth target bound (the tonemap pass keeps it for the lines)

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
        s = Slot{};
    }
    for (vk::Image& t : gpuTextures) ctx->DestroyImage(t);
    gpuTextures.clear();
    ctx->DestroyImage(whiteTexture);
    if (texPool) vkDestroyDescriptorPool(ctx->device, texPool, nullptr);
    if (texLayout) vkDestroyDescriptorSetLayout(ctx->device, texLayout, nullptr);
    if (textureSampler) vkDestroySampler(ctx->device, textureSampler, nullptr);
    if (shadowSampler) vkDestroySampler(ctx->device, shadowSampler, nullptr);
    shadowSampler = VK_NULL_HANDLE;
    texPool = VK_NULL_HANDLE; texLayout = VK_NULL_HANDLE; textureSampler = VK_NULL_HANDLE; texSet = VK_NULL_HANDLE;
    for (GpuMesh& m : gpuMeshes) { ctx->DestroyBuffer(m.vertices); ctx->DestroyBuffer(m.indices); }
    gpuMeshes.clear();
    ctx->DestroyImage(hdr);
    ctx->DestroyImage(depth);
    ctx->DestroyImage(ldr);
    ctx->DestroyImage(shadowMap);
    ctx->DestroyBuffer(readback);
    targetExtent = {};
    SavePipelineCache();
    for (auto& p : pipelines) vkDestroyPipeline(ctx->device, p.second, nullptr);
    pipelines.clear();
    if (pipelineCache) vkDestroyPipelineCache(ctx->device, pipelineCache, nullptr);
    if (sampler) vkDestroySampler(ctx->device, sampler, nullptr);
    if (pipelineLayout) vkDestroyPipelineLayout(ctx->device, pipelineLayout, nullptr);
    if (setLayout) vkDestroyDescriptorSetLayout(ctx->device, setLayout, nullptr);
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
        hdr = CreateTarget(w, h, kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        depth = CreateTarget(w, h, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        targetExtent = {w, h};
        if (offscreen) {
            ldr = CreateTarget(w, h, kOffscreenFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }
    if (offscreen && !readback.buffer)
        readback = ctx->CreateBuffer(static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vk::MemoryKind::Readback);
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
    FrameUbo ubo{};
    ubo.viewProj = zRemap * glViewProj;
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
    ubo.shadowParams = glm::vec4(shadowsEnabled ? 1.0f : 0.0f, 1.0f / static_cast<float>(shadowSize), 0.0f, 0.0f);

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
    EnsureTargets(width, height, output == Output::Offscreen);
    if (!hdr.image || !depth.image || (output == Output::Offscreen && (!ldr.image || !readback.buffer))) return false;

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
    VkImage targetImage = offscreen ? ldr.image : swapImages[imageIndex];
    VkImageView targetView = offscreen ? ldr.view : swapViews[imageIndex];
    const auto rHdr = graph.AddResource("hdr", rg::Kind::Image);
    const auto rDepth = graph.AddResource("depth", rg::Kind::Image);
    const auto rTarget = graph.AddResource("target", rg::Kind::Image, true, State::Undefined, offscreen ? State::Undefined : State::Present);
    const auto rInst = graph.AddResource("instances", rg::Kind::Buffer, true);
    const auto rCmds = graph.AddResource("indirect", rg::Kind::Buffer, true, State::Undefined, State::HostRead);
    const auto rVis = graph.AddResource("visible", rg::Kind::Buffer, true);
    const auto rReadback = graph.AddResource("readback", rg::Kind::Buffer, true, State::Undefined, offscreen ? State::HostRead : State::Undefined);
    const auto rShadow = graph.AddResource("shadowMap", rg::Kind::Image);
    ec.images.resize(8);
    ec.images[rShadow] = {shadowMap.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    ec.images[rHdr] = {hdr.image, VK_IMAGE_ASPECT_COLOR_BIT};
    ec.images[rDepth] = {depth.image, VK_IMAGE_ASPECT_DEPTH_BIT};
    ec.images[rTarget] = {targetImage, VK_IMAGE_ASPECT_COLOR_BIT};

    graph.AddPass("cull", {{rInst, State::ShaderReadCompute}}, {{rCmds, State::StorageReadWriteCompute}, {rVis, State::StorageWriteCompute}}, [&](void*) {
        if (instanceCount == 0) return;
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(slot.cmd, (instanceCount + 63) / 64, 1, 1);
    });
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
        for (uint32_t d = 0; d < drawCount; ++d) {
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
        vkCmdEndRenderingKHR(slot.cmd);
    });
    graph.AddPass("scene", {{rCmds, State::IndirectArgs}, {rVis, State::ShaderReadVertex}, {rInst, State::ShaderReadVertex}, {rShadow, State::ShaderReadFragment}},
                  {{rHdr, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
        VkRenderingAttachmentInfoKHR color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        color.imageView = hdr.view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingAttachmentInfoKHR depthAtt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR};
        depthAtt.imageView = depth.view;
        depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE; // the line overlay depth-tests against it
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
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyPipeline);
        vkCmdDraw(slot.cmd, 3, 1, 0, 0);
        vkCmdEndRenderingKHR(slot.cmd);
    });
    graph.AddPass("tonemap", {{rHdr, State::ShaderReadFragment}}, {{rTarget, State::ColorAttachment}, {rDepth, State::DepthAttachment}}, [&](void*) {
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
        vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tonemapPipeline);
        vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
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
    if (offscreen) {
        graph.AddPass("readback", {{rTarget, State::TransferSrc}}, {{rReadback, State::TransferDst}}, [&](void*) {
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {width, height, 1};
            vkCmdCopyImageToBuffer(slot.cmd, ldr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
        });
    }
    const uint32_t live = graph.Compile();
    stats.livePasses = live;
    stats.culledPasses = static_cast<uint32_t>(graph.Passes().size()) - live;
    stats.barriers = graph.BarrierCount();
    stats.drawCalls = drawCount;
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
void VulkanRaster::SetDebugLines(const float* vertices, uint32_t vertexCount) {
    m->debugLines.assign(vertices, vertices + static_cast<size_t>(vertexCount) * 6);
}
void VulkanRaster::SetShadows(bool enabled, const float* lightViewProj, int mapSize) {
    m->shadowsEnabled = enabled;
    if (lightViewProj) std::memcpy(&m->lightViewProjGl[0][0], lightViewProj, sizeof(float) * 16);
    m->shadowSize = std::clamp(mapSize, 256, 8192);
}
void VulkanRaster::SetTextureLibrary(const TextureLibrary* textures) { m->textureLib = textures; }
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
                                  const LightingSettings& lighting, bool frustumCulling) {
    if (!m->window) return false;
    return m->RenderFrame(commands, meshes, camera, lighting, 1, 1, frustumCulling, Impl::Output::Swapchain, nullptr);
}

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
void VulkanRaster::SetShadows(bool, const float*, int) {}
bool VulkanRaster::Available() const { return false; }
bool VulkanRaster::RenderToImage(const std::vector<DrawCommand>&, const MeshLibrary&, const Camera&, const LightingSettings&, int, int, std::vector<uint8_t>&, bool) { return false; }
bool VulkanRaster::AttachWindow(GLFWwindow*, bool) { return false; }
void VulkanRaster::DetachWindow() {}
bool VulkanRaster::RenderToWindow(const std::vector<DrawCommand>&, const MeshLibrary&, const Camera&, const LightingSettings&, bool) { return false; }
const VulkanRasterStats& VulkanRaster::Stats() const { return m->stats; }
vk::Context* VulkanRaster::Context() { return nullptr; }
bool VulkanRaster::CreateSharedContext(vk::Context&, std::string& error, bool, bool) { error = "built with MAGE_ENABLE_VULKAN_RT=OFF"; return false; }
VulkanRaster::SwapchainTestResult VulkanRaster::RunSwapchainSelfTest(const std::filesystem::path&, int) { SwapchainTestResult r; r.skipped = true; r.reason = "no Vulkan build"; return r; }
} // namespace mage

#endif
