// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Vulkan raster renderer tests: render graph (CPU only), then off-screen rendering on the GPU with pixel checks,
// GPU frustum culling against the CPU frustum, async uploads, pipeline cache persistence, shared device, swapchain.
// GPU tests print SKIPPED (and pass) when no suitable Vulkan device is present.
#include "core/Camera.h"
#include "raytracing/PathTracer.h"
#include "renderer/Renderer.h"
#include "renderer/Texture.h"
#include "renderer/vk/RenderGraph.h"
#include "renderer/vk/VulkanRaster.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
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
    CHECK(raster.Stats().drawn == 3 && raster.Stats().drawCalls == 3 && raster.Stats().livePasses == 5);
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

void TestSwapchain(const std::filesystem::path& shaders) {
    const auto r = VulkanRaster::RunSwapchainSelfTest(shaders, 30);
    if (r.skipped) { std::printf("SKIPPED swapchain test: %s\n", r.reason.c_str()); return; }
    CHECK(r.presented == 30);
    CHECK(r.drawn == 1);
    CHECK(r.presentedAfterResize >= 8); // the swapchain is recreated after the resize
    std::printf("  swapchain: %d frames presented, %d after resize (extent %u)\n", r.presented, r.presentedAfterResize, r.swapExtentW);
}

int main(int, char** argv) {
    const std::filesystem::path shaders = std::filesystem::absolute(argv[0]).parent_path() / "shaders";
    TestRenderGraph();
    TestGpu(shaders);
    TestSwapchain(shaders);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
