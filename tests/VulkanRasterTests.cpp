// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Vulkan raster renderer tests: render graph (CPU only), then off-screen rendering on the GPU with pixel checks,
// GPU frustum culling against the CPU frustum, async uploads, pipeline cache persistence, shared device, swapchain.
// GPU tests print SKIPPED (and pass) when no suitable Vulkan device is present.
#include "core/Camera.h"
#include "raytracing/PathTracer.h"
#include "renderer/EnvironmentGeometry.h"
#include "renderer/Renderer.h"
#include "renderer/Texture.h"
#include "renderer/vk/RenderGraph.h"
#include "renderer/vk/VulkanRaster.h"

#include <chrono>
#include <thread>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <numeric>

using namespace mage;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

// ------------------------------------------------------------------------------------------------ render graph
void TestRenderGraph() {
    using namespace rg;
    RenderGraph g;
    const auto a = g.AddResource("a", Kind::Image);
    const auto b = g.AddResource("b", Kind::Image);
    const auto dead = g.AddResource("dead", Kind::Image);
    const auto out = g.AddResource("out", Kind::Image, true, State::Undefined, State::Present);
    g.AddPass("writeA", {}, {{a, State::ColorAttachment}}, nullptr);
    g.AddPass("deadPass", {}, {{dead, State::ColorAttachment}}, nullptr);
    g.AddPass("readA_writeB", {{a, State::ShaderReadFragment}}, {{b, State::ColorAttachment}}, nullptr);
    g.AddPass("readB_readA_writeOut", {{b, State::ShaderReadFragment}, {a, State::ShaderReadFragment}}, {{out, State::ColorAttachment}}, nullptr);
    CHECK(g.Compile() == 3);
    CHECK(g.Passes()[1].culled);
    CHECK(!g.Passes()[0].culled);
    // writeA: a Undefined -> Color. readA_writeB: a Color -> Sampled, b Undefined -> Color.
    CHECK(g.Passes()[0].before.size() == 1);
    CHECK(g.Passes()[2].before.size() == 2);
    // last pass: b Color -> Sampled, out Undefined -> Color; 'a' stays Sampled (read after read, no barrier).
    CHECK(g.Passes()[3].before.size() == 2);
    for (const Transition& t : g.Passes()[3].before) CHECK(t.resource != a);
    CHECK(g.FinalTransitions().size() == 1 && g.FinalTransitions()[0].to == State::Present && g.FinalTransitions()[0].from == State::ColorAttachment);

    // Execution order + barrier callbacks.
    std::vector<std::string> log;
    RenderGraph h;
    const auto buf = h.AddResource("buf", Kind::Buffer, true, State::Undefined, State::HostRead);
    h.AddPass("fill", {}, {{buf, State::StorageWriteCompute}}, [&](void*) { log.push_back("fill"); });
    h.AddPass("again", {}, {{buf, State::StorageWriteCompute}}, [&](void*) { log.push_back("again"); }); // write -> write hazard
    h.AddPass("readTwice", {{buf, State::ShaderReadVertex}}, {}, nullptr);                                // not needed: writes nothing
    int barrierCalls = 0;
    h.Execute(nullptr, [&](const std::vector<Transition>&, void*) { ++barrierCalls; log.push_back("barrier"); });
    CHECK(log.size() == 5); // barrier fill barrier again barrier(final)
    CHECK(log[0] == "barrier" && log[1] == "fill" && log[2] == "barrier" && log[3] == "again" && log[4] == "barrier");
    CHECK(barrierCalls == 3);
    CHECK(h.Passes()[2].culled);

    // Read -> read in the same state never needs a barrier.
    RenderGraph r;
    const auto img = r.AddResource("img", Kind::Image, true, State::ShaderReadFragment);
    const auto o2 = r.AddResource("o2", Kind::Image, true, State::Undefined, State::Present);
    r.AddPass("p1", {{img, State::ShaderReadFragment}}, {{o2, State::ColorAttachment}}, nullptr);
    r.AddPass("p2", {{img, State::ShaderReadFragment}}, {{o2, State::ColorAttachment}}, nullptr);
    r.Compile();
    CHECK(r.Passes()[1].before.size() == 1); // only the o2 write-after-write hazard
    CHECK(r.Passes()[1].before[0].resource == o2);
}

// ------------------------------------------------------------------------------------------------ GPU
struct Rgba { int r, g, b; };
Rgba Pixel(const std::vector<uint8_t>& img, int w, int x, int y) {
    const size_t i = (static_cast<size_t>(y) * w + x) * 4;
    return {img[i], img[i + 1], img[i + 2]};
}

DrawCommand MakeCommand(MeshHandle mesh, const glm::vec3& pos, const glm::vec3& scale, const glm::vec3& albedo, float metallic = 0.0f, float roughness = 0.6f) {
    DrawCommand c;
    c.mesh = mesh;
    c.model = glm::scale(glm::translate(glm::mat4(1.0f), pos), scale);
    c.material.albedo = albedo;
    c.material.metallic = metallic;
    c.material.roughness = roughness;
    return c;
}

void TestGpu(const std::filesystem::path& shaders) {
    std::filesystem::remove(shaders / "vk_raster_pipeline_cache.bin");
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) {
        std::printf("SKIPPED GPU tests: %s\n", error.c_str());
        return;
    }
    CHECK(raster.Available());
    CHECK(!raster.Stats().device.empty());
    CHECK(raster.Stats().pipelines >= 5);
    CHECK(raster.Stats().pipelineCacheLoadedBytes == 0);

    MeshLibrary meshes; // no OpenGL context: CPU geometry only
    meshes.CreateDefaultPrimitives();
    const MeshHandle cube = meshes.Find("cube"), plane = meshes.Find("plane"), sphere = meshes.Find("sphere");
    CHECK(cube != InvalidMesh && plane != InvalidMesh && sphere != InvalidMesh);

    Camera cam;
    cam.position = {0.0f, 3.0f, -9.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings light;

    std::vector<DrawCommand> scene;
    DrawCommand ground = MakeCommand(plane, {0, 0, 0}, {80, 1, 80}, {0.5f, 0.5f, 0.5f});
    ground.material.checkerScale = 2.0f;
    scene.push_back(ground);
    scene.push_back(MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.9f, 0.05f, 0.05f}));        // red cube at the centre
    scene.push_back(MakeCommand(sphere, {3.5f, 1, 0}, {2, 2, 2}, {0.95f, 0.8f, 0.2f}, 1.0f, 0.3f));

    constexpr int W = 320, H = 180;
    std::vector<uint8_t> img;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    CHECK(img.size() == static_cast<size_t>(W) * H * 4);
    const Rgba sky = Pixel(img, W, W / 2, 4);
    CHECK(sky.b > sky.r);                                   // procedural sky: blue above the horizon
    const Rgba red = Pixel(img, W, W / 2, static_cast<int>(H * 0.55f));
    std::printf("  sky %d,%d,%d  cube %d,%d,%d\n", sky.r, sky.g, sky.b, red.r, red.g, red.b);
    CHECK(red.r > red.g * 2 && red.r > red.b * 2);          // the red cube is where the camera looks
    const Rgba floor = Pixel(img, W, 20, H - 6);
    CHECK(floor.r > 10 && std::abs(floor.r - floor.b) < 40); // grey checkered floor, lit by the sun
    CHECK(raster.Stats().drawn == 3 && raster.Stats().drawCalls == 3 && raster.Stats().livePasses == 6);
    CHECK(raster.Stats().gpuMs > 0.0);

    // Deterministic: the same frame renders identical pixels.
    std::vector<uint8_t> again;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, again));
    CHECK(again == img);

    // Async uploads: everything uploaded in the first frame has finished by the third.
    CHECK(raster.Stats().uploadedBytes > 0);
    CHECK(raster.Stats().residentMeshes == 3);
    CHECK(raster.Stats().pendingUploads == 0);

    // GPU frustum culling agrees with the CPU frustum on a large instanced field (half of it behind the camera).
    std::vector<DrawCommand> field;
    for (int x = -50; x < 50; ++x)
        for (int z = -50; z < 50; ++z) field.push_back(MakeCommand(cube, {x * 2.5f + 0.31f, 0.5f, z * 2.5f + 0.17f}, {1, 1, 1}, {0.3f, 0.6f, 0.3f}));
    CHECK(raster.RenderToImage(field, meshes, cam, light, W, H, img));
    Frustum frustum;
    frustum.Extract(cam.Projection(static_cast<float>(W) / H) * cam.View());
    uint32_t cpuVisible = 0;
    for (const DrawCommand& c : field) {
        const AABB b = meshes.Get(c.mesh)->bounds.Transformed(c.model);
        if (frustum.IntersectsAABB(b.min, b.max)) ++cpuVisible;
    }
    std::printf("  field: %zu instances, CPU visible %u, GPU visible %u, 1 draw call (%u)\n", field.size(), cpuVisible, raster.Stats().drawn, raster.Stats().drawCalls);
    CHECK(raster.Stats().submitted == field.size());
    CHECK(raster.Stats().drawn == cpuVisible);
    CHECK(raster.Stats().culled == field.size() - cpuVisible);
    CHECK(cpuVisible > 100 && cpuVisible < field.size() / 2);
    CHECK(raster.Stats().drawCalls == 1);                    // 10 000 instances = one indirect draw
    CHECK(raster.RenderToImage(field, meshes, cam, light, W, H, again, false));
    CHECK(raster.Stats().drawn == field.size());             // culling off keeps everything
    CHECK(again.size() == img.size());

    // Empty frame: sky only.
    CHECK(raster.RenderToImage({}, meshes, cam, light, W, H, img));
    CHECK(raster.Stats().drawn == 0 && raster.Stats().drawCalls == 0);
    CHECK(Pixel(img, W, W / 2, 4).b > Pixel(img, W, W / 2, 4).r);

    // Resize.
    CHECK(raster.RenderToImage(scene, meshes, cam, light, 640, 360, img));
    CHECK(img.size() == 640u * 360u * 4);
    CHECK(Pixel(img, 640, 320, static_cast<int>(360 * 0.55f)).r > 100);

    // Fog pulls distant geometry towards the sky colour.
    LightingSettings foggy = light;
    foggy.fogDensity = 0.5f;
    CHECK(raster.RenderToImage(scene, meshes, cam, foggy, W, H, img));
    const Rgba fogRed = Pixel(img, W, W / 2, static_cast<int>(H * 0.55f));
    CHECK(fogRed.r < red.r || fogRed.g > red.g);

    // Skinned commands are counted as skipped (not ported yet).
    SkinnedGeometry skin;
    skin.id = 1;
    std::vector<Vertex> verts;
    skin.vertices = &verts;
    std::vector<DrawCommand> withSkin = scene;
    withSkin[1].skinned = &skin;
    CHECK(raster.RenderToImage(withSkin, meshes, cam, light, W, H, img));
    CHECK(raster.Stats().skipped == 1);

    // ---- textures (bindless array, uploaded on first use) ----
    {
        TextureLibrary textures;
        textures.CreateDefaults();
        raster.SetTextureLibrary(&textures);
        std::vector<uint8_t> px(64 * 64 * 4);
        std::vector<uint8_t> cut(64 * 64 * 4);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const size_t i = (static_cast<size_t>(y) * 64 + x) * 4;
                const bool left = x < 32;
                px[i] = 0; px[i + 1] = left ? 255 : 0; px[i + 2] = left ? 0 : 255; px[i + 3] = 255;
                cut[i] = cut[i + 1] = cut[i + 2] = 255; cut[i + 3] = left ? 0 : 255;
            }
        const TextureHandle split = textures.Add("split", 64, 64, px, false), cutout = textures.Add("cutout", 64, 64, cut, false);
        CHECK(split != 0 && cutout != 0);
        Camera top;
        top.position = {0, 8, 0.001f};
        top.target = {0, 0, 0};
        LightingSettings flat = light;
        flat.fogDensity = 0.0f;
        std::vector<DrawCommand> quad = {MakeCommand(plane, {0, 0, 0}, {8, 1, 8}, {1, 1, 1})};
        quad[0].material.baseColorTexture = split;
        CHECK(raster.RenderToImage(quad, meshes, top, flat, W, H, img));
        CHECK(raster.Stats().residentTextures == 1);
        const Rgba l = Pixel(img, W, W / 2 - 25, H / 2), r = Pixel(img, W, W / 2 + 25, H / 2);
        std::printf("  textured plane: left %d,%d,%d  right %d,%d,%d\n", l.r, l.g, l.b, r.r, r.g, r.b);
        CHECK(l.g > l.b * 3 && r.b > r.g * 3);                      // base colour texture is sampled (not swapped / mirrored)
        quad[0].material.baseColorTexture = cutout;
        quad[0].material.alphaCutoff = 0.5f;
        CHECK(raster.RenderToImage(quad, meshes, top, flat, W, H, img));
        const Rgba cl = Pixel(img, W, W / 2 - 25, H / 2), cr = Pixel(img, W, W / 2 + 25, H / 2);
        std::printf("  cutout: left %d,%d,%d  right %d,%d,%d\n", cl.r, cl.g, cl.b, cr.r, cr.g, cr.b);
        CHECK(cr.r > cl.r + 40);                                    // alpha cutout: the left half is discarded (background shows through)
        CHECK(raster.Stats().residentTextures == 2);
        raster.SetTextureLibrary(nullptr);
    }

    // ---- debug lines: depth tested against the scene, drawn after tonemapping with their raw colour ----
    {
        std::vector<DrawCommand> one = {MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.5f, 0.5f, 0.5f})};
        const float lines[12] = {-4, 1, 0, 0, 1, 0,  4, 1, 0, 0, 1, 0}; // green line through the cube centre
        raster.SetDebugLines(lines, 2);
        CHECK(raster.RenderToImage(one, meshes, cam, light, 640, 360, img));
        CHECK(raster.Stats().lineVertices == 2);
        const glm::mat4 vp = cam.Projection(640.0f / 360.0f) * cam.View();
        auto project = [&](const glm::vec3& p) {
            const glm::vec4 c = vp * glm::vec4(p, 1.0f);
            return glm::ivec2(static_cast<int>((c.x / c.w * 0.5f + 0.5f) * 640), static_cast<int>((1.0f - (c.y / c.w * 0.5f + 0.5f)) * 360));
        };
        const glm::ivec2 outside = project({2.6f, 1, 0}), inside = project({0.0f, 1, 0});
        auto greenest = [&](const glm::ivec2& c) { // the line is one pixel wide: take the greenest pixel nearby
            Rgba best = Pixel(img, 640, c.x, c.y);
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) {
                    const Rgba p = Pixel(img, 640, c.x + dx, c.y + dy);
                    if (p.g - p.r > best.g - best.r) best = p;
                }
            return best;
        };
        const Rgba o = greenest(outside), i = greenest(inside);
        std::printf("  lines: outside cube %d,%d,%d  behind cube face %d,%d,%d\n", o.r, o.g, o.b, i.r, i.g, i.b);
        CHECK(o.g > 200 && o.r < 60 && o.b < 60); // raw colour, not tonemapped
        CHECK(!(i.g > 200 && i.r < 60));          // hidden by the cube's front face
        raster.SetDebugLines(nullptr, 0);
        CHECK(raster.RenderToImage(one, meshes, cam, light, 640, 360, img));
        CHECK(raster.Stats().lineVertices == 0);
    }

    // ---- sun shadow map: a cube casts a shadow on the floor; shadows off renders the same frame brighter there ----
    {
        std::vector<DrawCommand> shadowScene = {MakeCommand(plane, {0, 0, 0}, {40, 1, 40}, {0.8f, 0.8f, 0.8f}), MakeCommand(cube, {0, 1.5f, 0}, {3, 3, 3}, {0.8f, 0.8f, 0.8f})};
        const glm::vec3 L = glm::normalize(light.sunDirection);
        const glm::mat4 lightVP = glm::ortho(-30.0f, 30.0f, -30.0f, 30.0f, 1.0f, 600.0f) * glm::lookAt(L * 250.0f, glm::vec3(0), glm::vec3(0, 1, 0));
        Camera above;
        above.position = {0, 30, -18};
        above.target = {0, 0, 0};
        std::vector<uint8_t> on, off;
        raster.SetShadows(true, &lightVP[0][0], 2048);
        CHECK(raster.RenderToImage(shadowScene, meshes, above, light, W, H, on));
        CHECK(raster.Stats().shadowCasters == 2);
        raster.SetShadows(false, &lightVP[0][0], 2048);
        CHECK(raster.RenderToImage(shadowScene, meshes, above, light, W, H, off));
        CHECK(raster.Stats().shadowCasters == 0);
        int darker = 0, brighter = 0;
        for (size_t i = 0; i < on.size(); i += 4) {
            const int d = int(off[i]) - int(on[i]);
            if (d > 25) ++darker;
            if (d < -4) ++brighter;
        }
        std::printf("  shadow: %d pixels darker with shadows on, %d brighter\n", darker, brighter);
        CHECK(darker > 100 && brighter == 0);
    }

    // ---- skinned (per-frame streamed) geometry equals the same vertices drawn as a static mesh ----
    {
        const MeshData* cubeData = meshes.GetData(cube);
        std::vector<Vertex> moved = cubeData->vertices;
        for (Vertex& v : moved) v.position.x += 3.0f;
        SkinnedGeometry skin;
        skin.id = 7;
        skin.version = 1;
        skin.vertices = &moved;
        skin.bounds = meshes.Get(cube)->bounds;
        skin.bounds.min.x += 3.0f;
        skin.bounds.max.x += 3.0f;
        std::vector<DrawCommand> a = {MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.2f, 0.7f, 0.9f})}, b = a;
        a[0].skinned = &skin;
        // scale applies to the model matrix, so the streamed vertices (+3 in local x) land at x = 6 in world space
        b[0].model = glm::scale(glm::translate(glm::mat4(1.0f), {6, 1, 0}), glm::vec3(2.0f));
        std::vector<uint8_t> imgA, imgB;
        cam.target = {3, 1, 0};
        CHECK(raster.RenderToImage(a, meshes, cam, light, W, H, imgA));
        CHECK(raster.Stats().drawn == 1 && raster.Stats().skipped == 0);
        CHECK(raster.RenderToImage(b, meshes, cam, light, W, H, imgB));
        CHECK(imgA == imgB);
        cam.target = {0.0f, 1.0f, 0.0f};
    }

    // Descriptor sets are recycled every frame (no pool growth after the first frames).
    const uint32_t pools = raster.Stats().descriptorPools;
    for (int i = 0; i < 20; ++i) raster.RenderToImage(scene, meshes, cam, light, 640, 360, img);
    CHECK(raster.Stats().descriptorPools == pools);

    raster.Shutdown();
    CHECK(!raster.Available());

    // Pipeline cache persisted between runs.
    VulkanRaster second;
    CHECK(second.Init(shaders, nullptr, &error));
    CHECK(second.Stats().pipelineCacheLoadedBytes > 0);
    std::printf("  pipeline cache: %llu bytes loaded on the second start\n", static_cast<unsigned long long>(second.Stats().pipelineCacheLoadedBytes));
    second.Shutdown();
}

// ------------------------------------------------------------------------------------------------ environment
namespace {
int DiffPixels(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int threshold = 24) {
    int n = 0;
    for (size_t i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
        n += (std::abs(int(a[i]) - int(b[i])) + std::abs(int(a[i + 1]) - int(b[i + 1])) + std::abs(int(a[i + 2]) - int(b[i + 2]))) > threshold ? 1 : 0;
    return n;
}
struct Mean { double r = 0, g = 0, b = 0; };
Mean BlockMean(const std::vector<uint8_t>& img, int w, int x0, int y0, int x1, int y1) {
    Mean m;
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const Rgba p = Pixel(img, w, x, y);
            m.r += p.r; m.g += p.g; m.b += p.b;
            ++n;
        }
    m.r /= n; m.g /= n; m.b /= n;
    return m;
}
// MAGE_TEST_DUMP=<dir>: writes the environment test images as BMP files (visual inspection / evidence).
void Dump(const char* name, const std::vector<uint8_t>& rgba, int w, int h) {
    const char* dir = std::getenv("MAGE_TEST_DUMP");
    if (!dir) return;
    const std::filesystem::path path = std::filesystem::path(dir) / (std::string(name) + ".bmp");
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return;
    const uint32_t row = (static_cast<uint32_t>(w) * 3 + 3) & ~3u, size = 54 + row * static_cast<uint32_t>(h);
    uint8_t head[54] = {'B', 'M'};
    std::memcpy(head + 2, &size, 4);
    const uint32_t off = 54, dib = 40, planes = 1, bpp = 24;
    std::memcpy(head + 10, &off, 4); std::memcpy(head + 14, &dib, 4);
    const int32_t ww = w, hh = -h;
    std::memcpy(head + 18, &ww, 4); std::memcpy(head + 22, &hh, 4);
    std::memcpy(head + 26, &planes, 2); std::memcpy(head + 28, &bpp, 2);
    std::fwrite(head, 1, 54, f);
    std::vector<uint8_t> line(row, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) { const size_t i = (static_cast<size_t>(y) * w + x) * 4; line[x * 3] = rgba[i + 2]; line[x * 3 + 1] = rgba[i + 1]; line[x * 3 + 2] = rgba[i]; }
        std::fwrite(line.data(), 1, row, f);
    }
    std::fclose(f);
}
double Luma(const Mean& m) { return 0.2126 * m.r + 0.7152 * m.g + 0.0722 * m.b; }
uint16_t Half(float f) { // float -> IEEE half (normal numbers only; enough for the test values)
    uint32_t u;
    std::memcpy(&u, &f, 4);
    const uint32_t sign = (u >> 16) & 0x8000u;
    if ((u & 0x7FFFFFFFu) == 0) return static_cast<uint16_t>(sign);
    const int exp = static_cast<int>((u >> 23) & 0xFF) - 127 + 15;
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | ((u >> 13) & 0x3FFu));
}
} // namespace

void TestEnvironment(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) {
        std::printf("SKIPPED environment tests: %s\n", error.c_str());
        return;
    }
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    const envgeo::VegetationMeshes veg = envgeo::CreateVegetationMeshes(meshes);
    CHECK(veg.Valid());
    const MeshHandle cube = meshes.Find("cube"), plane = meshes.Find("plane");
    Camera cam;
    cam.position = {0.0f, 3.0f, -9.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings light;
    light.sunDirection = glm::normalize(glm::vec3(0.4f, 0.8f, -0.3f));
    std::vector<DrawCommand> scene;
    DrawCommand ground = MakeCommand(plane, {0, 0, 0}, {80, 1, 80}, {0.5f, 0.5f, 0.5f});
    ground.material.checkerScale = 2.0f;
    scene.push_back(ground);
    scene.push_back(MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.9f, 0.05f, 0.05f}));
    constexpr int W = 320, H = 180;
    std::vector<uint8_t> base, img;

    EnvRenderSettings env;
    env.enabled = true;
    env.sunDirection = light.sunDirection;
    env.realDt = 1.0f / 60.0f;
    raster.SetEnvironment(&env, &veg);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, base));
    Dump("env_base", base, W, H);
    CHECK(raster.Stats().environment);
    const Rgba sky = Pixel(base, W, W / 2, 4);
    CHECK(sky.b > sky.r && sky.r + sky.g + sky.b > 90);                       // procedural atmosphere, tonemapped by the composite
    const Rgba red = Pixel(base, W, W / 2, static_cast<int>(H * 0.55f));
    CHECK(red.r > red.g * 2 && red.r > red.b * 2);                            // geometry is still drawn through the HDR path

    // Same scene without the environment is a different (non-composite) image.
    raster.SetEnvironment(nullptr, nullptr);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    CHECK(!raster.Stats().environment);
    raster.SetEnvironment(&env, &veg);

    // Vegetation: instanced grass and bushes with wind.
    std::vector<VegetationInstance> plants;
    uint32_t seed = 5;
    for (int i = 0; i < 6000; ++i) {
        VegetationInstance v{};
        v.position = {(envgeo::Rand01(seed) - 0.5f) * 24.0f, 0.0f, -8.0f + envgeo::Rand01(seed) * 16.0f};
        v.scale = 1.5f + envgeo::Rand01(seed);
        v.rotation = envgeo::Rand01(seed) * 6.28f;
        v.layer = 0;
        plants.push_back(v);
    }
    VegetationLayer grassLayer;
    grassLayer.color = {0.1f, 0.7f, 0.1f};
    env.vegetationLayers = {grassLayer};
    env.vegetation = &plants;
    env.vegetationVersion = 1;
    env.wind = {6.0f, 0.0f, 0.0f};
    env.realTime = 3.0f;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    Dump("env_grass", img, W, H);
    CHECK(raster.Stats().grassInstances == 6000 && raster.Stats().vegetationDraws >= 1);
    CHECK(DiffPixels(base, img) > 300);                                        // grass covers part of the ground
    const Mean grassBlock = BlockMean(img, W, 20, 130, 100, 170), groundBlock = BlockMean(base, W, 20, 130, 100, 170);
    CHECK(grassBlock.g > grassBlock.r * 1.5 && grassBlock.g > grassBlock.b * 1.5 && std::abs(groundBlock.g - groundBlock.r) < 25); // green over a grey ground
    std::vector<uint8_t> windy;
    env.realTime = 4.1f;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, windy));
    CHECK(DiffPixels(img, windy, 12) > 50);                                    // the wind moves the blades

    // Trees: trunk + canopy, with their shadows.
    std::vector<VegetationInstance> trees = {{{-5.0f, 0.0f, 3.0f}, 1.2f, 0.0f, 0.0f, 1}};
    VegetationLayer treeLayer;
    treeLayer.kind = VegetationKind::Tree;
    treeLayer.color = {0.05f, 0.4f, 0.05f};
    env.vegetationLayers = {grassLayer, treeLayer};
    env.vegetation = &trees;
    env.vegetationVersion = 2;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    CHECK(raster.Stats().treeInstances == 1 && raster.Stats().vegetationDraws == 2); // trunk + canopy
    CHECK(DiffPixels(base, img) > 200);
    env.vegetation = nullptr;

    // Weather: a wet surface field darkens porous materials.
    std::vector<uint16_t> field(8 * 8 * 4);
    for (size_t i = 0; i < 64; ++i) { field[i * 4] = Half(1.0f); field[i * 4 + 1] = 0; field[i * 4 + 2] = 0; field[i * 4 + 3] = Half(-100.0f); }
    env.field = field.data();
    env.fieldSize = 8;
    env.fieldOrigin = {-20.0f, -20.0f};
    env.fieldCell = 5.0f;
    env.fieldVersion = 1;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    const double dry = Luma(BlockMean(base, W, 20, 140, 100, 175)), wet = Luma(BlockMean(img, W, 20, 140, 100, 175));
    CHECK(wet < dry * 0.85);
    env.field = nullptr;
    env.fieldSize = 0;

    // Fog: ray-marched, pulls distant pixels towards the fog colour.
    env.fogDensity = 0.05f;
    env.fogColor = {0.8f, 0.8f, 0.85f};
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    const Mean farFog = BlockMean(img, W, 20, 70, 300, 85), farClear = BlockMean(base, W, 20, 70, 300, 85);
    CHECK(DiffPixels(base, img) > 2000);
    CHECK(Luma(farFog) > Luma(farClear) + 8);
    env.fogDensity = 0.0f;

    // Water: Gerstner surface over the ground, refraction + reflections; and the underwater tint.
    EnvWaterBody pond;
    pond.min = {-8.0f, -4.0f};
    pond.max = {8.0f, 8.0f};
    pond.level = 0.35f;
    pond.waves = {{glm::normalize(glm::vec2(1, 0.3f)), 0.05f, 4.0f, 0.4f, 1.0f}};
    env.water = {pond};
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    Dump("env_water", img, W, H);
    CHECK(raster.Stats().waterBodies == 1);
    CHECK(DiffPixels(base, img) > 1500);
    const Mean pondBlock = BlockMean(img, W, 40, 95, 130, 120), dryBlock = BlockMean(base, W, 40, 95, 130, 120);
    CHECK((pondBlock.b - pondBlock.r) > (dryBlock.b - dryBlock.r) + 5);       // water: cooler than the grey ground
    std::vector<uint8_t> water = img;
    env.underwater = true;
    env.underwaterBody = 0;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    const Mean under = BlockMean(img, W, 0, 0, W, H), above = BlockMean(water, W, 0, 0, W, H);
    CHECK(under.r / std::max(under.b, 1.0) < above.r / std::max(above.b, 1.0) * 0.9); // red is absorbed first
    env.underwater = false;
    env.water.clear();

    // Rain: GPU particle simulation (streaks around the camera) and snow.
    env.rain = 1.0f;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    CHECK(raster.Stats().precipitation > 10000 && raster.Stats().particles >= 4096);
    CHECK(DiffPixels(base, img, 8) > 300);                                     // streaks over the scene
    std::vector<uint8_t> rain2;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, rain2));
    CHECK(DiffPixels(img, rain2, 8) > 300);                                    // they move between frames
    env.rain = 0.0f;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img));
    CHECK(raster.Stats().precipitation == 0);

    // Emitter particles (smoke): an emitter near the camera adds particles.
    ParticleEmitterDesc smoke;
    smoke.position = {0.0f, 0.5f, -3.0f};
    smoke.rate = 400.0f;
    smoke.size = 0.8f;
    smoke.color = {0.9f, 0.9f, 0.9f, 0.8f};
    env.emitters = {smoke};
    for (int i = 0; i < 30; ++i) CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, img) || i != 29);
    CHECK(raster.Stats().emitterSpawns > 0);
    CHECK(DiffPixels(base, img, 8) > 300);
    env.emitters.clear();
    raster.SetEnvironment(nullptr, nullptr);
}

void TestSwapchain(const std::filesystem::path& shaders) {
    const auto r = VulkanRaster::RunSwapchainSelfTest(shaders, 30);
    if (r.skipped) { std::printf("SKIPPED swapchain test: %s\n", r.reason.c_str()); return; }
    CHECK(r.presented == 30);
    CHECK(r.drawn == 1);
    CHECK(r.presentedAfterResize >= 8); // the swapchain is recreated after the resize
    std::printf("  swapchain: %d frames presented, %d after resize (extent %u)\n", r.presented, r.presentedAfterResize, r.swapExtentW);
}

void TestImGuiDisplay(const std::filesystem::path& shaders) {
    const auto r = VulkanRaster::RunImGuiSelfTest(shaders);
    if (r.skipped) { std::printf("SKIPPED ImGui display test: %s\n", r.reason.c_str()); return; }
    CHECK(r.imguiReady);
    CHECK(r.presented == 3);
    CHECK(r.width > 0 && r.scene.size() == r.withUi.size() && !r.scene.empty());
    // The 260x120 UI window covers about 14% of the 640x360 frame.
    CHECK(r.uiPixelFraction > 0.05 && r.uiPixelFraction < 0.30);
    if (!r.withUi.empty()) Dump("display_imgui", r.withUi, static_cast<int>(r.width), static_cast<int>(r.height));
    std::printf("  ImGui display: %ux%u, UI covers %.1f%% of the presented frame\n", r.width, r.height, r.uiPixelFraction * 100.0);
}

// ------------------------------------------------------------------------------------------------ local lights
static int Luma(const Rgba& c) { return (c.r * 30 + c.g * 59 + c.b * 11) / 100; }

// Pixel of a world point (top row first) for a camera, via the same projection the renderer uses.
static void Project(const Camera& cam, int w, int h, const glm::vec3& p, int& px, int& py) {
    const glm::vec4 c = cam.Projection(static_cast<float>(w) / h) * cam.View() * glm::vec4(p, 1.0f);
    px = static_cast<int>((c.x / c.w * 0.5f + 0.5f) * w);
    py = static_cast<int>((1.0f - (c.y / c.w * 0.5f + 0.5f)) * h);
}

void TestLocalLights(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) { std::printf("SKIPPED local light tests: %s\n", error.c_str()); return; }
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    const MeshHandle plane = meshes.Find("plane");
    Camera cam;
    cam.position = {0.0f, 12.0f, -14.0f};
    cam.target = {0.0f, 0.0f, 4.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings night;
    night.sunIntensity = 0.0f;
    night.ambientIntensity = 0.01f;
    night.fogDensity = 0.0f;
    night.shadows = false;
    std::vector<DrawCommand> scene = {MakeCommand(plane, {0, 0, 0}, {120, 1, 120}, {0.6f, 0.6f, 0.6f})};
    constexpr int W = 480, H = 270;
    std::vector<uint8_t> img;
    const auto probe = [&](const glm::vec3& p) { int x, y; Project(cam, W, H, p, x, y); return Luma(Pixel(img, W, x, y)); };

    raster.SetLocalLights(nullptr, 0);
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, img));
    const int dark = probe({0, 0, 0});
    CHECK(raster.Stats().localLights == 0);
    CHECK(dark < 20);

    LocalLight point;
    point.position[0] = 0; point.position[1] = 2; point.position[2] = 0;
    point.radius = 10.0f; point.intensity = 60.0f; point.color[2] = 0.7f;
    raster.SetLocalLights(&point, 1);
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, img));
    CHECK(raster.Stats().localLights == 1);
    const int under = probe({0, 0, 0}), near4 = probe({4, 0, 0}), outside = probe({14, 0, 0}), behind = probe({0, 0, 30});
    std::printf("  point light: dark %d, under %d, 4 m away %d, outside radius %d\n", dark, under, near4, outside);
    CHECK(under > dark + 60);                 // the light shows
    CHECK(near4 > dark + 8 && near4 < under); // falls off with distance
    CHECK(std::abs(outside - dark) <= 2);     // nothing beyond its radius
    CHECK(std::abs(behind - dark) <= 2);
    Dump("lights_point", img, W, H);

    LocalLight spot;
    spot.position[0] = 0; spot.position[1] = 3; spot.position[2] = 0;
    spot.spot = true; spot.radius = 10.0f; spot.intensity = 90.0f;
    spot.innerAngle = 0.15f; spot.outerAngle = 0.3f;
    raster.SetLocalLights(&spot, 1);
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, img));
    const int spotUnder = probe({0, 0, 0}), spotSide = probe({3.5f, 0, 0});
    std::printf("  spot light: under %d, outside the cone %d\n", spotUnder, spotSide);
    CHECK(spotUnder > dark + 50);
    CHECK(std::abs(spotSide - dark) <= 2);    // 49 degrees off axis: outside the 17 degree cone
    Dump("lights_spot", img, W, H);

    // Spot shadow: a 2 m cube under the spot throws a shadow; the same light without a shadow map lights that ground.
    {
        const MeshHandle cube = meshes.Find("cube");
        std::vector<DrawCommand> withCube = scene;
        withCube.push_back(MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.6f, 0.6f, 0.6f}));
        const glm::mat4 sunVP = glm::ortho(-20.0f, 20.0f, -20.0f, 20.0f, -50.0f, 50.0f) * glm::lookAt(glm::vec3(0, 20, 0), glm::vec3(0), glm::vec3(0, 0, 1));
        raster.SetShadows(true, &sunVP[0][0], 1024);
        LocalLight shadowed;
        shadowed.position[0] = 0; shadowed.position[1] = 6; shadowed.position[2] = 0;
        shadowed.spot = true; shadowed.radius = 14.0f; shadowed.intensity = 400.0f;
        shadowed.innerAngle = 0.5f; shadowed.outerAngle = 0.8f;
        shadowed.castShadow = true;
        raster.SetLocalLights(&shadowed, 1);
        CHECK(raster.RenderToImage(withCube, meshes, cam, night, W, H, img));
        CHECK(raster.Stats().shadowedLights == 1);
        const int inShadow = probe({1.4f, 0, 0}), lit = probe({3.2f, 0, 0});
        Dump("lights_spot_shadow", img, W, H);
        shadowed.castShadow = false;
        raster.SetLocalLights(&shadowed, 1);
        CHECK(raster.RenderToImage(withCube, meshes, cam, night, W, H, img));
        CHECK(raster.Stats().shadowedLights == 0);
        const int unshadowed = probe({1.4f, 0, 0});
        std::printf("  spot shadow: in shadow %d, without the shadow map %d, outside the shadow %d\n", inShadow, unshadowed, lit);
        CHECK(unshadowed > dark + 40);
        CHECK(inShadow < unshadowed / 3);
        CHECK(lit > unshadowed / 2);
        raster.SetShadows(false, &sunVP[0][0], 1024);
    }

    // 150 lights over a grid reaching far past the camera's near slices: each lights the ground below it.
    std::vector<LocalLight> many;
    for (int x = -5; x <= 4; ++x)
        for (int z = 0; z < 15; ++z) {
            LocalLight l;
            l.position[0] = x * 4.0f + 2.0f; l.position[1] = 1.2f; l.position[2] = z * 4.0f - 6.0f;
            l.radius = 2.4f; l.intensity = 12.0f;
            many.push_back(l);
        }
    raster.SetLocalLights(many.data(), static_cast<uint32_t>(many.size()));
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, img));
    CHECK(raster.Stats().localLights == many.size());
    int lit = 0, tested = 0;
    for (const LocalLight& l : many) {
        int x, y; Project(cam, W, H, {l.position[0], 0, l.position[2]}, x, y);
        if (x < 4 || y < 4 || x >= W - 4 || y >= H - 4) continue;
        ++tested;
        if (Luma(Pixel(img, W, x, y)) > dark + 20) ++lit;
    }
    std::printf("  %zu lights: %d of %d visible ones light their patch\n", many.size(), lit, tested);
    CHECK(tested > 40 && lit == tested);
    Dump("lights_many", img, W, H);
    raster.SetLocalLights(nullptr, 0);
}

// ------------------------------------------------------------------------------------------------ temporal AA
void TestTemporalAA(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) { std::printf("SKIPPED TAA tests: %s\n", error.c_str()); return; }
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    const MeshHandle plane = meshes.Find("plane"), cube = meshes.Find("cube");
    Camera cam;
    cam.position = {1.3f, 3.0f, -9.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings light;
    light.shadows = false;
    std::vector<DrawCommand> scene = {MakeCommand(plane, {0, 0, 0}, {80, 1, 80}, {0.5f, 0.5f, 0.5f}),
                                      MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.9f, 0.05f, 0.05f})};
    constexpr int W = 320, H = 180;
    std::vector<uint8_t> off, on;
    raster.SetTemporalAA(false);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, off));
    CHECK(!raster.Stats().taa);
    // Pixels whose colour lies between the cube's and the floor's: silhouette anti-aliasing shows up as more of them.
    const auto blended = [&](const std::vector<uint8_t>& img) {
        const Rgba a = Pixel(img, W, W / 2, static_cast<int>(H * 0.5f)), b = Pixel(img, W, 8, H - 8);
        int n = 0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const Rgba p = Pixel(img, W, x, y);
                const float t = static_cast<float>(p.g - a.g) / static_cast<float>(std::max(b.g - a.g, 1));
                if (t > 0.2f && t < 0.8f && std::abs(p.r - (a.r + (b.r - a.r) * t)) < 25.0f) ++n;
            }
        return n;
    };
    raster.SetTemporalAA(true);
    for (int i = 0; i < 12; ++i) CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, on));
    CHECK(raster.Stats().taa);
    const int edgesOff = blended(off), edgesOn = blended(on);
    std::printf("  TAA: %d silhouette-blend pixels without, %d with (12 frames)\n", edgesOff, edgesOn);
    CHECK(edgesOn > edgesOff * 5 / 4);
    Dump("taa_off", off, W, H);
    Dump("taa_on", on, W, H);
    // Converged and steady: another frame changes almost nothing.
    std::vector<uint8_t> next;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, next));
    double drift = 0.0;
    for (size_t i = 0; i < on.size(); ++i) drift += std::abs(static_cast<int>(on[i]) - static_cast<int>(next[i]));
    drift /= static_cast<double>(on.size());
    CHECK(drift < 1.5);
    // Camera motion: history is reprojected, so a moved camera matches the non-TAA frame instead of smearing.
    cam.position = {2.1f, 3.0f, -9.0f};
    std::vector<uint8_t> moved, reference;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, moved));
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, moved));
    raster.SetTemporalAA(false);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, reference));
    double diff = 0.0;
    for (size_t i = 0; i < moved.size(); ++i) diff += std::abs(static_cast<int>(moved[i]) - static_cast<int>(reference[i]));
    diff /= static_cast<double>(moved.size());
    std::printf("  TAA: steady drift %.2f, mean abs difference to the non-TAA frame after 0.8 m camera motion %.2f\n", drift, diff);
    CHECK(diff < 4.0);
    Dump("taa_moved", moved, W, H);
}

// ------------------------------------------------------------------------------------------------ post processing
void TestPost(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) { std::printf("SKIPPED post tests: %s\n", error.c_str()); return; }
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    const MeshHandle plane = meshes.Find("plane"), sphere = meshes.Find("sphere");
    Camera cam;
    cam.position = {0.0f, 5.0f, -6.0f};
    cam.target = {0.0f, 0.5f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings night;
    night.sunIntensity = 0.0f;
    night.ambientIntensity = 0.02f;
    night.fogDensity = 0.0f;
    night.shadows = false;
    night.skyZenith = glm::vec3(0.03f, 0.04f, 0.08f);
    night.skyHorizon = glm::vec3(0.04f, 0.05f, 0.09f);
    night.groundColor = glm::vec3(0.05f);
    night.ambientIntensity = 0.5f;
    DrawCommand lamp = MakeCommand(sphere, {0, 1.5f, 0}, {1.2f, 1.2f, 1.2f}, {0.1f, 0.1f, 0.1f});
    lamp.material.emissive = glm::vec3(60.0f);
    std::vector<DrawCommand> scene = {MakeCommand(plane, {0, 0, 0}, {80, 1, 80}, {0.5f, 0.5f, 0.5f}), lamp};
    constexpr int W = 480, H = 270;
    std::vector<uint8_t> off, bloom;
    PostSettings post;
    raster.SetPost(post);
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, off));
    CHECK(raster.Stats().bloomLevels == 0);
    post.bloom = true;
    post.bloomIntensity = 0.15f;
    raster.SetPost(post);
    CHECK(raster.RenderToImage(scene, meshes, cam, night, W, H, bloom));
    CHECK(raster.Stats().bloomLevels == 5);
    // The lamp spreads light into its surroundings: pixels just outside its disc get brighter, the far corner does not.
    int x, y;
    {
        const glm::vec4 c = cam.Projection(static_cast<float>(W) / H) * cam.View() * glm::vec4(0.9f, 1.5f, 0.0f, 1.0f);
        x = static_cast<int>((c.x / c.w * 0.5f + 0.5f) * W);
        y = static_cast<int>((1.0f - (c.y / c.w * 0.5f + 0.5f)) * H);
    }
    const int nearOff = Luma(Pixel(off, W, x, y)), nearOn = Luma(Pixel(bloom, W, x, y));
    const int farOff = Luma(Pixel(off, W, 10, H - 10)), farOn = Luma(Pixel(bloom, W, 10, H - 10));
    std::printf("  bloom: next to the lamp %d -> %d, far corner %d -> %d\n", nearOff, nearOn, farOff, farOn);
    CHECK(nearOn > nearOff + 15);
    CHECK(farOn - farOff < nearOn - nearOff - 100);
    Dump("post_bloom", bloom, W, H);
    // Auto exposure: a dark night scene is brightened as the eye adapts, a bright one is not.
    DrawCommand dim = scene[1];
    dim.material.emissive = glm::vec3(0.0f);
    std::vector<DrawCommand> dark = {scene[0], dim};
    post.bloom = false;
    post.autoExposure = true;
    post.adaptation = 0.5f;
    raster.SetPost(post);
    std::vector<uint8_t> adapted, plain;
    for (int i = 0; i < 12; ++i) CHECK(raster.RenderToImage(dark, meshes, cam, night, W, H, adapted));
    std::printf("  exposure state: %.3f, average luminance %.5f\n", raster.Stats().exposure, raster.Stats().averageLuminance);
    post.autoExposure = false;
    raster.SetPost(post);
    CHECK(raster.RenderToImage(dark, meshes, cam, night, W, H, plain));
    const int ground = Luma(Pixel(adapted, W, W / 2, H - 20)), groundPlain = Luma(Pixel(plain, W, W / 2, H - 20));
    std::printf("  auto exposure: dark ground %d -> %d\n", groundPlain, ground);
    CHECK(ground > groundPlain + 25);
    // Ambient occlusion: the ground right next to a sphere is darker than open ground, the open ground is unchanged.
    post.autoExposure = false;
    post.adaptation = 0.05f;
    LightingSettings day = night;
    day.ambientIntensity = 0.5f;
    day.skyZenith = glm::vec3(0.12f, 0.15f, 0.2f);
    day.skyHorizon = glm::vec3(0.18f, 0.2f, 0.22f);
    day.groundColor = glm::vec3(0.5f);
    std::vector<DrawCommand> ball = {scene[0], MakeCommand(sphere, {0, 1.0f, 0}, {2, 2, 2}, {0.5f, 0.5f, 0.5f})};
    Camera top = cam;
    top.position = {0.0f, 9.0f, -4.0f};
    top.target = {0.0f, 0.0f, 0.0f};
    auto project = [&](const glm::vec3& w, int& px, int& py) {
        const glm::vec4 c = top.Projection(static_cast<float>(W) / H) * top.View() * glm::vec4(w, 1.0f);
        px = static_cast<int>((c.x / c.w * 0.5f + 0.5f) * W);
        py = static_cast<int>((1.0f - (c.y / c.w * 0.5f + 0.5f)) * H);
    };
    std::vector<uint8_t> aoOff, aoOn;
    post.ssao = false;
    raster.SetPost(post);
    CHECK(raster.RenderToImage(ball, meshes, top, day, W, H, aoOff));
    post.ssao = true;
    post.aoRadius = 0.8f;
    raster.SetPost(post);
    CHECK(raster.RenderToImage(ball, meshes, top, day, W, H, aoOn));
    // The darkening is strongest in the crease where the sphere meets the ground: look for the largest drop around the ball.
    int cx, cy, fx, fy;
    project({0.0f, 0.0f, 0.0f}, cx, cy);
    project({7.0f, 0.0f, 3.0f}, fx, fy);
    int maxDrop = 0;
    for (int dy = -45; dy <= 45; ++dy)
        for (int dx = -45; dx <= 45; ++dx)
            maxDrop = std::max(maxDrop, Luma(Pixel(aoOff, W, cx + dx, cy + dy)) - Luma(Pixel(aoOn, W, cx + dx, cy + dy)));
    const int openOff = Luma(Pixel(aoOff, W, fx, fy)), openOn = Luma(Pixel(aoOn, W, fx, fy));
    std::printf("  ssao: largest darkening around the sphere %d, open ground %d -> %d\n", maxDrop, openOff, openOn);
    CHECK(maxDrop >= 8);
    CHECK(std::abs(openOn - openOff) <= 2);
    Dump("post_ssao", aoOn, W, H);
    Dump("post_ssao_off", aoOff, W, H);
}

// What drops the path tracer's history and what does not: only the first frame, an explicit request and a camera cut.
// Moving, appearing or re-materialled objects are named and counted but keep the history (rejected per pixel).
void TestPathTracerHistory(const std::filesystem::path& shaders) {
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    TextureLibrary textures;
    textures.CreateDefaults(); // the tracer needs the white texture of slot 0
    PathTracer tracer;
    if (!tracer.Init(shaders, meshes, textures)) {
        std::printf("SKIPPED path tracer tests: no ray query device\n");
        return;
    }
    tracer.SetCpuOutput(true);
    Camera cam;
    cam.position = {0.0f, 3.0f, -9.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    LightingSettings light;
    std::vector<DrawCommand> scene;
    scene.push_back(MakeCommand(meshes.Find("plane"), {0, 0, 0}, {40, 1, 40}, {0.5f, 0.5f, 0.5f}));
    scene.push_back(MakeCommand(meshes.Find("cube"), {0, 1, 0}, {2, 2, 2}, {0.9f, 0.1f, 0.1f}));
    auto trace = [&](int frames) {
        const uint8_t* rgba = nullptr;
        uint32_t w = 0, h = 0;
        uint64_t sequence = 0, start = 0;
        if (tracer.LatestFrame(rgba, w, h, sequence)) start = sequence;
        for (int i = 0; i < 4000; ++i) {
            tracer.Render(scene, cam, light, 160, 90);
            if (tracer.LatestFrame(rgba, w, h, sequence) && sequence >= start + static_cast<uint64_t>(frames)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    CHECK(trace(10));
    PathTracerStats st = tracer.Stats();
    CHECK(st.hardResets == 1);
    CHECK(st.staticFrames > 4);
    const uint64_t movedBefore = st.stillBreaks[PathTracerStats::kChangeObjectMoved];
    scene[1].model = glm::translate(glm::mat4(1.0f), glm::vec3(0.3f, 0.0f, 0.0f)) * scene[1].model;
    CHECK(trace(4));
    st = tracer.Stats();
    CHECK(st.stillBreaks[PathTracerStats::kChangeObjectMoved] > movedBefore);
    CHECK(st.hardResets == 1);
    scene.push_back(MakeCommand(meshes.Find("sphere"), {3, 1, 0}, {2, 2, 2}, {0.2f, 0.7f, 0.2f}));
    CHECK(trace(4));
    CHECK(tracer.Stats().stillBreaks[PathTracerStats::kChangeInstanceCount] >= 1);
    scene[1].material.emissive = glm::vec3(2.0f);
    CHECK(trace(4));
    CHECK(tracer.Stats().stillBreaks[PathTracerStats::kChangeMaterial] >= 1);
    cam.position.x += 0.2f;
    CHECK(trace(4));
    CHECK(tracer.Stats().stillBreaks[PathTracerStats::kChangeCamera] >= 1);
    CHECK(tracer.Stats().hardResets == 1);
    cam.position.x += 25.0f; // a cut
    CHECK(trace(4));
    CHECK(tracer.Stats().hardResets == 2);
    tracer.ResetAccumulation();
    CHECK(trace(4));
    CHECK(tracer.Stats().hardResets == 3);

    // Meshes added after startup are appended: first into the spare room of the geometry buffers, then past it (new buffers).
    cam.position = {0.0f, 1.0f, -6.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    const MeshData ball = *meshes.GetData(meshes.Find("sphere"));
    int added = 0;
    for (const int upTo : {1, 120}) {
        MeshHandle last = 0;
        for (; added < upTo; ++added) last = meshes.Add("streamed" + std::to_string(added), ball);
        scene.clear();
        scene.push_back(MakeCommand(last, {0, 1, 0}, {3, 3, 3}, {0.1f, 0.1f, 0.1f}));
        scene[0].material.emissive = {0.0f, 4.0f, 0.0f};
        tracer.ResetAccumulation();
        CHECK(trace(6));
        const uint8_t* rgba = nullptr;
        uint32_t w = 0, h = 0;
        uint64_t sequence = 0;
        CHECK(tracer.LatestFrame(rgba, w, h, sequence));
        const uint8_t* centre = rgba + (static_cast<size_t>(h / 2) * w + w / 2) * 4;
        std::printf("  streamed mesh %d: centre %d,%d,%d\n", added, centre[0], centre[1], centre[2]);
        CHECK(centre[1] > centre[0] + 15 && centre[1] > centre[2] + 40); // tonemapped glow: still green, never sky or ground
    }

    // A deforming mesh keeps being traced while its pose changes every frame (last frame's pose rides along for per pixel motion).
    {
        const MeshHandle cube = meshes.Find("cube");
        std::vector<Vertex> pose = meshes.GetData(cube)->vertices;
        SkinnedGeometry skin;
        skin.id = 11;
        skin.vertices = &pose;
        skin.bounds = meshes.Get(cube)->bounds;
        scene.clear();
        scene.push_back(MakeCommand(cube, {0, 1, 0}, {2, 2, 2}, {0.9f, 0.1f, 0.1f}));
        scene[0].skinned = &skin;
        scene[0].material.emissive = {3.0f, 0.0f, 0.0f};
        cam.position = {0.0f, 1.0f, -6.0f};
        cam.target = {0.0f, 1.0f, 0.0f};
        for (int i = 0; i < 12; ++i) {
            for (Vertex& v : pose) v.position.y += (v.position.x > 0.0f ? 1.0f : -1.0f) * 0.01f; // the limbs swing
            skin.version = static_cast<uint64_t>(i + 1);
            CHECK(trace(1));
        }
        const uint8_t* rgba = nullptr;
        uint32_t w = 0, h = 0;
        uint64_t sequence = 0;
        CHECK(tracer.LatestFrame(rgba, w, h, sequence));
        const uint8_t* centre = rgba + (static_cast<size_t>(h / 2) * w + w / 2) * 4;
        CHECK(centre[0] > centre[1] + 40 && centre[0] > centre[2] + 40);
        CHECK(tracer.Stats().error.empty());
    }

    PathTracerSettings preset;
    preset.ApplyPreset(PathTracerPreset::Performance);
    CHECK(preset.renderScale < 1.0f && preset.lightSamples == 1);
    preset.ApplyPreset(PathTracerPreset::Ultra);
    CHECK(preset.renderScale == 1.0f && preset.lightSamples > 1 && preset.samplesPerPixel > 1);
    tracer.Shutdown();
}

// The sun cascades follow the camera: they shadow the ground even when the large sun map covers somewhere else entirely.
void TestSunCascades(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) return;
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    Camera cam;
    cam.position = {0.0f, 9.0f, -7.0f};
    cam.target = {0.0f, 0.0f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings light;
    light.sunDirection = glm::normalize(glm::vec3(0.6f, 0.8f, 0.0f));
    std::vector<DrawCommand> scene;
    scene.push_back(MakeCommand(meshes.Find("plane"), {0, 0, 0}, {80, 1, 80}, {0.6f, 0.6f, 0.6f}));
    scene.push_back(MakeCommand(meshes.Find("cube"), {0, 3.0f, 0}, {2, 0.4f, 2}, {0.8f, 0.8f, 0.8f})); // a slab in the air
    constexpr int W = 320, H = 180;
    const glm::mat4 elsewhere = glm::ortho(-5.0f, 5.0f, -5.0f, 5.0f, 0.1f, 50.0f) *
                                glm::lookAt(glm::vec3(500.0f, 30.0f, 500.0f), glm::vec3(500.0f, 0.0f, 500.0f), glm::vec3(0, 0, 1));
    // the slab's shadow on the ground, 2.25 m towards -x of it
    const glm::vec4 clip = cam.Projection(static_cast<float>(W) / H) * cam.View() * glm::vec4(-2.25f, 0.0f, 0.0f, 1.0f);
    const int x = static_cast<int>((clip.x / clip.w * 0.5f + 0.5f) * W), y = static_cast<int>((0.5f - clip.y / clip.w * 0.5f) * H);
    std::vector<uint8_t> lit, shadowed;
    raster.SetShadows(false, &elsewhere[0][0], 1024);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, lit));
    CHECK(raster.Stats().sunCascades == 0);
    raster.SetShadows(true, &elsewhere[0][0], 1024);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, shadowed));
    CHECK(raster.Stats().sunCascades == 2);
    const Rgba a = Pixel(lit, W, x, y), b = Pixel(shadowed, W, x, y);
    std::printf("  sun cascade: ground %d without shadows, %d in the slab's shadow\n", a.r, b.r);
    CHECK(b.r + 30 < a.r);
    CHECK(std::abs(Pixel(lit, W, W - 20, H - 10).r - Pixel(shadowed, W, W - 20, H - 10).r) < 8); // no acne on open ground
}

// Decals paint only what lies inside their box; image based lighting takes its colour from the sky and ground around.
void TestDecalsAndIbl(const std::filesystem::path& shaders) {
    VulkanRaster raster;
    std::string error;
    if (!raster.Init(shaders, nullptr, &error)) return;
    MeshLibrary meshes;
    meshes.CreateDefaultPrimitives();
    Camera cam;
    cam.position = {0.0f, 6.0f, -6.0f};
    cam.target = {0.0f, 0.0f, 0.0f};
    cam.fovDegrees = 60.0f;
    LightingSettings light;
    std::vector<DrawCommand> scene;
    scene.push_back(MakeCommand(meshes.Find("plane"), {0, 0, 0}, {80, 1, 80}, {0.6f, 0.6f, 0.6f}));
    constexpr int W = 320, H = 180;
    std::vector<uint8_t> plain, painted;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, plain));
    Decal decal;
    decal.transform[0] = 2.0f;  // 2 x 1 x 2 m box at the origin
    decal.transform[10] = 2.0f;
    decal.color[0] = 0.9f; decal.color[1] = 0.05f; decal.color[2] = 0.05f;
    raster.SetDecals(&decal, 1);
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, painted));
    CHECK(raster.Stats().decals == 1);
    const Rgba in = Pixel(painted, W, W / 2, H / 2), out = Pixel(painted, W, 20, H / 2), before = Pixel(plain, W, 20, H / 2);
    std::printf("  decal: inside %d,%d,%d outside %d,%d,%d\n", in.r, in.g, in.b, out.r, out.g, out.b);
    CHECK(in.r > in.g * 2);
    CHECK(std::abs(out.r - before.r) < 3 && std::abs(out.g - before.g) < 3);
    raster.SetDecals(nullptr, 0);

    // A mirror-like metal ball under a red sky over green ground: its upper part reflects red, its lower part green.
    light.sunIntensity = 0.0f;
    light.skyZenith = {1.0f, 0.0f, 0.0f};
    light.skyHorizon = {0.8f, 0.0f, 0.0f};
    light.groundColor = {0.0f, 0.8f, 0.0f};
    light.ambientIntensity = 1.0f;
    cam.position = {0.0f, 1.0f, -4.0f};
    cam.target = {0.0f, 1.0f, 0.0f};
    scene.clear();
    scene.push_back(MakeCommand(meshes.Find("sphere"), {0, 1, 0}, {2, 2, 2}, {0.95f, 0.95f, 0.95f}, 1.0f, 0.05f));
    PostSettings post;
    post.ibl = true;
    raster.SetPost(post);
    std::vector<uint8_t> lit;
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, lit));
    CHECK(raster.RenderToImage(scene, meshes, cam, light, W, H, lit)); // a second frame reuses the map
    CHECK(raster.Stats().ibl);
    const Rgba top = Pixel(lit, W, W / 2, H / 2 - 28), bottom = Pixel(lit, W, W / 2, H / 2 + 28);
    std::printf("  ibl: ball top %d,%d,%d bottom %d,%d,%d\n", top.r, top.g, top.b, bottom.r, bottom.g, bottom.b);
    CHECK(top.r > top.g + 60);
    CHECK(bottom.g > bottom.r + 60);
}

int main(int, char** argv) {
    const std::filesystem::path shaders = std::filesystem::absolute(argv[0]).parent_path() / "shaders";
    TestRenderGraph();
    TestGpu(shaders);
    TestEnvironment(shaders);
    TestSwapchain(shaders);
    TestImGuiDisplay(shaders);
    TestLocalLights(shaders);
    TestTemporalAA(shaders);
    TestPost(shaders);
    TestDecalsAndIbl(shaders);
    TestSunCascades(shaders);
    TestPathTracerHistory(shaders);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
