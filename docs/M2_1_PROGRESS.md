# Milestone 2.1 (technical closure) - progress and continuation

Persistent checklist. If a session is interrupted, continue from "Next actions".

## Checklist

| # | Item | Status |
| --- | --- | --- |
| 1 | Reproduce M2 results (build, tests, benchmarks) | done (M2 numbers re-measured at the end of M2) |
| 2 | Soak instrumentation: heap live / committed bytes, block counts, all resource counts, CSV | done (`src/scene/SoakTest.*`, `--stream-test --soak-csv`) |
| 3 | 30-minute soak | running |
| 4 | 60-minute soak | pending |
| 5 | Repeated engine init / shutdown test | pending |
| 6 | Audio: objective signal tests (separation, impulse, curves, clipping, all directions) | done: tests/AudioSignalTests.cpp, 53 checks pass (Debug); fixed elevation cue, wall low-pass, added master limiter |
| 7 | Audio: captured WAV listening scenarios + CEO listening procedure | done: `MAGE_AudioSignalTests --capture <dir>` (15 WAVs), docs/AUDIO_LISTENING_TEST.md; awaiting human listening |
| 8 | Path-traced water: dielectric refraction, IOR, Beer-Lambert, underwater, entry/exit | pending |
| 9 | Path-traced vegetation: grass/bush/tree instances, alpha, wind via instance transforms, LOD, streaming | pending |
| 10 | Vulkan raster renderer (swapchain, pipelines, PBR, skinned, instancing, sky, water, particles, fog, post, ImGui, off-screen, timestamps) | pending |
| 11 | Clustered dynamic lights (point, spot, directional), cascaded + local shadows, quality levels | pending |
| 12 | TAA (jitter, motion vectors, history rejection, sharpening) + FXAA option | pending |
| 13 | Remove OpenGL after parity | pending |
| 14 | Inspect every previously unviewed effect in both renderers, fix defects | pending |
| 15 | Environment panel functional tests (actions layer + scripted run) | pending |
| 16 | Linux build and tests (Docker available, needs download authorization) | blocked on authorization |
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

## Next actions

1. Read build/soak30.csv / soak30.log (30-minute soak started with `--stream-test`); compare heap live vs committed.
2. Rebuild Release (it was locked by the soak), run ctest Release (7 suites incl. audio_signal).
3. Path-traced water (item 8), designed but not yet coded:
   * `Material`: add `water`, `absorption`, `turbidity`. Water instances get flag 16 (kInstanceWater), absorption in emissionRoughness.rgb, no light-list entry.
   * FrameUBO: add `water` (camera underwater, absorption) and `waterScatter`.
   * pathtrace.comp: keep `frontFace` before the two-sided flip (line ~108); water hit = exact Fresnel, refract / TIR, track `inWater`; Beer-Lambert + in-scatter per segment; shadow rays through the surface from below attenuated by exp(-sigma t).
   * RendererEnvironment SubmitEnvironmentPathTraced: set the water material; WaterBodyDesc gains `ior`.
4. Then items 9 onward.
