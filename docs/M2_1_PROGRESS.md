# Milestone 2.1 (technical closure) - progress and continuation

Persistent checklist. If a session is interrupted, continue from "Next actions".

## Checklist

| # | Item | Status |
| --- | --- | --- |
| 1 | Reproduce M2 results (build, tests, benchmarks) | done (M2 numbers re-measured at the end of M2) |
| 2 | Soak instrumentation: heap live / committed bytes, block counts, all resource counts, CSV | done (`src/scene/SoakTest.*`, `--stream-test --soak-csv`) |
| 3 | 30-minute soak | done (see Results) |
| 4 | 60-minute soak | done (private memory saturates, heap flat) |
| 5 | Repeated engine init / shutdown test | done: `--init-shutdown <n>`, 10 cycles with Vulkan + GL + .NET: private memory flat (500-512 MB, no ratchet), heap +50 KB / cycle |
| 6 | Audio: objective signal tests (separation, impulse, curves, clipping, all directions) | done: tests/AudioSignalTests.cpp, 53 checks pass (Debug); fixed elevation cue, wall low-pass, added master limiter |
| 7 | Audio: captured WAV listening scenarios + CEO listening procedure | done: `MAGE_AudioSignalTests --capture <dir>` (15 WAVs), docs/AUDIO_LISTENING_TEST.md; awaiting human listening |
| 8 | Path-traced water: dielectric refraction, IOR, Beer-Lambert, underwater, entry/exit | implemented (pathtrace.comp, Material.water); viewed above and below the pond; no automated image test |
| 9 | Path-traced vegetation: grass/bush/tree instances, alpha, wind via instance transforms, LOD, streaming | pending |
| 10 | Vulkan raster renderer (swapchain, pipelines, PBR, skinned, instancing, sky, water, particles, fog, post, ImGui, off-screen, timestamps) | pending |
| 11 | Clustered dynamic lights (point, spot, directional), cascaded + local shadows, quality levels | pending |
| 12 | TAA (jitter, motion vectors, history rejection, sharpening) + FXAA option | pending |
| 13 | Remove OpenGL after parity | pending |
| 14 | Inspect every previously unviewed effect in both renderers, fix defects | pending |
| 15 | Environment panel functional tests (actions layer + scripted run) | done for the actions layer: `src/tools/EnvironmentActions.*`, 72 checks in tests/EnvironmentTests.cpp (every control, clamping, invalid input, JSON save/load, sector items kept); widget wiring not covered by automated tests (`--open-env-panel` smoke run only, no crash, panel not visible in the screenshot path) |
| 16 | Linux build and tests (Docker available) | done: Ubuntu 24.04 / gcc, all 7 ctest suites pass, runtime smoke on Xvfb + llvmpipe (`tools/docker`) |
| 17 | macOS / MoltenVK assessment and capability detection | pending |
| 18 | Stress demo (lamps, headlights, interiors, dense vegetation, water, underwater, streaming, fast camera) | pending |
| 19 | Benchmarks (avg, 1% low, percentiles, CPU/GPU, RAM/VRAM, light/vegetation/water cost) | pending |
| 20 | Regression tests Release + Debug, docs, closure report with matrix | pending |

## Current architecture notes

* Raster: OpenGL 4.6 (`src/renderer/Renderer*.cpp`, environment path in `RendererEnvironment.cpp`).
* Path tracer: Vulkan headless device (`src/raytracing/VulkanContext.*`, `PathTracer.cpp`), result read back into a GL texture.
* Soak: `MAGE_Runtime --env-demo --background --stream-test --soak-csv file.csv --quit-after <s>`.

## Results so far

* 22 s soak smoke test: heap live 124 -> 131 MB, committed 137 -> 138 MB (sectors reloaded between samples).

* 30-minute soak (env demo, path traced, `build/soak30.csv`): 15,000 sector loads, 72,000 one-shot emitters,
  180,019 audio callbacks with 0 late. At equal state (4 entities, 3 bodies, away from the demo) heap live
  memory is flat: 123.9 MB at 10 s, 124.9 MB at 180 s, 125.0-125.5 MB from 360 s to 1800 s. Heap committed
  rises 139 -> 150.6 MB by 720 s and then stays flat (allocator caching). Process private memory still
  rises 1224 -> 1268 MB (about 1.5 MB/min) while the heap does not: the growth is outside the CRT heap
  (Vulkan / driver allocations of the path tracer switching on and off every 30 s are the first suspect).
  Next: same soak raster-only and with renderer switching off, plus VMA statistics, to locate it.

* Release rebuilt; ctest 7/7 pass in Release (24 s) and Debug (174 s).
* Memory-growth investigation (Release, 15 min each, `build/soak_*.csv`):
  * raster only, scripts on: private 342 -> 373 MB (+31, heap committed +14: allocator cache, rest is the .NET GC heap and GL driver)
  * path traced, no toggling, scripts on: 1300 -> 1323 MB over 12 min
  * raster, `--no-scripts`: 334 -> 342 MB over 10 min (heap committed +10)
  * path traced, no toggling, `--no-scripts`: 1275 -> 1227 MB (a driver trim at ~190 s), then flat +4 MB
  Heap live bytes are flat in every run. Conclusion so far: no leak in the path tracer or Vulkan code (flat or decreasing
  without toggling); the residual rise is allocator caching plus the .NET GC heap that warms up; the 60-minute run decides
  whether it saturates.
* Repeated init/shutdown: `MAGE_Runtime --background --init-shutdown 10` (Debug, full engine each cycle).
* Linux: see `tools/docker/` (Dockerfile.ubuntu, build-and-test.sh). Fixes: missing `<utility>` in WaterPhysics.cpp
  (gcc), NavTests random-point tolerance (the circle is centred on the snapped point and the pull-back can overshoot 0.15 m).

## Next actions

1. Locate the non-heap private-memory growth (see Results): soak with `--raster`, then path traced without switching.
2. Rebuild Release (it was locked by the soak), run ctest Release (7 suites incl. audio_signal).
3. Path-traced water (item 8), designed but not yet coded:
   * `Material`: add `water`, `absorption`, `turbidity`. Water instances get flag 16 (kInstanceWater), absorption in emissionRoughness.rgb, no light-list entry.
   * FrameUBO: add `water` (camera underwater, absorption) and `waterScatter`.
   * pathtrace.comp: keep `frontFace` before the two-sided flip (line ~108); water hit = exact Fresnel, refract / TIR, track `inWater`; Beer-Lambert + in-scatter per segment; shadow rays through the surface from below attenuated by exp(-sigma t).
   * RendererEnvironment SubmitEnvironmentPathTraced: set the water material; WaterBodyDesc gains `ior`.
4. Then items 9 onward.

## Final state (see docs/MILESTONE2_1_REPORT.md)

* 60-minute soak done: heap flat, private memory saturates ~1327 MB.
* PT water, PT grass/trees/sway, Linux (7/7 + smoke), MoltenVK detection, benchmark harness, stress demo done.
* Items 10-13 (Vulkan raster, dynamic lights, TAA, GL removal) NOT started.
* Benchmarks: raster 360 FPS @1440p, PT 161 traced FPS @1080p (below M2 505 / 180).
