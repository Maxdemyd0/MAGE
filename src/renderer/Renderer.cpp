// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "renderer/Renderer.h"
#include "raytracing/PathTracer.h"
#include "renderer/GL.h"
#include "core/Log.h"
#include "renderer/EnvironmentRender.h"
#include "renderer/EnvironmentShaders.h"
#include "renderer/vk/VulkanRaster.h"
#include <imgui.h>
#ifdef MAGE_HAS_VULKAN_RT
#include "raytracing/VulkanContext.h"
#endif

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>

#ifndef MAGE_HAS_VULKAN_RT
namespace mage::vk { class Context {}; } // the Vulkan device type only exists in builds with Vulkan
#endif

namespace mage {

using namespace gl;

// ============================================================================ Shaders
namespace {

// Shared GLSL helpers: sky gradient + tonemapping.
#define MAGE_GLSL_COMMON                                                                          \
    "uniform vec3 uSkyZenith;\n"                                                                  \
    "uniform vec3 uSkyHorizon;\n"                                                                 \
    "uniform vec3 uGroundColor;\n"                                                                \
    "uniform vec3 uSunDir;\n"                                                                     \
    "uniform vec3 uSunColor;\n"                                                                   \
    "uniform float uExposure;\n"                                                                  \
    "vec3 SkyColor(vec3 dir) {\n"                                                                 \
    "    float y = dir.y;\n"                                                                      \
    "    vec3 sky = mix(uSkyHorizon, uSkyZenith, pow(clamp(y, 0.0, 1.0), 0.55));\n"               \
    "    vec3 ground = mix(uSkyHorizon * 0.85, uGroundColor, clamp(-y * 3.0, 0.0, 1.0));\n"       \
    "    return y >= 0.0 ? sky : ground;\n"                                                       \
    "}\n"                                                                                         \
    "vec3 ACES(vec3 x) {\n"                                                                       \
    "    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;\n"                         \
    "    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);\n"                    \
    "}\n"                                                                                         \
    "vec3 Present(vec3 hdr) { return pow(ACES(hdr * uExposure), vec3(1.0 / 2.2)); }\n"

const char* kPbrVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
uniform mat4 uModel;
uniform mat3 uNormalMatrix;
uniform mat4 uViewProj;
uniform mat4 uLightViewProj;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vLightPos;
void main() {
    vec4 world = uModel * vec4(aPosition, 1.0);
    vWorldPos = world.xyz;
    vNormal = uNormalMatrix * aNormal;
    vUV = aUV;
    vLightPos = uLightViewProj * world;
    gl_Position = uViewProj * world;
}
)";

const char* kPbrFS = "#version 410 core\n" MAGE_GLSL_COMMON MAGE_GLSL_WEATHER R"(
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vLightPos;
out vec4 FragColor;

uniform vec3 uAlbedo;
uniform float uMetallic;
uniform float uRoughness;
uniform float uChecker;
uniform vec3 uEmissive;
uniform sampler2D uBaseColorMap;
uniform sampler2D uMetalRoughMap;
uniform sampler2D uNormalMap;
uniform sampler2D uEmissiveMap;
uniform int uHasNormalMap;
uniform float uNormalScale;
uniform float uAlpha;
uniform float uAlphaCutoff;
uniform vec3 uCameraPos;
uniform float uSunIntensity;
uniform float uAmbient;
uniform float uFogDensity;
uniform sampler2DShadow uShadowMap;
uniform int uShadowsEnabled;
uniform float uShadowTexel;
uniform int uEnv;               // 1: environment render path (weather on materials, HDR output)

const float PI = 3.14159265359;

float DistributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}
float GeometrySchlickGGX(float NdotX, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / (NdotX * (1.0 - k) + k);
}
vec3 FresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
float ShadowFactor(vec3 N, vec3 L) {
    if (uShadowsEnabled == 0) return 1.0;
    vec3 p = vLightPos.xyz / vLightPos.w * 0.5 + 0.5;
    if (p.z > 1.0 || p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) return 1.0;
    float bias = max(0.0025 * (1.0 - dot(N, L)), 0.0007);
    float sum = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            sum += texture(uShadowMap, vec3(p.xy + vec2(x, y) * uShadowTexel, p.z - bias));
    return sum / 9.0;
}

// Tangent frame from screen-space derivatives (no per-vertex tangents needed).
vec3 PerturbNormal(vec3 N, vec3 sampleN) {
    vec3 dp1 = dFdx(vWorldPos), dp2 = dFdy(vWorldPos);
    vec2 duv1 = dFdx(vUV), duv2 = dFdy(vUV);
    vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-20) return N;
    float inv = inversesqrt(m);
    // glTF: +Y of the map points towards decreasing V, so the V-derivative bitangent is flipped.
    return normalize(T * inv * sampleN.x - B * inv * sampleN.y + N * sampleN.z);
}

void main() {
    vec4 base = texture(uBaseColorMap, vUV);
    if (uAlphaCutoff > 0.0 && base.a * uAlpha < uAlphaCutoff) discard;
    vec3 albedo = uAlbedo * base.rgb;
    vec4 mr = texture(uMetalRoughMap, vUV);
    float metallic = uMetallic * mr.b;
    if (uChecker > 0.0) {
        vec2 cell = floor(vWorldPos.xz / uChecker);
        float checker = mod(cell.x + cell.y, 2.0);
        vec2 f = fract(vWorldPos.xz / (uChecker * 8.0));
        float line = step(0.995, max(f.x, f.y)) + step(max(f.x, f.y), 0.005);
        albedo *= mix(0.55, 1.0, checker) * (1.0 - 0.35 * clamp(line, 0.0, 1.0));
    }

    vec3 N = normalize(gl_FrontFacing ? vNormal : -vNormal);
    vec3 geoN = N;
    if (uHasNormalMap != 0) {
        vec3 nm = texture(uNormalMap, vUV).xyz * 2.0 - 1.0;
        N = PerturbNormal(N, vec3(nm.xy * uNormalScale, nm.z));
    }
    float roughness = clamp(uRoughness * mr.g, 0.04, 1.0);
    if (uEnv != 0) ApplyWeather(vWorldPos, geoN, albedo, roughness, metallic, N);
    vec3 V = normalize(uCameraPos - vWorldPos);
    vec3 L = normalize(uSunDir);
    vec3 H = normalize(V + L);
    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotH = max(dot(N, H), 0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);
    float D = DistributionGGX(NdotH, roughness);
    float G = GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
    vec3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);

    float shadow = ShadowFactor(N, L);
    vec3 direct = (kD * albedo / PI + specular) * uSunColor * uSunIntensity * NdotL * shadow;

    // Hemispheric ambient + cheap sky reflection for metals.
    vec3 hemi = mix(uGroundColor, mix(uSkyHorizon, uSkyZenith, 0.5), N.y * 0.5 + 0.5) * uAmbient;
    vec3 Fa = FresnelSchlick(NdotV, F0);
    vec3 R = reflect(-V, N);
    vec3 ambient = (1.0 - Fa) * (1.0 - metallic) * albedo * hemi
                 + Fa * SkyColor(R) * uAmbient * (1.0 - roughness * 0.85);

    vec3 color = direct + ambient + uEmissive * texture(uEmissiveMap, vUV).rgb;
    if (uEnv != 0) { FragColor = vec4(color, 1.0); return; } // fog and tonemapping happen in the composite pass

    float dist = length(uCameraPos - vWorldPos);
    float fog = 1.0 - exp(-pow(dist * uFogDensity, 1.6));
    color = mix(color, SkyColor(-V), clamp(fog, 0.0, 1.0));

    FragColor = vec4(Present(color), 1.0);
}
)";

const char* kShadowVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;
layout(location = 2) in vec2 aUV;
uniform mat4 uLightViewProj;
uniform mat4 uModel;
out vec2 vUV;
void main() { vUV = aUV; gl_Position = uLightViewProj * uModel * vec4(aPosition, 1.0); }
)";

const char* kShadowFS = R"(#version 410 core
in vec2 vUV;
uniform sampler2D uBaseColorMap;
uniform float uAlpha;
uniform float uAlphaCutoff;
void main() { if (uAlphaCutoff > 0.0 && texture(uBaseColorMap, vUV).a * uAlpha < uAlphaCutoff) discard; }
)";

const char* kSkyVS = R"(#version 410 core
out vec2 vNdc;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vNdc = p;
    gl_Position = vec4(p, 1.0, 1.0);
}
)";

const char* kSkyFS = "#version 410 core\n" MAGE_GLSL_COMMON R"(
in vec2 vNdc;
out vec4 FragColor;
uniform mat4 uInvViewProj;
uniform vec3 uCameraPos;
uniform float uSunIntensity;
void main() {
    vec4 world = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(world.xyz / world.w - uCameraPos);
    vec3 color = SkyColor(dir);
    float sun = max(dot(dir, normalize(uSunDir)), 0.0);
    color += uSunColor * (pow(sun, 2000.0) * 30.0 + pow(sun, 12.0) * 0.25) * (uSunIntensity / 3.0);
    FragColor = vec4(Present(color), 1.0);
}
)";

const char* kLineVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aColor;
uniform mat4 uViewProj;
out vec3 vColor;
void main() { vColor = aColor; gl_Position = uViewProj * vec4(aPosition, 1.0); }
)";

const char* kLineFS = R"(#version 410 core
in vec3 vColor;
out vec4 FragColor;
void main() { FragColor = vec4(vColor, 1.0); }
)";

const char* kBlitVS = R"(#version 410 core
out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";

const char* kBlitFS = R"(#version 410 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uImage;
void main() { FragColor = vec4(texture(uImage, vUV).rgb, 1.0); }
)";

#undef MAGE_GLSL_COMMON

} // namespace

// ============================================================================ Lifetime

namespace {
void WriteBmpTopDown(const std::string& path, const std::vector<uint8_t>& rgba, int width, int height) {
    std::vector<uint8_t> bgra(rgba.size());
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t src = (static_cast<size_t>(height - 1 - y) * width + x) * 4; // BMP rows are bottom-up
            const size_t dst = (static_cast<size_t>(y) * width + x) * 4;
            bgra[dst] = rgba[src + 2]; bgra[dst + 1] = rgba[src + 1]; bgra[dst + 2] = rgba[src]; bgra[dst + 3] = 255;
        }
    uint8_t header[54] = {'B', 'M'};
    auto put32 = [&](int offset, uint32_t v) { for (int i = 0; i < 4; ++i) header[offset + i] = static_cast<uint8_t>(v >> (8 * i)); };
    put32(2, 54 + static_cast<uint32_t>(bgra.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(width));
    put32(22, static_cast<uint32_t>(height));
    header[26] = 1;
    header[28] = 32;
    put32(34, static_cast<uint32_t>(bgra.size()));
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
}
} // namespace

void Renderer::EndFrame(uint32_t targetFramebuffer) {
    // GL / Vulkan parity capture (MAGE_VK_PARITY=<file prefix>): renders one frame with both backends, writes
    // <prefix>_gl.bmp, <prefix>_vk.bmp and <prefix>_diff.bmp and logs the difference.
    static const char* parityPrefix = std::getenv("MAGE_VK_PARITY");
    if (!parityPrefix || m_parityDone || m_frameIndex < 20 || !VulkanRasterAvailable() || (pathTracing && PathTracingAvailable())) {
        EndFrameGl(targetFramebuffer);
        return;
    }
    EndFrameGl(targetFramebuffer);
    m_parityDone = true;

    const int w = m_width, h = m_height;
    std::vector<uint8_t> glPixels(static_cast<size_t>(w) * h * 4), vkPixels;
    glBindFramebuffer(GL_FRAMEBUFFER, targetFramebuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, glPixels.data()); // bottom-up
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    std::vector<uint8_t> glTop(glPixels.size());
    for (int y = 0; y < h; ++y) std::copy_n(&glPixels[static_cast<size_t>(h - 1 - y) * w * 4], static_cast<size_t>(w) * 4, &glTop[static_cast<size_t>(y) * w * 4]);
    const bool ok = CaptureVulkan(w, h, vkPixels, environment && environment->enabled ? 150 : 0);
    if (!ok) { Log::Warn("Vulkan parity capture failed"); return; }
    double sum = 0.0;
    size_t differing = 0;
    std::vector<uint8_t> diff(glTop.size());
    for (size_t i = 0; i < glTop.size(); i += 4) {
        int maxd = 0;
        for (int c = 0; c < 3; ++c) {
            const int d = std::abs(int(glTop[i + c]) - int(vkPixels[i + c]));
            sum += d;
            maxd = std::max(maxd, d);
            diff[i + c] = static_cast<uint8_t>(std::min(255, d * 8));
        }
        diff[i + 3] = 255;
        if (maxd > 16) ++differing;
    }
    const double meanAbs = sum / (3.0 * static_cast<double>(w) * h);
    const double fraction = static_cast<double>(differing) / (static_cast<double>(w) * h);
    WriteBmpTopDown(std::string(parityPrefix) + "_gl.bmp", glTop, w, h);
    WriteBmpTopDown(std::string(parityPrefix) + "_vk.bmp", vkPixels, w, h);
    WriteBmpTopDown(std::string(parityPrefix) + "_diff.bmp", diff, w, h);
    Log::Info("Vulkan/GL parity ({}x{}, {} draws, shadows {}, environment {}): mean abs diff {:.2f}/255, {:.2f}% of pixels differ by more than 16", w, h,
              m_commands.size(), lighting.shadows ? "on" : "off", environment && environment->enabled ? "on" : "off", meanAbs, fraction * 100.0);
}

bool Renderer::VulkanRasterAvailable() const { return m_vkRaster && m_vkRaster->Available(); }

void Renderer::PrepareVulkanFrame() {
    const glm::mat4 lightVP = ComputeLightViewProjection();
    m_vkRaster->SetShadows(lighting.shadows, &lightVP[0][0], m_shadowSize);
    m_vkRaster->SetTemporalAA(m_temporalAA);
    PostSettings post = m_post;
    if (const char* ibl = std::getenv("MAGE_VK_IBL")) post.ibl = *ibl == '1'; // before / after captures
    m_vkRaster->SetPost(post);
    m_vkRaster->SetDecals(m_decals.data(), static_cast<uint32_t>(m_decals.size()));
    m_vkRaster->SetLocalLights(m_localLights.data(), static_cast<uint32_t>(m_localLights.size()));
    static_assert(sizeof(LineVertex) == 24);
    m_vkRaster->SetDebugLines(m_lines.empty() ? nullptr : &m_lines[0].position.x, static_cast<uint32_t>(m_lines.size()));
    if (environment && environment->enabled) {
        EnsureVegetationMeshes();
        m_vkRaster->SetEnvironment(environment, &m_vegMeshes);
    } else {
        m_vkRaster->SetEnvironment(nullptr, nullptr);
    }
}

bool Renderer::CaptureVulkan(int width, int height, std::vector<uint8_t>& rgba, int warmupFrames) {
    if (!VulkanRasterAvailable()) return false;
    PrepareVulkanFrame();
    std::vector<uint8_t> scratch;
    for (int i = 0; i < warmupFrames; ++i) m_vkRaster->RenderToImage(m_commands, m_meshes, m_camera, lighting, width, height, scratch, frustumCulling);
    const bool ok = m_vkRaster->RenderToImage(m_commands, m_meshes, m_camera, lighting, width, height, rgba, frustumCulling);
    m_vkRaster->SetEnvironment(nullptr, nullptr); // the settings belong to the frame
    return ok;
}

bool Renderer::AttachVulkanDisplay(GLFWwindow* window, bool vsync) {
    if (!VulkanRasterAvailable() || !m_vkRaster->AttachWindow(window, vsync)) return false;
    if (ImGui::GetCurrentContext() && !m_vkRaster->InitImGui()) Log::Warn("ImGui Vulkan backend could not be initialised - the UI will not show");
    m_vulkanDisplay = true;
    Log::Info("Display path: Vulkan swapchain ({})", m_vkRaster->Stats().device);
    return true;
}

bool Renderer::PresentVulkan(std::vector<uint8_t>* capture) {
    if (!m_vulkanDisplay) return false;
    // Hardware path tracing: the traced frame replaces the shaded scene, raster particles / precipitation go on top.
    const size_t ownCommands = m_commands.size();
    bool traced = false;
    if (pathTracing && PathTracingAvailable()) {
        const bool env = environment && environment->enabled;
        if (env) SubmitEnvironmentPathTraced(); // trees, grass and water surfaces become traced instances
        m_pathTracer->SetEnvironment(env ? environment : nullptr);
        const uint32_t image = m_pathTracer->Render(m_commands, m_camera, lighting, m_width, m_height);
        const uint8_t* pixels = nullptr;
        uint32_t pw = 0, ph = 0;
        uint64_t sequence = 0;
        if (image && m_pathTracer->LatestFrame(pixels, pw, ph, sequence)) {
            m_vkRaster->SetPathTracedFrame(pixels, pw, ph, sequence);
            traced = true;
        } else {
            m_commands.resize(ownCommands);
        }
    }
    PrepareVulkanFrame();
    m_stats.submitted = static_cast<uint32_t>(m_commands.size());
    const bool ok = m_vkRaster->RenderToWindow(m_commands, m_meshes, m_camera, lighting, frustumCulling, m_vkRaster->ImGuiReady() && ImGui::GetDrawData() != nullptr, capture);
    const VulkanRasterStats& s = m_vkRaster->Stats();
    m_stats.drawn = s.drawn;
    m_stats.culled = s.culled;
    m_stats.shadowCasters = s.shadowCasters;
    if (traced) {
        m_stats.pathTraced = true;
        m_stats.drawn = m_pathTracer->Stats().instances;
        m_stats.culled = 0;
    }
    m_vkRaster->SetPathTracedFrame(nullptr, 0, 0, 0);
    m_vkRaster->SetEnvironment(nullptr, nullptr); // the settings belong to the frame
    return ok;
}

void Renderer::ShutdownVulkanDisplay() {
    if (m_vkRaster) m_vkRaster->ShutdownImGui();
}
bool Renderer::RebuildVulkanFonts() { return m_vkRaster && m_vkRaster->RebuildImGuiFonts(); }
bool Renderer::SetVulkanEditorViewport(int width, int height) {
    return m_vulkanDisplay && m_vkRaster && m_vkRaster->SetEditorViewport(static_cast<uint32_t>(std::max(width, 0)), static_cast<uint32_t>(std::max(height, 0)));
}
uint64_t Renderer::VulkanViewportTexture() const { return m_vulkanDisplay && m_vkRaster ? m_vkRaster->EditorViewportTexture() : 0; }
void Renderer::VulkanImGuiNewFrame() { if (m_vkRaster) m_vkRaster->ImGuiNewFrame(); }

bool Renderer::PathTracingAvailable() const { return m_pathTracer && m_pathTracer->Available(); }

bool Renderer::Init(const std::filesystem::path& shaderDirectory, bool enablePathTracer, bool vulkanDisplay) {
    Log::Info("OpenGL renderer: {} | {} | {}",
              reinterpret_cast<const char*>(glGetString(GL_VENDOR)),
              reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
              reinterpret_cast<const char*>(glGetString(GL_VERSION)));

#ifndef NDEBUG
    if (glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(
            [](GLenum, GLenum, GLuint, GLenum severity, GLsizei, const GLchar* message, const void*) {
                if (severity == GL_DEBUG_SEVERITY_HIGH) Log::Error("[GL] {}", message);
                else if (severity == GL_DEBUG_SEVERITY_MEDIUM) Log::Warn("[GL] {}", message);
            },
            nullptr);
    }
#endif

    if (!m_pbrShader.Create("PBR", kPbrVS, kPbrFS) || !m_shadowShader.Create("Shadow", kShadowVS, kShadowFS) ||
        !m_skyShader.Create("Sky", kSkyVS, kSkyFS) || !m_lineShader.Create("Lines", kLineVS, kLineFS) ||
        !m_blitShader.Create("Blit", kBlitVS, kBlitFS)) {
        return false;
    }

    m_textures.CreateDefaults();
    m_meshes.CreateDefaultPrimitives();

    glGenVertexArrays(1, &m_emptyVao);

    glGenVertexArrays(1, &m_lineVao);
    glBindVertexArray(m_lineVao);
    glGenBuffers(1, &m_lineVbo);
    glBindBuffer(GL_ARRAY_BUFFER, m_lineVbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), reinterpret_cast<const void*>(sizeof(glm::vec3)));
    glBindVertexArray(0);

    if (!CreateShadowMap(m_shadowSize)) return false;

    // One Vulkan device shared by the raster backend and the path tracer (ray queries are optional for the raster
    // backend; the path tracer needs them and falls back to its own device if the shared one lacks them).
    m_vkRaster = std::make_unique<VulkanRaster>();
#ifdef MAGE_HAS_VULKAN_RT
    if (!shaderDirectory.empty()) {
        m_vkContext = std::make_shared<vk::Context>();
        std::string vkError;
        if (VulkanRaster::CreateSharedContext(*m_vkContext, vkError, vulkanDisplay, true) && m_vkRaster->Init(shaderDirectory, m_vkContext.get(), &vkError)) {
            m_vkRaster->SetTextureLibrary(&m_textures);
            Log::Info("Vulkan raster backend ready (shadow and environment paths verified; display path chosen by --vulkan / --gl)");
        } else {
            Log::Info("Vulkan raster backend unavailable: {}", vkError);
            m_vkRaster.reset();
            if (m_vkContext->Valid()) m_vkContext->Shutdown();
            m_vkContext.reset();
        }
    }
#endif

    // Optional hardware path tracer (Vulkan ray queries).
    m_pathTracer = std::make_unique<PathTracer>();
    vk::Context* sharedVk = nullptr;
#ifdef MAGE_HAS_VULKAN_RT
    if (m_vkContext && m_vkContext->Valid() && m_vkContext->rayTracing) sharedVk = m_vkContext.get();
#endif
    if (vulkanDisplay) m_pathTracer->SetCpuOutput(true); // frames go to the Vulkan swapchain path, not to an OpenGL texture
    if (enablePathTracer && !shaderDirectory.empty() && m_pathTracer->Init(shaderDirectory, m_meshes, m_textures, sharedVk)) {
        Log::Info("Rendering mode: hardware path tracing (F3 toggles raster)");
    } else {
        Log::Warn("Path tracer unavailable ({}) - using the raster renderer",
                  m_pathTracer->Stats().error.empty() ? std::string("disabled") : m_pathTracer->Stats().error);
        pathTracing = false;
    }

    m_initialized = true;
    return true;
}

void Renderer::Shutdown() {
    if (!m_initialized) return;
    ShutdownEnvironmentGpu();
    if (m_pathTracer) m_pathTracer->Shutdown();
    m_pathTracer.reset();
    if (m_vkRaster) m_vkRaster->Shutdown();
    m_vkRaster.reset();
#ifdef MAGE_HAS_VULKAN_RT
    if (m_vkContext && m_vkContext->Valid()) m_vkContext->Shutdown();
#endif
    m_vkContext.reset();
    m_meshes.Destroy();
    for (auto& [id, b] : m_skinnedBuffers) {
        glDeleteBuffers(1, &b.vbo);
        glDeleteVertexArrays(1, &b.vao);
    }
    m_skinnedBuffers.clear();
    m_textures.Destroy();
    DestroyRenderTarget(m_viewport);
    if (m_shadowTex) glDeleteTextures(1, &m_shadowTex);
    if (m_shadowFbo) glDeleteFramebuffers(1, &m_shadowFbo);
    if (m_lineVbo) glDeleteBuffers(1, &m_lineVbo);
    if (m_lineVao) glDeleteVertexArrays(1, &m_lineVao);
    if (m_emptyVao) glDeleteVertexArrays(1, &m_emptyVao);
    m_shadowTex = m_shadowFbo = m_lineVbo = m_lineVao = m_emptyVao = 0;
    m_pbrShader.Destroy();
    m_shadowShader.Destroy();
    m_skyShader.Destroy();
    m_lineShader.Destroy();
    m_blitShader.Destroy();
    m_initialized = false;
}

bool Renderer::CreateShadowMap(int size) {
    glGenTextures(1, &m_shadowTex);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_DEPTH_COMPONENT32F), size, size, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    const float border[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);

    glGenFramebuffers(1, &m_shadowFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_shadowTex, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!complete) Log::Error("Shadow map framebuffer incomplete");
    return complete;
}

RenderTarget& Renderer::GetViewportTarget(int width, int height) {
    width = std::max(width, 1);
    height = std::max(height, 1);
    if (m_viewport.fbo && m_viewport.width == width && m_viewport.height == height) return m_viewport;

    DestroyRenderTarget(m_viewport);
    m_viewport.width = width;
    m_viewport.height = height;

    glGenTextures(1, &m_viewport.color);
    glBindTexture(GL_TEXTURE_2D, m_viewport.color);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_RGBA8), width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenRenderbuffers(1, &m_viewport.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, m_viewport.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);

    glGenFramebuffers(1, &m_viewport.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_viewport.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_viewport.color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_viewport.depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Log::Error("Viewport framebuffer incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return m_viewport;
}

void Renderer::DestroyRenderTarget(RenderTarget& rt) {
    if (rt.fbo) glDeleteFramebuffers(1, &rt.fbo);
    if (rt.color) glDeleteTextures(1, &rt.color);
    if (rt.depth) glDeleteRenderbuffers(1, &rt.depth);
    rt = RenderTarget{};
}

// ============================================================================ Frame
void Renderer::SubmitLight(const LocalLight& light) { m_localLights.push_back(light); }

void Renderer::BeginFrame(const Camera& camera, int width, int height) {
    m_camera = camera;
    m_width = std::max(width, 1);
    m_height = std::max(height, 1);
    m_view = camera.View();
    m_proj = camera.Projection(static_cast<float>(m_width) / static_cast<float>(m_height));
    m_viewProj = m_proj * m_view;
    m_frustum.Extract(m_viewProj);
    m_commands.clear();
    m_lines.clear();
    m_localLights.clear();
    m_decals.clear();
    const RenderStats previous = m_stats;
    m_stats = RenderStats{};
    if (m_vulkanDisplay) { // the UI is built before the Vulkan frame is recorded: it shows the last frame's numbers
        m_stats.submitted = previous.submitted;
        m_stats.drawn = previous.drawn;
        m_stats.culled = previous.culled;
        m_stats.shadowCasters = previous.shadowCasters;
        m_stats.pathTraced = previous.pathTraced;
    }
    ++m_frameIndex;
    for (auto it = m_skinnedBuffers.begin(); it != m_skinnedBuffers.end();) {
        if (m_frameIndex - it->second.lastUsed > 600) {
            glDeleteBuffers(1, &it->second.vbo);
            glDeleteVertexArrays(1, &it->second.vao);
            it = m_skinnedBuffers.erase(it);
        } else ++it;
    }
}

void Renderer::Submit(const DrawCommand& command) {
    const Mesh* mesh = m_meshes.Get(command.mesh);
    if (!mesh) return;
    if (command.skinned && (!command.skinned->id || !command.skinned->vertices || command.skinned->vertices->empty())) return;
    m_commands.push_back(command);
}

void Renderer::DrawLine(const glm::vec3& a, const glm::vec3& b, const glm::vec3& color) {
    m_lines.push_back({a, color});
    m_lines.push_back({b, color});
}

void Renderer::DrawWireBox(const AABB& box, const glm::vec3& color) {
    const glm::vec3& a = box.min;
    const glm::vec3& b = box.max;
    const glm::vec3 c[8] = {{a.x, a.y, a.z}, {b.x, a.y, a.z}, {b.x, b.y, a.z}, {a.x, b.y, a.z},
                            {a.x, a.y, b.z}, {b.x, a.y, b.z}, {b.x, b.y, b.z}, {a.x, b.y, b.z}};
    const int e[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& edge : e) DrawLine(c[edge[0]], c[edge[1]], color);
}

glm::mat4 Renderer::ComputeLightViewProjection() const {
    const float radius = lighting.shadowDistance;
    // Centre the shadow box in front of the camera so the visible foreground gets the texels.
    glm::vec3 forward = m_camera.Forward();
    forward.y = 0.0f;
    if (glm::dot(forward, forward) < 1e-4f) forward = glm::vec3(0, 0, 1);
    forward = glm::normalize(forward);
    const glm::vec3 center = m_camera.target + forward * (radius * 0.35f);

    const glm::vec3 L = glm::normalize(lighting.sunDirection);
    const glm::vec3 up = std::abs(L.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
    const glm::mat4 view = glm::lookAt(center + L * 250.0f, center, up);
    glm::mat4 proj = glm::ortho(-radius, radius, -radius, radius, 1.0f, 600.0f);

    // Snap to shadow-map texels to stop shimmering while the camera moves.
    const glm::mat4 vp = proj * view;
    glm::vec4 origin = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    origin *= static_cast<float>(m_shadowSize) * 0.5f;
    const glm::vec4 rounded = glm::round(origin);
    const glm::vec4 offset = (rounded - origin) * (2.0f / static_cast<float>(m_shadowSize));
    proj[3][0] += offset.x;
    proj[3][1] += offset.y;
    return proj * view;
}

void Renderer::DrawMesh(const DrawCommand& cmd) {
    const Mesh& mesh = *m_meshes.Get(cmd.mesh);
    if (!cmd.skinned) {
        glBindVertexArray(mesh.vao);
    } else {
        SkinnedBuffer& b = m_skinnedBuffers[cmd.skinned->id];
        if (!b.vao) {
            glGenVertexArrays(1, &b.vao);
            glBindVertexArray(b.vao);
            glGenBuffers(1, &b.vbo);
            glBindBuffer(GL_ARRAY_BUFFER, b.vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ibo);
            SetVertexLayout();
        }
        glBindVertexArray(b.vao);
        if (b.version != cmd.skinned->version) {
            const auto& v = *cmd.skinned->vertices;
            glBindBuffer(GL_ARRAY_BUFFER, b.vbo);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(v.size() * sizeof(Vertex)), v.data(), GL_STREAM_DRAW);
            b.version = cmd.skinned->version;
        }
        b.lastUsed = m_frameIndex;
    }
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.indexCount), GL_UNSIGNED_INT, nullptr);
}

void Renderer::DrawLines() {
    m_stats.lineVertices = static_cast<uint32_t>(m_lines.size());
    if (m_lines.empty()) return;
    glBindVertexArray(m_lineVao);
    glBindBuffer(GL_ARRAY_BUFFER, m_lineVbo);
    const size_t bytes = m_lines.size() * sizeof(LineVertex);
    if (bytes > m_lineVboCapacity) {
        m_lineVboCapacity = bytes * 2;
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m_lineVboCapacity), nullptr, GL_STREAM_DRAW);
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), m_lines.data());
    m_lineShader.Bind();
    m_lineShader.SetMat4("uViewProj", m_viewProj);
    glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_lines.size()));
}

void Renderer::EndFrameGl(uint32_t targetFramebuffer) {
    m_stats.submitted = static_cast<uint32_t>(m_commands.size());

    // ---- Frustum culling ------------------------------------------------------------
    m_visible.clear();
    for (uint32_t i = 0; i < m_commands.size(); ++i) {
        const DrawCommand& cmd = m_commands[i];
        const Mesh* mesh = m_meshes.Get(cmd.mesh);
        if (frustumCulling) {
            const AABB world = cmd.Bounds(*mesh).Transformed(cmd.model);
            if (!m_frustum.IntersectsAABB(world.min, world.max)) {
                ++m_stats.culled;
                continue;
            }
        }
        m_visible.push_back(i);
    }
    m_stats.drawn = static_cast<uint32_t>(m_visible.size());

    // ---- Hardware path tracing -------------------------------------------------------
    if (pathTracing && PathTracingAvailable()) {
        const bool env = environment && environment->enabled;
        const size_t ownCommands = m_commands.size();
        if (env) SubmitEnvironmentPathTraced(); // trees and water surfaces become traced instances
        m_pathTracer->SetEnvironment(env ? environment : nullptr);
        const uint32_t image = m_pathTracer->Render(m_commands, m_camera, lighting, m_width, m_height);
        if (!image) m_commands.resize(ownCommands);
        if (image) {
            m_stats.pathTraced = true;
            m_stats.drawn = m_pathTracer->Stats().instances;
            m_stats.culled = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, targetFramebuffer);
            glViewport(0, 0, m_width, m_height);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_BLEND);
            m_blitShader.Bind();
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, image);
            m_blitShader.SetInt("uImage", 0);
            glBindVertexArray(m_emptyVao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if (env) OverlayPathTracedEnvironment(targetFramebuffer); // precipitation, particles, grass
            glBindFramebuffer(GL_FRAMEBUFFER, targetFramebuffer);
            glDisable(GL_DEPTH_TEST);
            DrawLines(); // physics debug overlay (no depth information when path traced)
            glBindVertexArray(0);
            glEnable(GL_CULL_FACE);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return;
        }
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);

    // ---- Environment render path (HDR, weather, water, vegetation, particles, fog) -------
    if (environment && environment->enabled) {
        RenderRasterEnvironment(targetFramebuffer);
        return;
    }

    // ---- Shadow pass -----------------------------------------------------------------
    const glm::mat4 lightVP = ComputeLightViewProjection();
    RenderShadowPass(lightVP);

    // ---- Main pass -------------------------------------------------------------------
    glBindFramebuffer(GL_FRAMEBUFFER, targetFramebuffer);
    glViewport(0, 0, m_width, m_height);
    glClearColor(clearColor.r, clearColor.g, clearColor.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_MULTISAMPLE);
    DrawOpaque(lightVP, false);

    // ---- Sky (drawn last at far depth, only where nothing was rendered) ----------------
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    m_skyShader.Bind();
    SetLightingUniforms(m_skyShader);
    m_skyShader.SetMat4("uInvViewProj", glm::inverse(m_viewProj));
    glBindVertexArray(m_emptyVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);

    // ---- Debug lines -------------------------------------------------------------------
    DrawLines();

    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::SetLightingUniforms(Shader& s) {
    s.SetVec3("uSkyZenith", lighting.skyZenith);
    s.SetVec3("uSkyHorizon", lighting.skyHorizon);
    s.SetVec3("uGroundColor", lighting.groundColor);
    s.SetVec3("uSunDir", glm::normalize(lighting.sunDirection));
    s.SetVec3("uSunColor", lighting.sunColor);
    s.SetFloat("uExposure", lighting.exposure);
    s.SetFloat("uSunIntensity", lighting.sunIntensity);
    s.SetVec3("uCameraPos", m_camera.position);
}

void Renderer::RenderShadowPass(const glm::mat4& lightVP) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);
    if (lighting.shadows) {
        Frustum lightFrustum;
        lightFrustum.Extract(lightVP);
        glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
        glViewport(0, 0, m_shadowSize, m_shadowSize);
        glClear(GL_DEPTH_BUFFER_BIT);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.5f, 3.0f);
        m_shadowShader.Bind();
        m_shadowShader.SetMat4("uLightViewProj", lightVP);
        m_shadowShader.SetInt("uBaseColorMap", 1);
        glActiveTexture(GL_TEXTURE0 + 1);
        for (const DrawCommand& cmd : m_commands) {
            if (!cmd.castShadows) continue;
            const Mesh* mesh = m_meshes.Get(cmd.mesh);
            const AABB world = cmd.Bounds(*mesh).Transformed(cmd.model);
            if (!lightFrustum.IntersectsAABB(world.min, world.max)) continue;
            m_shadowShader.SetMat4("uModel", cmd.model);
            m_shadowShader.SetFloat("uAlpha", cmd.material.alpha);
            m_shadowShader.SetFloat("uAlphaCutoff", cmd.material.alphaCutoff);
            const Texture* alphaMap = m_textures.Get(cmd.material.baseColorTexture);
            if (cmd.material.alphaCutoff > 0.0f && alphaMap) glBindTexture(GL_TEXTURE_2D, alphaMap->gl);
            if (cmd.material.doubleSided) glDisable(GL_CULL_FACE);
            else glEnable(GL_CULL_FACE);
            DrawMesh(cmd);
            ++m_stats.shadowCasters;
        }
        if (environment && environment->enabled) DrawVegetationShadows(lightVP);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glEnable(GL_CULL_FACE);
    }
}

void Renderer::DrawOpaque(const glm::mat4& lightVP, bool env) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);
    m_pbrShader.Bind();
    SetLightingUniforms(m_pbrShader);
    m_pbrShader.SetInt("uEnv", env ? 1 : 0);
    if (env) BindWeatherUniforms(m_pbrShader, 5);
    m_pbrShader.SetMat4("uViewProj", m_viewProj);
    m_pbrShader.SetMat4("uLightViewProj", lightVP);
    m_pbrShader.SetFloat("uAmbient", lighting.ambientIntensity);
    m_pbrShader.SetFloat("uFogDensity", lighting.fogDensity);
    m_pbrShader.SetInt("uShadowsEnabled", lighting.shadows ? 1 : 0);
    m_pbrShader.SetFloat("uShadowTexel", 1.0f / static_cast<float>(m_shadowSize));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex);
    m_pbrShader.SetInt("uShadowMap", 0);
    m_pbrShader.SetInt("uBaseColorMap", 1);
    m_pbrShader.SetInt("uMetalRoughMap", 2);
    m_pbrShader.SetInt("uNormalMap", 3);
    m_pbrShader.SetInt("uEmissiveMap", 4);
    auto bindMap = [&](GLenum unit, TextureHandle handle) {
        const Texture* t = m_textures.Get(handle);
        if (!t) t = m_textures.Get(0);
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, t->gl);
    };

    for (uint32_t index : m_visible) {
        const DrawCommand& cmd = m_commands[index];
        m_pbrShader.SetMat4("uModel", cmd.model);
        m_pbrShader.SetMat3("uNormalMatrix", glm::inverseTranspose(glm::mat3(cmd.model)));
        m_pbrShader.SetVec3("uAlbedo", cmd.material.albedo);
        m_pbrShader.SetFloat("uMetallic", cmd.material.metallic);
        m_pbrShader.SetFloat("uRoughness", cmd.material.roughness);
        m_pbrShader.SetFloat("uChecker", cmd.material.checkerScale);
        m_pbrShader.SetVec3("uEmissive", cmd.material.emissive);
        m_pbrShader.SetFloat("uAlpha", cmd.material.alpha);
        m_pbrShader.SetFloat("uAlphaCutoff", cmd.material.alphaCutoff);
        m_pbrShader.SetInt("uHasNormalMap", cmd.material.normalTexture ? 1 : 0);
        m_pbrShader.SetFloat("uNormalScale", cmd.material.normalScale);
        bindMap(1, cmd.material.baseColorTexture);
        bindMap(2, cmd.material.metallicRoughnessTexture);
        bindMap(3, cmd.material.normalTexture);
        bindMap(4, cmd.material.emissiveTexture);
        if (cmd.material.doubleSided) glDisable(GL_CULL_FACE);
        else glEnable(GL_CULL_FACE);
        DrawMesh(cmd);
    }
    glEnable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
}

} // namespace mage
