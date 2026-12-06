# Milestone 3 (Project Metropolis) - persistent tracker

Update after every piece. Status: Implemented and verified / Implemented but unverified / Partially implemented / Blocked / Not implemented.
Directive text: the Milestone 3 brief (sections 1-17). This file is the resume point if a session ends.

## Phase 0 - baseline (section 1)

| Item | Status | Evidence |
| --- | --- | --- |
| Release build + 7 ctest suites | Implemented and verified | 7/7 at commit e8aa7ff |
| Debug build + tests | Implemented and verified | 7/7 pass (170 s) at c1796d0 |
| Raster "505 -> 360 FPS" regression | Not a regression (methodology) | M2's 505 FPS came from `--env-demo --autoplay --raster --resolution 2560x1440 --no-vsync`. Re-running that exact command on M2.1 code gives **510 FPS**. The 360 figure came from the new `--benchmark` run (fixed demo camera, 30 s, with the soak/stream hooks and per-frame recording), a different and heavier workload. |
| PT "180 -> 161 traced FPS" regression | Not a regression (methodology) | Same autoplay command for path tracing at 1920x1080: **191 traced FPS** (GPU 4.96 ms) vs 180 in M2. |
| Stress traced-FPS = 0 | Fixed, verified | Cause: `--stream-test` toggles the renderer to raster at 30 s, so the quit-time read saw raster. `--benchmark` now keeps the last traced FPS seen while path traced (`src/main.cpp`). A 15 s stress run read 247 traced FPS. |

Benchmark rule going forward: quote both the autoplay (M2-comparable) number and the `--benchmark` number, label each.

## Workstreams (sections 2-14)

| # | Workstream | Status |
| --- | --- | --- |
| 2 | Native Vulkan raster renderer, OpenGL removal | Partially implemented: step (a) foundation landed (see "Workstream 2" below); GL remains the display path; OpenGL not removed |
| 3 | Dynamic lights, shadows, AO, IBL, TAA, volumetrics, decals | Not implemented |
| 4 | Environment integration into city, visual verification of snow / shafts / underwater | Partially implemented (M2 / M2.1 systems exist; city integration and remaining visual checks not done) |
| 5 | Urban infrastructure (roads, lane graphs, signals, streaming, editor tools) | Not implemented |
| 6 | Living city (200 pedestrians, 100 vehicles) | Not implemented |
| 7 | Third-person character and vehicle polish | Partially implemented (M1/M2 foundation; no new work) |
| 8 | Audio completion; human listening | Partially implemented (M2.1 objective tests; awaiting human) |
| 9 | Project Metropolis district, Explore and Showcase modes | Not implemented |
| 10 | Menu, branding, launcher | Not implemented |
| 11 | Editor modernization and widget tests | Not implemented |
| 12 | Performance targets at scale | Not measurable until 5/6/9 exist |
| 13 | 60-min integrated city soak, Windows + Linux + macOS verification | Not implemented (Linux build verified for M2.1 code only; macOS unverified) |
| 14 | Investor package | Not implemented |

## Decisions
* 2026-12-05: Regression investigation concluded as methodology difference; no engine change needed.
* Vulkan raster renderer is the critical path: lights, shadows, TAA and the city preview all depend on it. Recommended order: (a) Vulkan raster core + render graph, (b) lights/shadows/TAA, (c) road/lane graph + traffic/pedestrian sim (independent of renderer, can run in parallel), (d) district content, (e) menu/showcase, (f) editor, (g) package.

## Blockers
* None external. The scope is several engineer-months; sequential single-session progress is the limit.

## Workstream 2 - native Vulkan raster renderer (step a)

Code: `src/renderer/vk/` (`VulkanRaster`, `RenderGraph`), `shaders/raster_*`, shared device in `src/raytracing/VulkanContext.*`.
Tests: `MAGE_VulkanRasterTests` (ctest `vulkan_raster`, 58 checks; GPU parts print SKIPPED and pass without a suitable device).

| Item | Status | Evidence / gap |
| --- | --- | --- |
| Shared Vulkan device (raster + path tracer) | Implemented and verified | `vk::Context::Init(error, InitOptions)`: graphics queue, dynamic rendering, multi-draw indirect, optional swapchain, **ray queries optional**. The Renderer creates one device; the path tracer borrows it (`PathTracer::Init(..., shared)`). Runtime check: path tracing still runs (144 traced FPS, 1280x720, 778 instances). Without ray queries the raster backend still initialises (code path untested: only RT-capable NVIDIA GPUs available here). |
| GPU allocator | Implemented and verified | VMA through `vk::Context`; per-slot growable buffers, dedicated render targets. |
| Async uploads | Implemented and verified | Mesh buffers go through staging buffers + a fenced transfer submit with no CPU wait; `pendingUploads` reaches 0 by the third frame (test). Textures are not uploaded yet. |
| Descriptor management | Implemented and verified | Growable `DescriptorAllocator`, reset per frame slot; no pool growth over 20 frames (test). Bindless texture arrays: not implemented. |
| Pipeline cache | Implemented and verified | Persisted to `shaders/vk_raster_pipeline_cache.bin`; second start loads 67 688 bytes (test). |
| Render graph | Implemented and verified | `rg::RenderGraph`: dead-pass culling, state-based barrier derivation, write hazards, final transitions; 4 live passes per frame (cull, scene, tonemap, readback). CPU unit tests. No transient resource aliasing yet. |
| Instancing, indirect draws, frustum culling | Implemented and verified | Instances sorted per mesh x cull mode, `raster_cull.comp` compacts them into per-draw ranges and writes `VkDrawIndexedIndirectCommand`; 10 000 cubes = 1 draw call, GPU visible count == CPU frustum count (2896/2896, test). |
| Swapchain | Implemented and verified (headless-window self test) | `VulkanRaster::AttachWindow/RenderToWindow`, resize recreation, FIFO / mailbox / immediate; 30 + 10 frames presented to a hidden GLFW_NO_API window. The Engine still creates an OpenGL window, so the swapchain is not the display path yet. |
| GPU timestamps | Implemented and verified | `VulkanRasterStats::gpuMs` per frame slot. |
| PBR meshes (sun GGX + hemispheric ambient + fog + ACES, checker, emissive, double sided) | Implemented and verified | GL/Vulkan parity capture (`MAGE_VK_PARITY=<prefix>`, shadows off for both): testbed 1280x720, 778 draws, mean abs diff 0.02/255, 0.01 % of pixels differ > 16 (`docs/m3/vk_parity_*.png`). |
| Procedural sky + sun disc | Implemented and verified | Same parity capture. |
| Off-screen target + readback | Implemented and verified | `RenderToImage`, `Renderer::CaptureVulkan`. |
| Shadow maps | Not implemented | Parity captures disable shadows on both sides. |
| Textures (base colour, metal-rough, normal, emissive, alpha cutout) | Not implemented | Materials with textures render with factors only. |
| Skinned meshes | Not implemented | Skipped and counted (`skipped`). |
| Environment path (HDR weather materials, water, vegetation, particles, composite fog) | Not implemented | Parity capture is skipped when the environment is active. |
| Debug lines (physics debug), ImGui | Not implemented | ImGui still uses the OpenGL backend. |
| Editor viewport target | Not implemented | |
| Display through Vulkan (window without GL context), `--vulkan` switch | Not implemented | Needs the Engine window/ImGui port. |
| Remove OpenGL runtime dependency | Not implemented | Blocked on all rows above. |
| Validation layers | Not exercised | `VK_LAYER_KHRONOS_validation` is not installed on this machine; `MAGE_VK_VALIDATION=1` enables it where present. Barriers are derived by the graph but unvalidated by the layer. |
| Linux / macOS | Not verified | MoltenVK has no ray query: raster backend is designed to run there (RT optional) but was not built or run. |

Small cross-module edits needed by this step: `MeshLibrary` keeps only its CPU copy when no GL context is loaded (headless Vulkan, tests); `Engine::Init` now always passes the shader directory (`Renderer::Init(dir, enablePathTracer)`) so `--raster` still initialises the Vulkan backend.

Next (step a continued): bindless textures + material buffer, shadow map pass in the graph, skinned vertex streaming, environment passes, line renderer, then a Vulkan window + ImGui backend and the `--vulkan` switch, followed by GL removal.
