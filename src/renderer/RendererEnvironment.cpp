// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Raster environment render path and the path tracer's environment inputs.
//
//   shadow map (+ trees, bushes) -> HDR target: PBR with weather, instanced vegetation, sky
//   -> copy colour + depth -> water (refraction, SSR, absorption) -> GPU particles (rain, snow,
//   splashes, smoke, sparks) -> composite (ray-marched fog with light shafts, fog volumes,
//   underwater, ACES) -> target.
//   Path traced frames: the tracer gets trees and wave-animated water as instances; the raster
//   overlay adds grass and particles on top, depth-tested against a depth pre-pass.
#include "renderer/Renderer.h"
#include "core/Log.h"
#include "renderer/EnvironmentRender.h"
#include "renderer/EnvironmentShaders.h"
#include "renderer/GL.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <map>

namespace mage {

using namespace gl;

namespace {

constexpr GLenum GL_DEPTH_STENCIL_ = 0x84F9;
constexpr GLenum GL_UNSIGNED_INT_24_8_ = 0x84FA;
constexpr int kInstanceFloats = 8;
constexpr int kParticleFloats = 20;
constexpr int kWaterGrid = 128;
constexpr int kPtWaterMinGrid = 40, kPtWaterMaxGrid = 192; // quads per side of a path traced water grid
constexpr float kPtWaterCell = 1.5f;                       // target cell size (m): large bodies get finer grids

uint32_t HashU(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
float Rand01(uint32_t& s) { s = HashU(s + 0x9E3779B9u); return static_cast<float>(s & 0xFFFFFF) / 16777216.0f; }

MeshData GrassClump() {
    MeshData m;
    uint32_t seed = 7;
    for (int b = 0; b < 9; ++b) {
        const float angle = Rand01(seed) * 6.2832f, r = Rand01(seed) * 0.14f;
        const float h = 0.28f + Rand01(seed) * 0.3f, w = 0.025f + Rand01(seed) * 0.02f;
        const glm::vec3 base(std::cos(angle) * r, 0.0f, std::sin(angle) * r);
        const float face = Rand01(seed) * 6.2832f;
        const glm::vec3 side(std::cos(face) * w, 0.0f, std::sin(face) * w);
        const glm::vec3 lean(std::cos(angle) * h * 0.25f * Rand01(seed), 0.0f, std::sin(angle) * h * 0.25f * Rand01(seed));
        const glm::vec3 n = glm::normalize(glm::vec3(-side.z, 0.0f, side.x) + glm::vec3(0, 1.5f, 0));
        const uint32_t i0 = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({base - side, n, {0.0f, 0.0f}});
        m.vertices.push_back({base + side, n, {1.0f, 0.0f}});
        m.vertices.push_back({base + side * 0.5f + lean * 0.6f + glm::vec3(0, h * 0.6f, 0), n, {1.0f, 0.6f}});
        m.vertices.push_back({base - side * 0.5f + lean * 0.6f + glm::vec3(0, h * 0.6f, 0), n, {0.0f, 0.6f}});
        m.vertices.push_back({base + lean + glm::vec3(0, h, 0), n, {0.5f, 1.0f}});
        for (uint32_t t : {0u, 1u, 2u, 0u, 2u, 3u, 3u, 2u, 4u}) m.indices.push_back(i0 + t);
    }
    return m;
}

MeshData Blob(int stacks, int slices, const glm::vec3& center, const glm::vec3& radius, uint32_t seed) {
    MeshData s = Primitives::Sphere(stacks, slices);
    for (Vertex& v : s.vertices) {
        const glm::vec3 d = glm::normalize(v.position + glm::vec3(1e-5f));
        const float n = 0.85f + 0.3f * static_cast<float>(HashU(seed ^ HashU(static_cast<uint32_t>((d.x * 7 + 11) * 13) ^ HashU(static_cast<uint32_t>((d.y * 7 + 11) * 17)) ^ static_cast<uint32_t>((d.z * 7 + 11) * 19))) & 255) / 255.0f;
        v.position = center + d * radius * n;
        v.normal = glm::normalize(d / radius);
    }
    return s;
}

void Append(MeshData& to, const MeshData& from) {
    const uint32_t base = static_cast<uint32_t>(to.vertices.size());
    to.vertices.insert(to.vertices.end(), from.vertices.begin(), from.vertices.end());
    for (uint32_t i : from.indices) to.indices.push_back(base + i);
}

GLuint MakeTexture(GLenum internal, int w, int h, GLenum format, GLenum type, GLenum filter) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal), w, h, 0, format, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

} // namespace

struct Renderer::EnvGpu {
    bool ok = false;
    Shader sky, veg, vegShadow, water, composite, particleRender, particleSim;
    bool gpuParticles = false;
    int w = 0, h = 0;
    GLuint fbo = 0, color = 0, depth = 0, copyFbo = 0, copyColor = 0, copyDepth = 0;
    GLuint field = 0;
    uint64_t fieldVersion = ~0ull;
    glm::vec4 fieldParams{0.0f};
    // Vegetation.
    MeshHandle grass = InvalidMesh, bush = InvalidMesh, trunk = InvalidMesh, canopy = InvalidMesh, canopyLow = InvalidMesh;
    GLuint instVbo = 0;
    size_t instCapacity = 0;
    std::map<MeshHandle, GLuint> vaos;
    struct Cluster { uint32_t first, count; int kind; glm::vec3 min, max; };
    std::vector<Cluster> clusters;
    std::vector<float> instData;
    uint64_t version = ~0ull;
    // Water.
    GLuint waterVao = 0, waterVbo = 0, waterIbo = 0;
    GLsizei waterIndices = 0;
    std::unordered_map<int, MeshHandle> ptWaterMeshes; // grid resolution -> unit-square grid mesh
    std::vector<std::vector<Vertex>> ptWaterVerts;
    std::vector<SkinnedGeometry> ptWater;
    // Particles.
    GLuint particles = 0, spawns = 0, spawnIdx = 0, particleVao = 0;
    int capacity = 0, precip = 0;
    uint32_t ring = 0, rng = 1;
    std::vector<float> spawnData;
    std::vector<uint32_t> spawnIndex;
    std::map<uint64_t, float> emitterAccum;
    float simTime = 0.0f;
};

Renderer::Renderer() = default;
Renderer::~Renderer() { Shutdown(); }

bool Renderer::EnsureEnvironmentGpu() {
    if (m_env) return m_env->ok;
    m_env = std::make_unique<EnvGpu>();
    EnvGpu& g = *m_env;
    using namespace envglsl;
    const char* fullscreenVS = R"(#version 410 core
out vec2 vNdc;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vNdc = p;
    gl_Position = vec4(p, 1.0, 1.0);
}
)";
    const char* compositeVS = R"(#version 410 core
out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
    g.ok = g.sky.Create("EnvSky", fullscreenVS, kSkyFS) && g.veg.Create("Vegetation", kVegetationVS, kVegetationFS) &&
           g.vegShadow.Create("VegetationShadow", kVegetationShadowVS, kEmptyFS) && g.water.Create("Water", kWaterVS, kWaterFS) &&
           g.composite.Create("Composite", compositeVS, kCompositeFS) && glDrawElementsInstanced && glVertexAttribDivisor && glBlitFramebuffer;
    if (!g.ok) {
        Log::Error("Environment render path unavailable (shaders or OpenGL functions missing) - using the basic renderer");
        return false;
    }
    g.gpuParticles = glDispatchCompute && glBindBufferBase && glMemoryBarrier && g.particleSim.CreateCompute("ParticleSim", kParticleCS) &&
                     g.particleRender.Create("Particles", kParticleVS, kParticleFS);
    if (!g.gpuParticles) Log::Warn("GPU particles need OpenGL 4.3 compute shaders - rain, snow and particles are disabled");

    // Surface field texture.
    g.field = MakeTexture(GL_RGBA16F, 1, 1, GL_RGBA, GL_HALF_FLOAT, GL_LINEAR);

    // Vegetation meshes (also used by the path tracer for trees).
    g.grass = m_meshes.Add("veg_grass", GrassClump());
    MeshData bush = Blob(7, 10, {0.0f, 0.55f, 0.0f}, {0.75f, 0.6f, 0.75f}, 11);
    g.bush = m_meshes.Add("veg_bush", bush);
    MeshData trunk = Primitives::Cylinder(8);
    for (Vertex& v : trunk.vertices) { v.position = glm::vec3(v.position.x * 0.32f * (1.0f - 0.35f * (v.position.y + 0.5f)), (v.position.y + 0.5f) * 3.6f, v.position.z * 0.32f * (1.0f - 0.35f * (v.position.y + 0.5f))); }
    g.trunk = m_meshes.Add("veg_trunk", trunk);
    MeshData canopy = Blob(8, 12, {0.0f, 4.3f, 0.0f}, {1.7f, 1.4f, 1.7f}, 21);
    Append(canopy, Blob(6, 9, {0.8f, 3.6f, 0.4f}, {1.1f, 0.95f, 1.1f}, 22));
    Append(canopy, Blob(6, 9, {-0.7f, 3.8f, -0.5f}, {1.1f, 1.0f, 1.1f}, 23));
    Append(canopy, Blob(6, 9, {0.1f, 5.3f, 0.2f}, {1.0f, 0.8f, 1.0f}, 24));
    g.canopy = m_meshes.Add("veg_canopy", canopy);
    g.canopyLow = m_meshes.Add("veg_canopy_low", Blob(5, 7, {0.0f, 4.2f, 0.0f}, {1.9f, 1.6f, 1.9f}, 25));
    glGenBuffers(1, &g.instVbo);

    // Water grid (unit square, subdivided).
    std::vector<glm::vec3> grid;
    std::vector<uint32_t> idx;
    for (int z = 0; z <= kWaterGrid; ++z)
        for (int x = 0; x <= kWaterGrid; ++x) grid.emplace_back(static_cast<float>(x) / kWaterGrid, 0.0f, static_cast<float>(z) / kWaterGrid);
    for (int z = 0; z < kWaterGrid; ++z)
        for (int x = 0; x < kWaterGrid; ++x) {
            const uint32_t a = static_cast<uint32_t>(z * (kWaterGrid + 1) + x), b = a + 1, c = a + kWaterGrid + 1, d = c + 1;
            for (uint32_t i : {a, c, b, b, c, d}) idx.push_back(i);
        }
    glGenVertexArrays(1, &g.waterVao);
    glBindVertexArray(g.waterVao);
    glGenBuffers(1, &g.waterVbo);
    glBindBuffer(GL_ARRAY_BUFFER, g.waterVbo);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(grid.size() * sizeof(glm::vec3)), grid.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(glm::vec3), nullptr);
    glGenBuffers(1, &g.waterIbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.waterIbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(idx.size() * sizeof(uint32_t)), idx.data(), GL_STATIC_DRAW);
    g.waterIndices = static_cast<GLsizei>(idx.size());
    glBindVertexArray(0);
    glGenVertexArrays(1, &g.particleVao);
    Log::Info("Environment render path ready (GPU particles {})", g.gpuParticles ? "on" : "off");
    return true;
}

void Renderer::ShutdownEnvironmentGpu() {
    if (!m_env) return;
    EnvGpu& g = *m_env;
    GLuint textures[] = {g.color, g.depth, g.copyColor, g.copyDepth, g.field};
    for (GLuint t : textures) if (t) glDeleteTextures(1, &t);
    for (GLuint f : {g.fbo, g.copyFbo}) if (f) glDeleteFramebuffers(1, &f);
    for (GLuint b : {g.instVbo, g.waterVbo, g.waterIbo, g.particles, g.spawns, g.spawnIdx}) if (b) glDeleteBuffers(1, &b);
    for (auto& [m, v] : g.vaos) glDeleteVertexArrays(1, &v);
    for (GLuint v : {g.waterVao, g.particleVao}) if (v) glDeleteVertexArrays(1, &v);
    m_env.reset();
}

void Renderer::BindWeatherUniforms(Shader& s, int unit) {
    const EnvRenderSettings& e = *environment;
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, m_env->field);
    s.SetInt("uField", unit);
    s.SetVec4("uFieldParams", m_env->fieldParams);
    s.SetVec4("uEnvGlobal", glm::vec4(e.globalWetness, e.globalSnow, e.rain, e.realTime));
    s.SetInt("uDebugField", e.debugField ? 1 : 0);
}

// ============================================================================ Per-frame resources
static void EnsureTargets(Renderer::EnvGpu& g, int w, int h) {
    if (g.fbo && g.w == w && g.h == h) return;
    for (GLuint t : {g.color, g.depth, g.copyColor, g.copyDepth}) if (t) glDeleteTextures(1, &t);
    for (GLuint f : {g.fbo, g.copyFbo}) if (f) glDeleteFramebuffers(1, &f);
    g.w = w;
    g.h = h;
    g.color = MakeTexture(GL_RGBA16F, w, h, GL_RGBA, GL_HALF_FLOAT, GL_LINEAR);
    g.depth = MakeTexture(GL_DEPTH24_STENCIL8, w, h, GL_DEPTH_STENCIL_, GL_UNSIGNED_INT_24_8_, GL_NEAREST);
    g.copyColor = MakeTexture(GL_RGBA16F, w, h, GL_RGBA, GL_HALF_FLOAT, GL_LINEAR);
    g.copyDepth = MakeTexture(GL_DEPTH24_STENCIL8, w, h, GL_DEPTH_STENCIL_, GL_UNSIGNED_INT_24_8_, GL_NEAREST);
    glGenFramebuffers(1, &g.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.color, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, g.depth, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Log::Error("Environment HDR framebuffer incomplete");
    glGenFramebuffers(1, &g.copyFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g.copyFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.copyColor, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, g.copyDepth, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Log::Error("Environment copy framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void UploadField(Renderer::EnvGpu& g, const EnvRenderSettings& e) {
    if (!e.field || e.fieldSize <= 0) { g.fieldParams = glm::vec4(0.0f); return; }
    g.fieldParams = glm::vec4(e.fieldOrigin, e.fieldCell, static_cast<float>(e.fieldSize));
    if (e.fieldVersion == g.fieldVersion) return;
    glBindTexture(GL_TEXTURE_2D, g.field);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA16F), e.fieldSize, e.fieldSize, 0, GL_RGBA, GL_HALF_FLOAT, e.field);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    g.fieldVersion = e.fieldVersion;
}

void Renderer::UpdateVegetationBuffers() {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    if (!e.vegetation || e.vegetationVersion == g.version) return;
    g.version = e.vegetationVersion;
    // Group instances into 32 m clusters per kind (culled and drawn as instanced ranges).
    struct Item { uint64_t key; const VegetationInstance* v; int kind; };
    std::vector<Item> items;
    items.reserve(e.vegetation->size());
    for (const VegetationInstance& v : *e.vegetation) {
        const int kind = v.layer < e.vegetationLayers.size() ? static_cast<int>(e.vegetationLayers[v.layer].kind) : 0;
        const int64_t cx = static_cast<int64_t>(std::floor(v.position.x / 32.0f)), cz = static_cast<int64_t>(std::floor(v.position.z / 32.0f));
        items.push_back({(static_cast<uint64_t>(kind) << 60) ^ (static_cast<uint64_t>(cx & 0x3FFFFFFF) << 30) ^ static_cast<uint64_t>(cz & 0x3FFFFFFF), &v, kind});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.key < b.key; });
    g.instData.resize(items.size() * kInstanceFloats);
    g.clusters.clear();
    for (size_t i = 0; i < items.size(); ++i) {
        const VegetationInstance& v = *items[i].v;
        float* d = &g.instData[i * kInstanceFloats];
        d[0] = v.position.x; d[1] = v.position.y; d[2] = v.position.z; d[3] = v.scale;
        d[4] = v.rotation; d[5] = v.tint; d[6] = static_cast<float>(v.layer);
        d[7] = static_cast<float>(HashU(static_cast<uint32_t>(i) * 2654435761u + static_cast<uint32_t>(v.position.x * 97.0f)) & 0xFFFF) / 65535.0f;
        const float reach = items[i].kind == 2 ? 7.0f * v.scale : items[i].kind == 1 ? 1.5f * v.scale : 0.8f;
        if (g.clusters.empty() || items[i].key != items[i - 1].key) g.clusters.push_back({static_cast<uint32_t>(i), 0, items[i].kind, v.position, v.position});
        EnvGpu::Cluster& c = g.clusters.back();
        ++c.count;
        c.min = glm::min(c.min, v.position - glm::vec3(reach, 0.0f, reach));
        c.max = glm::max(c.max, v.position + glm::vec3(reach, reach * (items[i].kind == 2 ? 1.0f : 1.2f), reach));
    }
    glBindBuffer(GL_ARRAY_BUFFER, g.instVbo);
    const size_t bytes = std::max<size_t>(g.instData.size() * sizeof(float), 64);
    if (bytes > g.instCapacity) {
        g.instCapacity = bytes * 3 / 2;
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(g.instCapacity), nullptr, GL_DYNAMIC_DRAW);
    }
    if (!g.instData.empty()) glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(g.instData.size() * sizeof(float)), g.instData.data());
}

static GLuint VegetationVao(Renderer::EnvGpu& g, const Mesh& mesh, MeshHandle h) {
    auto it = g.vaos.find(h);
    if (it != g.vaos.end()) return it->second;
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ibo);
    SetVertexLayout();
    glBindBuffer(GL_ARRAY_BUFFER, g.instVbo);
    for (GLuint a : {4u, 5u}) {
        glEnableVertexAttribArray(a);
        glVertexAttribDivisor(a, 1);
    }
    glBindVertexArray(0);
    g.vaos[h] = vao;
    return vao;
}

static void DrawCluster(Renderer::EnvGpu& g, const Mesh& mesh, GLuint vao, const Renderer::EnvGpu::Cluster& c) {
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, g.instVbo);
    const size_t offset = static_cast<size_t>(c.first) * kInstanceFloats * sizeof(float);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, kInstanceFloats * sizeof(float), reinterpret_cast<const void*>(offset));
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, kInstanceFloats * sizeof(float), reinterpret_cast<const void*>(offset + 4 * sizeof(float)));
    glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(mesh.indexCount), GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(c.count));
}

void Renderer::DrawVegetation(const glm::mat4& lightVP, bool grassOnly) {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    if (g.clusters.empty()) return;
    Shader& s = g.veg;
    s.Bind();
    SetLightingUniforms(s);
    s.SetMat4("uViewProj", m_viewProj);
    s.SetMat4("uLightViewProj", lightVP);
    s.SetVec3("uWind", e.wind);
    s.SetFloat("uTime", e.realTime);
    s.SetFloat("uAmbient", lighting.ambientIntensity);
    s.SetFloat("uShadowTexel", 1.0f / static_cast<float>(m_shadowSize));
    s.SetInt("uShadowsEnabled", lighting.shadows && !grassOnly ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex);
    s.SetInt("uShadowMap", 0);
    BindWeatherUniforms(s, 5);
    glm::vec4 colors[16];
    for (size_t i = 0; i < 16; ++i) colors[i] = i < e.vegetationLayers.size() ? glm::vec4(e.vegetationLayers[i].color, 1.0f) : glm::vec4(0.3f, 0.45f, 0.15f, 1.0f);
    s.SetVec4Array("uLayerColor", colors, 16);
    glDisable(GL_CULL_FACE);
    const QualitySettings& q = e.quality;
    const glm::vec2 cam(m_camera.position.x, m_camera.position.z);
    for (const EnvGpu::Cluster& c : g.clusters) {
        if (grassOnly && c.kind != 0) continue;
        const float maxD = c.kind == 0 ? q.grassDistance : c.kind == 1 ? std::min(q.treeDistance, 220.0f) : q.treeDistance;
        const glm::vec2 closest = glm::clamp(cam, glm::vec2(c.min.x, c.min.z), glm::vec2(c.max.x, c.max.z));
        const float d = glm::distance(closest, cam);
        if (d > maxD || !m_frustum.IntersectsAABB(c.min, c.max)) continue;
        s.SetFloat("uMaxDistance", maxD);
        auto draw = [&](MeshHandle h, int kind) {
            const Mesh* mesh = m_meshes.Get(h);
            if (!mesh) return;
            s.SetInt("uKind", kind);
            DrawCluster(g, *mesh, VegetationVao(g, *mesh, h), c);
            ++m_envStats.vegetationDraws;
        };
        if (c.kind == 0) { draw(g.grass, 0); m_envStats.grassInstances += c.count; }
        else if (c.kind == 1) { draw(g.bush, 1); m_envStats.bushInstances += c.count; }
        else {
            draw(g.trunk, 2);
            draw(d < 110.0f ? g.canopy : g.canopyLow, 3);
            m_envStats.treeInstances += c.count;
        }
    }
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
}

void Renderer::DrawVegetationShadows(const glm::mat4& lightVP) {
    if (!m_env || !m_env->ok) return;
    EnvGpu& g = *m_env;
    if (g.clusters.empty()) return;
    g.vegShadow.Bind();
    g.vegShadow.SetMat4("uLightViewProj", lightVP);
    Frustum lf;
    lf.Extract(lightVP);
    glDisable(GL_CULL_FACE);
    for (const EnvGpu::Cluster& c : g.clusters) {
        if (c.kind == 0 || !lf.IntersectsAABB(c.min, c.max)) continue;
        for (MeshHandle h : c.kind == 1 ? std::initializer_list<MeshHandle>{g.bush} : std::initializer_list<MeshHandle>{g.trunk, g.canopyLow}) {
            const Mesh* mesh = m_meshes.Get(h);
            if (mesh) DrawCluster(g, *mesh, VegetationVao(g, *mesh, h), c);
        }
    }
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
}

void Renderer::DrawEnvironmentSky() {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    Shader& s = g.sky;
    s.Bind();
    s.SetMat4("uInvViewProj", glm::inverse(m_viewProj));
    s.SetVec3("uCameraPos", m_camera.position);
    s.SetVec3("uSunDir", glm::normalize(e.sunDirection));
    s.SetVec3("uMoonDir", glm::normalize(e.moonDirection));
    s.SetVec3("uSunColor", e.sunColor);
    s.SetFloat("uSunStrength", e.sunStrength);
    s.SetFloat("uMoonStrength", e.moonStrength);
    s.SetFloat("uMoonPhase", e.moonPhase);
    s.SetFloat("uStars", e.starVisibility * e.nightBrightness);
    s.SetFloat("uCloud", e.cloudCover);
    s.SetFloat("uCloudDark", e.cloudDarkness);
    s.SetFloat("uHaze", e.haze);
    s.SetFloat("uTime", e.gameTime);
    s.SetFloat("uLightning", e.lightning);
    s.SetFloat("uNight", e.nightBrightness);
    s.SetVec2("uCloudOffset", e.cloudOffset);
    s.SetVec3("uSkyZenith", lighting.skyZenith);
    s.SetVec3("uSkyHorizon", lighting.skyHorizon);
    glBindVertexArray(m_emptyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
}

void Renderer::DrawWater(const glm::mat4&) {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    if (e.water.empty()) return;
    Shader& s = g.water;
    s.Bind();
    SetLightingUniforms(s);
    s.SetMat4("uViewProj", m_viewProj);
    s.SetMat4("uView", m_view);
    s.SetMat4("uProj", m_proj);
    s.SetMat4("uInvProj", glm::inverse(m_proj));
    s.SetMat4("uInvViewProj", glm::inverse(m_viewProj));
    s.SetVec2("uScreen", glm::vec2(m_width, m_height));
    s.SetFloat("uAmbient", lighting.ambientIntensity);
    s.SetFloat("uTime", e.realTime); // waves move in real time (the same clock as buoyancy)
    s.SetFloat("uRain", e.rain);
    s.SetInt("uSSR", e.quality.screenSpaceReflections ? 1 : 0);
    s.SetInt("uUnderwater", e.underwater ? 1 : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g.copyColor);
    s.SetInt("uSceneColor", 0);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, g.copyDepth);
    s.SetInt("uSceneDepth", 1);
    BindWeatherUniforms(s, 5);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(g.waterVao);
    for (const EnvWaterBody& w : e.water) {
        const glm::vec3 mn(w.min.x, w.level - 2.0f, w.min.y), mx(w.max.x, w.level + 2.0f, w.max.y);
        if (!m_frustum.IntersectsAABB(mn, mx)) continue;
        glm::vec4 a[4]{}, b[4]{};
        for (size_t i = 0; i < 4 && i < w.waves.size(); ++i) {
            a[i] = glm::vec4(w.waves[i].direction, w.waves[i].amplitude, w.waves[i].wavelength);
            b[i] = glm::vec4(w.waves[i].steepness, w.waves[i].speed, 0.0f, 0.0f);
        }
        s.SetVec4Array("uWaveA", a, 4);
        s.SetVec4Array("uWaveB", b, 4);
        s.SetVec4("uBounds", glm::vec4(w.min, w.max));
        s.SetFloat("uLevel", w.level);
        s.SetVec3("uAbsorption", w.absorption);
        s.SetVec3("uScatter", w.scatter);
        s.SetFloat("uTurbidity", w.turbidity);
        s.SetVec2("uFlow", w.flow);
        glDrawElements(GL_TRIANGLES, g.waterIndices, GL_UNSIGNED_INT, nullptr);
        ++m_envStats.waterBodies;
    }
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
}

// ============================================================================ Particles
void Renderer::SimulateParticles() {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    if (!g.gpuParticles) return;
    const int capacity = std::clamp(e.quality.maxParticles, 4096, 262144);
    if (capacity != g.capacity) {
        g.capacity = capacity;
        g.precip = std::min(capacity / 2, 40000);
        std::vector<float> init(static_cast<size_t>(capacity) * kParticleFloats, 0.0f);
        for (int i = 0; i < capacity; ++i) init[static_cast<size_t>(i) * kParticleFloats + 3] = -1.0f; // dead
        if (!g.particles) glGenBuffers(1, &g.particles);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.particles);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(init.size() * sizeof(float)), init.data(), GL_DYNAMIC_DRAW);
        if (!g.spawns) glGenBuffers(1, &g.spawns);
        if (!g.spawnIdx) glGenBuffers(1, &g.spawnIdx);
        g.ring = 0;
    }
    const float dt = std::clamp(e.realDt, 0.0f, 0.1f);
    g.simTime += dt;
    // CPU side: spawn requests from emitters (continuous) and bursts (splashes, sprays).
    g.spawnData.clear();
    g.spawnIndex.clear();
    const int emitterSlots = g.capacity - g.precip;
    auto spawn = [&](int kind, const glm::vec3& p, const glm::vec3& v, float size, float life, const glm::vec4& color, float gravity,
                     int flags, float growth, float drag, float wind) {
        if (emitterSlots <= 0 || g.spawnIndex.size() >= 8192) return;
        const float f[kParticleFloats] = {p.x, p.y, p.z, life, v.x, v.y, v.z, size, color.r, color.g, color.b, color.a,
                                          static_cast<float>(kind), life, gravity, static_cast<float>(flags), growth, drag, wind, Rand01(g.rng)};
        g.spawnData.insert(g.spawnData.end(), f, f + kParticleFloats);
        g.spawnIndex.push_back(static_cast<uint32_t>(g.precip) + g.ring);
        g.ring = (g.ring + 1) % static_cast<uint32_t>(emitterSlots);
    };
    auto jitter = [&](float amount) { return glm::vec3(Rand01(g.rng) - 0.5f, Rand01(g.rng) - 0.5f, Rand01(g.rng) - 0.5f) * 2.0f * amount; };
    for (const ParticleEmitterDesc& em : e.emitters) {
        if (!em.enabled || glm::distance(em.position, m_camera.position) > 250.0f) continue;
        const uint64_t key = (static_cast<uint64_t>(std::hash<std::string>{}(em.name)) * 31u) ^ static_cast<uint64_t>(std::hash<float>{}(em.position.x * 3.1f + em.position.z));
        float rate = em.rate;
        if (em.weatherScaled) rate *= std::clamp(e.rain + glm::length(e.wind) / 12.0f, 0.0f, 2.0f);
        float& acc = g.emitterAccum[key];
        acc += rate * dt;
        const int n = std::min(static_cast<int>(acc), 400);
        acc -= static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            const glm::vec3 p = em.position + jitter(1.0f) * em.areaHalfExtents;
            const glm::vec3 v = em.velocity + jitter(em.velocityJitter);
            spawn(3 + static_cast<int>(em.kind), p, v, em.size * (0.7f + 0.6f * Rand01(g.rng)), em.lifetime * (0.7f + 0.6f * Rand01(g.rng)), em.color,
                  em.gravity, (em.collide ? 1 : 0) | (em.emissive ? 2 : 0), em.kind == ParticleKind::Sparks ? 0.0f : em.sizeGrowth, em.drag, em.windInfluence); // sparks keep their size
        }
    }
    if (g.emitterAccum.size() > 512) g.emitterAccum.clear();
    for (const ParticleBurst& b : e.bursts) {
        for (int i = 0; i < std::min(b.count, 400); ++i) {
            glm::vec3 v = b.velocity;
            if (b.kind == ParticleKind::Splash) {
                const float a = Rand01(g.rng) * 6.2832f, r = 0.4f + 1.4f * Rand01(g.rng);
                v += glm::vec3(std::cos(a) * r, Rand01(g.rng) * 1.5f, std::sin(a) * r);
                spawn(7, b.position + jitter(0.1f), v, b.size * (0.6f + 0.8f * Rand01(g.rng)), 0.5f + 0.6f * Rand01(g.rng), b.color, 1.0f, 1, 0.0f, 0.4f, 0.2f);
            } else {
                v += jitter(1.0f);
                spawn(3 + static_cast<int>(b.kind), b.position + jitter(0.2f), v, b.size, 1.0f + Rand01(g.rng), b.color,
                      b.kind == ParticleKind::Sparks ? 1.0f : 0.0f, b.kind == ParticleKind::Sparks ? 3 : 0, 0.1f, 0.5f, 0.5f);
            }
        }
    }
    m_envStats.emitterSpawns = static_cast<uint32_t>(g.spawnIndex.size());
    Shader& s = g.particleSim;
    s.Bind();
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, g.particles);
    if (!g.spawnIndex.empty()) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.spawns);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(g.spawnData.size() * sizeof(float)), g.spawnData.data(), GL_STREAM_DRAW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, g.spawnIdx);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(g.spawnIndex.size() * sizeof(uint32_t)), g.spawnIndex.data(), GL_STREAM_DRAW);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, g.spawns);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, g.spawnIdx);
        s.SetInt("uMode", 0);
        s.SetInt("uSpawnCount", static_cast<int>(g.spawnIndex.size()));
        glDispatchCompute((static_cast<GLuint>(g.spawnIndex.size()) + 255) / 256, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }
    const float precipAmount = std::clamp(std::max(e.rain, e.snow * 1.3f), 0.0f, 1.0f);
    const int active = static_cast<int>(static_cast<float>(g.precip) * precipAmount * std::clamp(e.quality.renderScale * 1.5f, 0.4f, 1.0f));
    s.SetInt("uMode", 1);
    s.SetInt("uCount", g.capacity);
    s.SetInt("uPrecipCount", g.precip);
    s.SetInt("uPrecipActive", active);
    s.SetFloat("uDt", dt);
    s.SetFloat("uTime", g.simTime);
    s.SetFloat("uRain", e.rain);
    s.SetFloat("uSnow", e.snow);
    s.SetVec3("uWind", e.wind);
    s.SetVec3("uCamera", m_camera.position);
    glActiveTexture(GL_TEXTURE0 + 5);
    glBindTexture(GL_TEXTURE_2D, g.field);
    s.SetInt("uField", 5);
    s.SetVec4("uFieldParams", g.fieldParams);
    glDispatchCompute((static_cast<GLuint>(g.capacity) + 255) / 256, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT);
    m_envStats.precipitation = static_cast<uint32_t>(active);
    m_envStats.particles = static_cast<uint32_t>(g.capacity);
    m_envStats.gpuParticles = true;
}

void Renderer::DrawParticles() {
    EnvGpu& g = *m_env;
    if (!g.gpuParticles || !g.particles) return;
    Shader& s = g.particleRender;
    s.Bind();
    s.SetMat4("uViewProj", m_viewProj);
    s.SetMat4("uInvProj", glm::inverse(m_proj));
    s.SetVec3("uCameraPos", m_camera.position);
    const glm::mat4 inv = glm::inverse(m_view);
    s.SetVec3("uCameraRight", glm::vec3(inv[0]));
    s.SetVec3("uCameraUp", glm::vec3(inv[1]));
    s.SetVec2("uScreen", glm::vec2(m_width, m_height));
    s.SetVec3("uSunColor", lighting.sunColor);
    s.SetVec3("uSkyZenith", lighting.skyZenith);
    s.SetFloat("uSunIntensity", lighting.sunIntensity);
    s.SetFloat("uAmbient", lighting.ambientIntensity);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, g.copyDepth);
    s.SetInt("uSceneDepth", 1);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, g.particles);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(g.particleVao);
    glDrawArrays(GL_TRIANGLES, 0, g.capacity * 6);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

// ============================================================================ Composite
void Renderer::Composite(uint32_t target, const glm::mat4& lightVP, bool overlay) {
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glViewport(0, 0, m_width, m_height);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    if (overlay) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
    else glDisable(GL_BLEND);
    Shader& s = g.composite;
    s.Bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g.color);
    s.SetInt("uColor", 0);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, g.depth);
    s.SetInt("uDepth", 1);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex);
    s.SetInt("uShadowMap", 2);
    s.SetInt("uOverlay", overlay ? 1 : 0);
    s.SetMat4("uInvViewProj", glm::inverse(m_viewProj));
    s.SetMat4("uLightViewProj", lightVP);
    s.SetVec3("uCameraPos", m_camera.position);
    s.SetVec3("uSunDir", glm::normalize(lighting.sunDirection));
    s.SetVec3("uSunColor", lighting.sunColor);
    s.SetVec3("uFogColor", e.fogColor);
    s.SetVec3("uSkyZenith", lighting.skyZenith);
    s.SetVec3("uSkyHorizon", lighting.skyHorizon);
    s.SetFloat("uSunIntensity", lighting.sunIntensity);
    s.SetFloat("uAmbient", lighting.ambientIntensity);
    s.SetFloat("uExposure", lighting.exposure);
    s.SetFloat("uFogDensity", e.fogDensity);
    s.SetFloat("uFogFalloff", e.fogHeightFalloff);
    s.SetFloat("uFogBase", e.fogBaseHeight);
    s.SetFloat("uVolumetric", e.volumetricStrength);
    s.SetFloat("uTime", e.realTime);
    s.SetFloat("uMaxDistance", 150.0f);
    s.SetInt("uSteps", std::clamp(e.quality.volumetricSteps, 4, 96));
    s.SetInt("uShadowsEnabled", lighting.shadows ? 1 : 0);
    glm::vec4 mins[8]{}, maxs[8]{};
    glm::vec3 colors[8]{};
    const int count = static_cast<int>(std::min<size_t>(e.fogVolumes.size(), 8));
    for (int i = 0; i < count; ++i) {
        mins[i] = glm::vec4(e.fogVolumes[static_cast<size_t>(i)].min, e.fogVolumes[static_cast<size_t>(i)].density);
        maxs[i] = glm::vec4(e.fogVolumes[static_cast<size_t>(i)].max, e.fogVolumes[static_cast<size_t>(i)].edgeFade);
        colors[i] = e.fogVolumes[static_cast<size_t>(i)].color;
    }
    s.SetInt("uFogCount", count);
    s.SetVec4Array("uFogMin", mins, 8);
    s.SetVec4Array("uFogMax", maxs, 8);
    glUniform3fv(s.Location("uFogVolColor"), 8, &colors[0].x);
    const bool under = e.underwater && e.underwaterBody >= 0 && e.underwaterBody < static_cast<int>(e.water.size());
    s.SetInt("uUnderwater", under ? 1 : 0);
    if (under) {
        s.SetVec3("uWaterAbsorption", e.water[static_cast<size_t>(e.underwaterBody)].absorption);
        s.SetVec3("uWaterScatter", e.water[static_cast<size_t>(e.underwaterBody)].scatter);
    }
    glBindVertexArray(m_emptyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE0);
}

// ============================================================================ Frame paths
void Renderer::RenderRasterEnvironment(uint32_t target) {
    m_envStats = EnvironmentRenderStats{};
    if (!EnsureEnvironmentGpu()) {
        const EnvRenderSettings* saved = environment;
        environment = nullptr;
        EndFrame(target); // basic renderer
        environment = saved;
        return;
    }
    m_envStats.active = true;
    EnvGpu& g = *m_env;
    EnsureTargets(g, m_width, m_height);
    UploadField(g, *environment);
    UpdateVegetationBuffers();

    const glm::mat4 lightVP = ComputeLightViewProjection();
    RenderShadowPass(lightVP);

    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, m_width, m_height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    DrawOpaque(lightVP, true);
    DrawVegetation(lightVP, false);
    DrawEnvironmentSky();

    // Water reads the opaque scene (refraction, reflections) from a copy.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.copyFbo);
    glBlitFramebuffer(0, 0, m_width, m_height, 0, 0, m_width, m_height, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glEnable(GL_DEPTH_TEST);
    DrawWater(lightVP);
    if (!environment->water.empty()) { // particles fade against the water surface too
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.copyFbo);
        glBlitFramebuffer(0, 0, m_width, m_height, 0, 0, m_width, m_height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    }
    SimulateParticles();
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, m_width, m_height);
    DrawParticles();

    Composite(target, lightVP, false);
    glDisable(GL_DEPTH_TEST);
    DrawLines();
    glEnable(GL_DEPTH_TEST);
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::OverlayPathTracedEnvironment(uint32_t target) {
    const EnvironmentRenderStats traced = m_envStats; // what SubmitEnvironmentPathTraced counted this frame
    m_envStats = EnvironmentRenderStats{};
    m_envStats.ptTrees = traced.ptTrees;
    m_envStats.ptWater = traced.ptWater;
    m_envStats.ptGrass = traced.ptGrass;
    if (!EnsureEnvironmentGpu()) return;
    m_envStats.active = true;
    EnvGpu& g = *m_env;
    EnsureTargets(g, m_width, m_height);
    UploadField(g, *environment);
    UpdateVegetationBuffers();
    // Depth pre-pass of the scene so the overlay hides behind traced geometry.
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, m_width, m_height);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    m_shadowShader.Bind();
    m_shadowShader.SetMat4("uLightViewProj", m_viewProj);
    m_shadowShader.SetFloat("uAlphaCutoff", 0.0f);
    for (uint32_t index : m_visible) {
        const DrawCommand& cmd = m_commands[index];
        if (cmd.material.transmission > 0.5f) continue; // see-through: particles stay visible behind it
        m_shadowShader.SetMat4("uModel", cmd.model);
        DrawMesh(cmd);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (!pathTracedGrass) DrawVegetation(m_viewProj, true); // grass as an overlay (not traced)
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.copyFbo);
    glBlitFramebuffer(0, 0, m_width, m_height, 0, 0, m_width, m_height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    SimulateParticles();
    glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
    glViewport(0, 0, m_width, m_height);
    DrawParticles();
    Composite(target, m_viewProj, true);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
}

void Renderer::SubmitEnvironmentPathTraced() {
    if (!EnsureEnvironmentGpu()) return;
    EnvGpu& g = *m_env;
    const EnvRenderSettings& e = *environment;
    m_envStats = EnvironmentRenderStats{};
    // Grass: thousands of instances of one shared clump BLAS (never rebuilt); wind is a per-frame shear in
    // the instance transform. Density thins out with distance exactly like the raster shader does.
    if (e.vegetation && pathTracedGrass) {
        const float maxD = std::max(e.quality.grassDistance, 10.0f);
        const float wind = std::min(glm::length(e.wind), 30.0f);
        const glm::vec2 wdir = wind > 0.01f ? glm::vec2(e.wind.x, e.wind.z) / glm::length(e.wind) : glm::vec2(1.0f, 0.0f);
        const float gust = std::sin(e.realTime * 0.6f) * 0.5f + 0.5f; // (the raster shader adds a spatial phase; here per frame)
        struct Cand { float d; const VegetationInstance* v; };
        std::vector<Cand> grass;
        const uint32_t cap = 30000;
        for (const VegetationInstance& v : *e.vegetation) {
            if (v.layer >= e.vegetationLayers.size() || e.vegetationLayers[v.layer].kind != VegetationKind::Grass) continue;
            const float d = glm::distance(glm::vec2(v.position.x, v.position.z), glm::vec2(m_camera.position.x, m_camera.position.z));
            if (d > maxD) continue;
            const float keep = 1.0f - glm::smoothstep(0.25f, 1.0f, d / maxD);
            uint32_t bx, bz;
            std::memcpy(&bx, &v.position.x, 4);
            std::memcpy(&bz, &v.position.z, 4);
            uint32_t seed = HashU(bx ^ HashU(bz));
            if (Rand01(seed) > keep * keep + 0.05f) continue;
            grass.push_back({d, &v});
        }
        if (grass.size() > cap) {
            std::nth_element(grass.begin(), grass.begin() + cap, grass.end(), [](const Cand& a, const Cand& b) { return a.d < b.d; });
            grass.resize(cap);
        }
        for (const Cand& c : grass) {
            const VegetationInstance& v = *c.v;
            const VegetationLayer& L = e.vegetationLayers[v.layer];
            const float phase = static_cast<float>(v.rotation) * 6.0f;
            const float wave = std::sin(e.realTime * 1.7f + (v.position.x * wdir.x + v.position.z * wdir.y) * 0.35f + phase) * 0.5f + 0.5f;
            // Tip displacement of the raster shader (bend = h^2 * k), linearised as a shear at a typical blade height.
            const float k = (0.15f + 0.06f * wind) * (0.4f + 0.6f * wave) * (0.6f + 0.4f * gust);
            const float shear = 0.45f * k / std::max(v.scale, 0.05f);
            glm::mat4 model = glm::translate(glm::mat4(1.0f), v.position);
            glm::mat4 sh(1.0f);
            sh[1][0] = wdir.x * shear;
            sh[1][2] = wdir.y * shear;
            model = model * sh * glm::rotate(glm::mat4(1.0f), v.rotation, glm::vec3(0, 1, 0)) * glm::scale(glm::mat4(1.0f), glm::vec3(v.scale));
            DrawCommand cmd;
            cmd.model = model;
            cmd.mesh = g.grass;
            cmd.material = Material{L.color * (1.0f + v.tint * 0.18f), 0.0f, 0.8f};
            cmd.material.doubleSided = true;
            cmd.castShadows = false; // (the raster shadow map is not used in traced frames)
            Submit(cmd);
            ++m_envStats.ptGrass;
        }
    }
    // Trees and bushes near the camera become traced instances.
    if (e.vegetation) {
        std::vector<std::pair<float, const VegetationInstance*>> near;
        for (const VegetationInstance& v : *e.vegetation) {
            if (v.layer >= e.vegetationLayers.size() || e.vegetationLayers[v.layer].kind == VegetationKind::Grass) continue;
            const float d = glm::distance(v.position, m_camera.position);
            if (d < 160.0f) near.emplace_back(d, &v);
        }
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        if (near.size() > 400) near.resize(400);
        for (const auto& [d, v] : near) {
            const VegetationLayer& L = e.vegetationLayers[v->layer];
            // Wind sway as a per-frame shear of the instance (the BLAS is shared and never rebuilt): the raster shader's
            // bend (tree h^2 * 0.0012 w, bush h * 0.018 w) linearised at a typical height.
            const float windSpeed = std::min(glm::length(e.wind), 30.0f);
            const glm::vec2 windDir = windSpeed > 0.01f ? glm::vec2(e.wind.x, e.wind.z) / glm::length(e.wind) : glm::vec2(1.0f, 0.0f);
            const float swayWave = std::sin(e.realTime * 1.7f + (v->position.x * windDir.x + v->position.z * windDir.y) * 0.35f + v->rotation * 6.0f) * 0.5f + 0.5f;
            const float swayShear = (L.kind == VegetationKind::Tree ? 3.0f * 0.0012f * windSpeed * (0.6f + 0.4f * swayWave)
                                                                    : 0.018f * windSpeed * (0.5f + 0.5f * swayWave)) / std::max(v->scale, 0.05f);
            glm::mat4 sway(1.0f);
            sway[1][0] = windDir.x * swayShear;
            sway[1][2] = windDir.y * swayShear;
            const glm::mat4 model = glm::translate(glm::mat4(1.0f), v->position) * sway * glm::rotate(glm::mat4(1.0f), v->rotation, glm::vec3(0, 1, 0)) *
                                    glm::scale(glm::mat4(1.0f), glm::vec3(v->scale));
            const glm::vec3 leaf = L.color * (1.0f + v->tint * 0.18f);
            DrawCommand cmd;
            cmd.model = model;
            if (L.kind == VegetationKind::Tree) {
                cmd.mesh = g.trunk;
                cmd.material = Material{glm::vec3(0.23f, 0.17f, 0.12f), 0.0f, 0.9f};
                Submit(cmd);
                cmd.mesh = d < 110.0f ? g.canopy : g.canopyLow;
            } else cmd.mesh = g.bush;
            cmd.material = Material{leaf, 0.0f, 0.75f};
            cmd.material.doubleSided = true;
            Submit(cmd);
            ++m_envStats.ptTrees;
        }
    }
    // Water: wave-animated grids, a smooth dielectric (refraction and reflection by the tracer).
    g.ptWaterVerts.resize(e.water.size());
    g.ptWater.resize(e.water.size());
    for (size_t b = 0; b < e.water.size(); ++b) {
        const EnvWaterBody& w = e.water[b];
        std::vector<Vertex>& verts = g.ptWaterVerts[b];
        const int grid = std::clamp(static_cast<int>(std::ceil(std::max(w.max.x - w.min.x, w.max.y - w.min.y) / kPtWaterCell)), kPtWaterMinGrid, kPtWaterMaxGrid);
        MeshHandle& gridMesh = g.ptWaterMeshes[grid];
        if (gridMesh == InvalidMesh) { // a CPU-animated unit grid (its BLAS is rebuilt like a skinned mesh)
            MeshData pt;
            for (int z = 0; z <= grid; ++z)
                for (int x = 0; x <= grid; ++x)
                    pt.vertices.push_back({{static_cast<float>(x) / grid, 0.0f, static_cast<float>(z) / grid}, {0, 1, 0}, {static_cast<float>(x) / grid, static_cast<float>(z) / grid}});
            for (int z = 0; z < grid; ++z)
                for (int x = 0; x < grid; ++x) {
                    const uint32_t a = static_cast<uint32_t>(z * (grid + 1) + x), b = a + 1, c = a + grid + 1, d = c + 1;
                    for (uint32_t i : {a, c, b, b, c, d}) pt.indices.push_back(i);
                }
            gridMesh = m_meshes.Add(std::format("water_pt_grid_{}", grid), pt);
        }
        verts.resize(static_cast<size_t>((grid + 1) * (grid + 1)));
        AABB bounds{glm::vec3(w.min.x, w.level - 1.0f, w.min.y), glm::vec3(w.max.x, w.level + 1.0f, w.max.y)};
        for (int z = 0; z <= grid; ++z)
            for (int x = 0; x <= grid; ++x) {
                const glm::vec2 uv(static_cast<float>(x) / grid, static_cast<float>(z) / grid);
                const glm::vec2 xz = glm::mix(w.min, w.max, uv);
                glm::vec3 n;
                const float edge = std::min({uv.x, 1.0f - uv.x, uv.y, 1.0f - uv.y}) < 0.02f ? 0.0f : 1.0f;
                const float h = GerstnerHeight(w.waves, xz, e.realTime, &n) * edge;
                verts[static_cast<size_t>(z * (grid + 1) + x)] = {{xz.x, w.level + h, xz.y}, edge > 0.0f ? n : glm::vec3(0, 1, 0), uv};
            }
        SkinnedGeometry& sg = g.ptWater[b];
        sg.id = 0x5741544552000000ull + (static_cast<uint64_t>(grid) << 16) + b; // "WATER" (the grid size is part of the identity)
        sg.version = static_cast<uint64_t>(e.realTime * 20.0f) + 1; // 20 Hz BLAS refits
        sg.vertices = &verts;
        sg.bounds = bounds;
        DrawCommand cmd;
        cmd.mesh = gridMesh;
        cmd.model = glm::mat4(1.0f);
        cmd.skinned = &sg;
        cmd.castShadows = false;
        cmd.material = Material{glm::vec3(1.0f), 0.0f, 0.03f};
        cmd.material.water = true; // dielectric surface + absorbing / scattering volume (see pathtrace.comp)
        cmd.material.ior = w.ior;
        cmd.material.absorption = w.absorption;
        cmd.material.scatter = w.scatter;
        cmd.material.turbidity = w.turbidity;
        cmd.material.doubleSided = true;
        Submit(cmd);
        ++m_envStats.ptWater;
    }
}

} // namespace mage
