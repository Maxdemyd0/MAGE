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
| 2 | Native Vulkan raster renderer, OpenGL removal | Partially implemented: Vulkan raster path covers meshes, shadows, environment and ImGui, and is selectable as the display path (`--vulkan`); GL stays the default and the editor / path-traced overlay still use it; OpenGL not removed (see "Workstream 2" below) |
| 3 | Dynamic lights, shadows, AO, IBL, TAA, volumetrics, decals | Not implemented |
| 4 | Environment integration into city, visual verification of snow / shafts / underwater | Partially implemented (M2 / M2.1 systems exist; city integration and remaining visual checks not done) |
| 5 | Urban infrastructure (roads, lane graphs, signals, streaming, editor tools) | Partially implemented: renderer-independent `src/city` library (road network, lane graph, intersections, signals, sidewalks, crossings, parking, JSON serialization, spatial grid) is implemented and verified headless (ctest `city`, Debug + Release). Not done: sector streaming, editor tools, curved roads. Procedural geometry for roads/intersections/sidewalks/markings/crosswalks/signals/buildings/props is generated from the description (`CityGeometry`, see `docs/M3_INTEGRATION_REPORT.md`) |
| 6 | Living city (200 pedestrians, 100 vehicles) | Partially implemented: traffic + pedestrian agents run headless at 200 peds + 100 vehicles (~30 us/update serial); verified by ctest `city` and `city_bench_smoke`. Integrated into the ECS (`CityWorld`: persistent IDs, streaming, interpolation, visual state, player body) and exercised on the Metropolis district headless (~66 us/frame total). Not done: engine-renderer drawing of agents, rigged models, physics, audio engine hookup |
| 7 | Third-person character and vehicle polish | Partially implemented (M1/M2 foundation; no new work) |
| 8 | Audio completion; human listening | Partially implemented (M2.1 objective tests; awaiting human) |
| 9 | Project Metropolis district, Explore and Showcase modes | Partially implemented: district description + procedural geometry (~305k tris, 212 buildings) + CPU-preview screenshots exist; Explore/Showcase modes, player character, drivable vehicles and in-engine rendering are **not** done |
| 10 | Menu, branding, launcher | Not implemented |
| 11 | Editor modernization and widget tests | Not implemented |
| 12 | Performance targets at scale | Not measurable until 5/6/9 exist |
| 13 | 60-min integrated city soak, Windows + Linux + macOS verification | Not implemented (Linux build verified for M2.1 code only; macOS unverified) |
| 14 | Investor package | Not implemented |

## City simulation library (`src/city`, workstreams 5 + 6 simulation core)

Renderer independent (glm + nlohmann_json only, static lib `mage_city`; tests link the engine's `JobSystem.cpp` directly so they build without the renderer). A city is **loaded from a JSON description** (`CityDesc`, version 1: nodes, roads, parking, crossings, POIs, signal timing); nothing is hardcoded. Tests generate a grid description, write it to a file and load it back like a shipped city.

| Piece | What exists | Evidence |
| --- | --- | --- |
| Description / serialization | parse + validate + save (`CityDesc.*`), error messages, stable round trip | `city` [desc] |
| Road network | roads -> directed lanes (1-4 per direction, one-way, kerb-first indexing), intersection connector lanes (straight/left/right, dead-end U-turn), per-connector conflict sets, edge-based A* with no U-turns and per-road penalties | [network] |
| Signals | fixed-time phases grouped by approach axis, green/yellow/all-red | [signals/sidewalks] |
| Pedestrian graph | sidewalks both sides, corner wrap-around (never across the carriageway), node-end + mid-block crossings, POIs snapped to sidewalks, parking spots | [signals/sidewalks] |
| Spatial partitioning | `SpatialGrid` (lane lookup, pedestrian neighbours) | [spatial grid], [network] |
| Traffic agents | IDM car following, stop lines, conflict-aware intersection claims (priority + gap acceptance + anti-starvation), signals, yellow dilemma, queues, pedestrian yielding, obstacle avoidance (lane change), blocked-route recovery (u-turn + reroute, forced respawn as last resort), parking trips, weather (speed, headway), distance-based sim LOD | [traffic basics] [signal compliance] [obstacles] [parking] [multi lane] [sim LOD] |
| Pedestrians | daily routines (home/work/lunch/leisure on a clock), A* on the sidewalk graph, crossings that obey signals and vehicle gaps, neighbour avoidance (keep right), hurrying, rain (umbrellas, shelter, staying in), snow slow-down, sim LOD | [pedestrian crossings] [pedestrians] [weather / routines] |
| Threading | stages are read-only parallel plans (path search, steering, IDM) + serial integration/arbitration; results are bit-identical for any thread count (checked 1/3/7 workers) | [determinism / threading] |

Stress test (ctest, 4 sim-minutes, 100 vehicles + 200 pedestrians on a 5x5 grid): 0 vehicle overlaps, 0 red-light claims, 0 vehicle/pedestrian contacts, 0 forced respawns in the committed seed. Mean vehicle speed is low (~2.4 m/s incl. stops: 25 s phases, many crossings, 200 pedestrians on a small grid); this is a city-feel tuning item, not a correctness one.

Per-update cost (`MAGE_CityBench`, Release, 16-thread machine, 60-120 s of sim after 5 s warm-up, `city_bench.csv` has every sample):

| Config | Vehicles | Peds | mean us | p95 us | p99 us | max us |
| --- | --- | --- | --- | --- | --- | --- |
| serial | 100 | 200 | 30.3 | 35.1 | 50.4 | 163.7 |
| JobSystem, every stage dispatched (threshold 1) | 100 | 200 | 68.1 | 77.0 | 95.0 | 187.5 |
| JobSystem, default threshold 512 (== serial here) | 100 | 200 | 30.2 | 35.7 | 44.8 | 299.0 |
| serial | 1000 | 2000 | 345.5 | 413.4 | 516.8 | 862.5 |
| JobSystem (threshold 512) | 1000 | 2000 | 310.5 | 379.3 | 446.7 | 683.3 |
| serial, 20x20 grid | 300 | 600 | 274.9 | 343.6 | 493.6 | 963.7 |
| JobSystem (threshold 512), 20x20 grid | 300 | 600 | 284.8 | 354.7 | 533.5 | 1120.1 |

Honest reading: the M3 target scene costs ~0.03 ms (0.2% of a 16.7 ms frame) on one thread. Multithreading is **not** justified at that size (dispatching every stage more than doubles the cost), and at 10x agents only gains ~10% because arbitration, occupancy rebuild and integration stay serial. So the pool is wired in (`CitySim::SetParallelFor`, default threshold 512 agents per stage) and kept deterministic, but it is not where the performance comes from. Debug is ~14x slower (437 us serial) and still far inside the budget.

Known limits / not done: roads are straight segments (no curves/splines); one fixed signal plan per node (no actuated/left-turn phases); no lane changes for overtaking, only for obstacles and kerb access; vehicle blocked-route u-turns teleport to the opposite lane; pedestrians never leave the sidewalk graph except on crossings (no jaywalking, no vehicles on sidewalks); no vehicle-vehicle contact beyond center-distance checks; clock vs walking time is not scaled (default `timeScale` 60 means a 5-minute walk is 5 clock hours); nothing is rendered or streamed yet; not built or run on Linux/macOS; the full-project Debug ctest was not re-run after this change (only the `city` suites in Debug; the other 8 suites pass in Release against their existing binaries, which this change does not touch).

## City integration (continuation; details in `docs/M3_INTEGRATION_REPORT.md`)
Delivered: `CityWorld` (sim -> ECS sync), `CityGeometry` (procedural urban construction, curved roads), `CityDebugView` + `MAGE_CityShowcase` (CPU preview), `assets/city/metropolis.json` + `tools/make_metropolis.py`, `CameraPath` / showcase sequence (`assets/city/showcase.json`), `CityEditor` model, the engine hookup `CityDemo` (`MAGE_Runtime --city`: menu, Explore with player + drivable car, Cinematic Showcase, Benchmark, in-engine editor window, physics colliders + kinematic agent bodies, time-of-day / weather), engine-rendered screenshots (OpenGL raster path), tests (ctest `city`, `city_integration`, `city_tools`, bench smokes). Not delivered / unverified: Vulkan display path and path tracer with the city, dynamic night lights, editor mouse interaction under test, audio from city events, 60-minute engine soak, Linux/macOS. The report lists every limitation.

## Decisions
* 2026-12-05: Regression investigation concluded as methodology difference; no engine change needed.
* 2026-12-05: City simulation lives in `src/city` as a separate static library (not in MAGE_Engine) so it builds and tests without the renderer; renderer/editor integration later just links `mage_city`.
* Vulkan raster renderer is the critical path: lights, shadows, TAA and the city preview all depend on it. Recommended order: (a) Vulkan raster core + render graph, (b) lights/shadows/TAA, (c) road/lane graph + traffic/pedestrian sim (independent of renderer, can run in parallel), (d) district content, (e) menu/showcase, (f) editor, (g) package.

## Blockers
* None external. The scope is several engineer-months; sequential single-session progress is the limit.

## Workstream 2 - native Vulkan raster renderer (step a)

Code: `src/renderer/vk/` (`VulkanRaster`, `RenderGraph`), `shaders/raster_*`, shared device in `src/raytracing/VulkanContext.*`.
Tests: `MAGE_VulkanRasterTests` (ctest `vulkan_raster`, 150 checks; GPU parts print SKIPPED and pass without a suitable device).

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
| Shadow maps (sun, 2048, 3x3 PCF, alpha-cutout casters, skinned casters) | Implemented and verified | Graph pass `shadow` + comparison sampler; GL/Vulkan parity capture with shadows on: 1280x720, 778 draws, mean abs diff 0.03/255, 0.03 % pixels > 16 (`docs/m3/vk_parity_shadows_*.png`); unit test checks a cube shadow. Cascades / local shadows belong to the lighting step. |
| Textures (base colour, metal-rough, normal, emissive, alpha cutout) | Implemented; sampling and cutout verified by test, normal map and metal-rough maps unverified | Bindless 1024-slot update-after-bind array, textures uploaded on first use from the CPU mip chain (async), trilinear repeat. Test: split-colour texture renders un-mirrored, alpha cutout discards. Normal-map path (derivative frame with the flipped-viewport sign fix) has no screenshot comparison because the testbed has no normal-mapped materials. |
| Skinned meshes | Implemented and verified | Per-frame vertex streaming into a dynamic buffer, one draw per skinned instance (baseVertex), culled like the rest, shadow casters. Test: streamed geometry renders pixel-identical to the same vertices as a static mesh. No animated-character screenshot comparison with GL yet. |
| Environment path (HDR weather materials, sky, vegetation, water, particles, composite fog) | Implemented; verified by unit tests and GL/Vulkan screenshots (not yet the display path) | `VulkanRaster::SetEnvironment(EnvRenderSettings, vegetation meshes)`. Set 2 (`raster_env.glsl`: env UBO, weather field, scene copies, particle buffers) + push constants. Graph passes: `weatherField` upload, `particleSim` (compute: precipitation volume, emitters, bursts; persistent buffer), `scene` (PBR + weather wetness/puddles/snow, instanced grass/bush/trunk/canopy with wind and vegetation shadow casters, atmosphere sky), `copyScene`, `water` (Gerstner grid, refraction + absorption, SSR, glint, foam, ripples), `copyDepth`, `particles` (soft billboards, premultiplied), `composite` (ray-marched fog + light shafts with the sun shadow map, fog volumes, underwater, ACES, dither) + debug lines. Unit tests (`MAGE_VulkanRasterTests`, 88 more checks): sky, geometry through HDR, grass (instance count, colour, wind motion), tree trunk + canopy draws, wet field darkens ground, fog lifts distant pixels, water + underwater tint, rain streaks that move, emitter smoke. Screenshots (`MAGE_VK_PARITY` now covers the environment path, 150 warm-up frames for the particle history): `docs/m3/vk_env_{day,pond,sunset,night,rain,fog,snow,storm}.png` (OpenGL | Vulkan | difference x8), demo world 1280x720: mean abs diff 0.33 (day), 0.57 (pond), 0.39 (sunset), 0.37 (night), 1.00 (rain), 0.33 (fog), 0.98 (snow), 1.31 (storm) of 255; <= 2.4 % of pixels differ by more than 16 (rain / snow streaks are random per backend). Not covered: path traced overlay mode (grass/particle overlay on top of the path tracer stays GL), fog volumes, lightning, emitter particles in the demo world (unit-tested only), vegetation draws are CPU-culled per 32 m cluster (not GPU-driven). |
| Debug lines (physics debug overlay) | Implemented and verified (unit test) | `SetDebugLines`, drawn depth-tested in the tonemap pass with raw colour; test: visible outside a cube, hidden behind its face. No GL screenshot comparison (testbed draws no lines). |
| ImGui | Implemented and verified | `imgui_impl_vulkan` (volk, dynamic rendering) compiled into the engine; drawn inside the composite pass over the swapchain image (`VulkanRaster::InitImGui/ImGuiNewFrame/RenderToWindow(drawImGui)`), fonts rebuilt through `RebuildImGuiFonts`. Self test `RunImGuiSelfTest` (hidden window, UI covers 13.5 % of the presented frame, read back from the swapchain). |
| Editor viewport target | Implemented and verified (smoke) | `MAGE_Editor --vulkan`: the scene renders into a viewport-sized RGBA8 image shown by `ImGui::Image` (descriptor from `ImGui_ImplVulkan_AddTexture`, `VulkanRaster::SetEditorViewport`), the swapchain carries only the UI in a separate `ui` graph pass (no depth, ImGui pipeline now depth-less). Same raster path as the runtime (no path tracing under `--vulkan`). ctest `vulkan_editor_smoke`; screenshot `docs/m3/vk_editor.png`. Not covered: viewport resize while dragging a dock splitter (resize path recreates the image; exercised only at start-up size), gizmo picking under Vulkan (picking uses the CPU view-projection, unchanged), GL-vs-Vulkan editor image comparison (GL editor default is path traced). |
| Display through Vulkan, `--vulkan` / `--gl` switch | Implemented for the runtime and the editor, GL stays the default | `--vulkan` creates a `GLFW_NO_API` window presented by the swapchain plus a **hidden helper window that still owns the GL context** (mesh / texture libraries and the GL fallback passes live there, so this is not yet a GL-free runtime). Any failure (window, device, swapchain) falls back to the OpenGL window. Path tracing is off under `--vulkan` (the path tracer and its raster overlay are GL display only). Screenshots: interactive runs capture the presented frame including the UI, `--background` runs the scene without UI like the GL path. Stats panel shows the previous frame's draw counts. ctest `vulkan_display_smoke` runs the runtime this way. Evidence: `docs/m3/vk_display_ui.png` (windowed, UI included: OpenGL | Vulkan | difference x8, mean abs diff 0.44/255, 0.23 % pixels > 16), scene-only 1600x900 through both display paths 0.36/255 and 0.014 % pixels > 16; `docs/m3/vk_display_city.png` (`--city --vulkan`). Not covered: path-traced overlay, resize while running (swapchain recreation is unit-tested, not driven in the engine), Linux/macOS. |
| Path-traced display through Vulkan | Implemented and verified (screenshots) | `--vulkan` no longer disables path tracing: `PathTracer::SetCpuOutput` keeps the newest traced frame in CPU memory (no GL upload), `VulkanRaster::SetPathTracedFrame` uploads it when its sequence changes and the `ptcomposite` pass (`raster_ptcomposite.frag`) shows it instead of the shaded scene. The raster scene pass still runs for depth, then the HDR target is cleared and only the particle layer (rain, snow, emitters; premultiplied, alpha = coverage) is drawn and composited over the traced image; debug lines are depth-tested against the raster depth (GL draws them without depth when traced). Water / trees / grass stay traced instances. Screenshots 1600x900 windowed, UI included: traced scene GL vs Vulkan mean abs diff 1.2/255 (0.016 % of pixels > 24), rain 1.7/255 (streaks are random); rain overlay visible on top of the traced frame (`docs/m3/vk_pt_rain.png`: OpenGL | Vulkan). ctest `vulkan_pt_smoke`. Not covered: raster grass overlay mode (`--overlay-grass`), fog volumes / underwater on top of traced frames, frame pacing when the traced frame is older than the raster depth (one-frame lag as on GL). |
| Skinned meshes, albedo / normal / emissive textures, alpha cutout (parity) | Verified by screenshot | `MAGE_VK_PARITY` with `--load-model` at 1600x900: animated mannequin (CPU-skinned, 779 draws) mean abs diff 0.37/255, 0.05 % of pixels > 16; `sample.glb` (textured crate, alpha-cutout panel, emissive) 0.42/255, 0.21 % > 16 (`docs/m3/vk_parity_{mannequin,sample}.png`: OpenGL | Vulkan | difference x8). Residual difference: the soft contact shadow under the feet / crate. Not compared: metal-roughness maps on a metallic asset (no such asset ships; the shader path is unit-tested), animated clip played mid-motion (parity frame is the rest / first clip pose). |
| Remove OpenGL runtime dependency | Not done on purpose | Parity is now shown for meshes, shadows, environment, skinned / textured models, ImGui, display, editor and path-traced display, but removing GL also removes the `--gl` fallback and means porting `MeshLibrary` / `TextureLibrary` / `Shader` / the GL passes and the editor-free paths; what still needs GL: `MeshLibrary` VAOs, `TextureLibrary` textures, GL shadow / sky / blit passes, `RendererEnvironment` (GL env GPU, still used to build traced vegetation instances), `Window` (hidden helper context). Left for a decision (keep the fallback until the lighting step is also on Vulkan only). |
| Validation layers | Not exercised | `VK_LAYER_KHRONOS_validation` is not installed on this machine; `MAGE_VK_VALIDATION=1` enables it where present. Barriers are derived by the graph but unvalidated by the layer. |
| Linux / macOS | Not verified | MoltenVK has no ray query: raster backend is designed to run there (RT optional) but was not built or run. |

Small cross-module edits needed by this step: `MeshLibrary` keeps only its CPU copy when no GL context is loaded (headless Vulkan, tests); `Engine::Init` now always passes the shader directory (`Renderer::Init(dir, enablePathTracer)`) so `--raster` still initialises the Vulkan backend.

Next: the remaining GL/Vulkan screenshot comparisons (normal maps, metal-rough, animated characters) and GL removal once those pass; then the lighting step (clustered lights, cascaded / local shadows, TAA).
