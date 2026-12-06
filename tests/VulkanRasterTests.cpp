// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Vulkan raster renderer tests: render graph (CPU only), then off-screen rendering on the GPU with pixel checks,
// GPU frustum culling against the CPU frustum, async uploads, pipeline cache persistence, shared device, swapchain.
// GPU tests print SKIPPED (and pass) when no suitable Vulkan device is present.
#include "core/Camera.h"
#include "raytracing/PathTracer.h"
#include "renderer/Renderer.h"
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
    CHECK(raster.Stats().drawn == 3 && raster.Stats().drawCalls == 3 && raster.Stats().livePasses == 4);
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
