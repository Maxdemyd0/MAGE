# MAGE M3 - Report for the Workflow Director (2026-12-08)

## Verdict
**Milestone 3 is NOT complete. There is no release candidate.** A visible, playable city exists, but mandatory rendering
work, gameplay integration, final verification and `docs/MILESTONE3_REPORT.md` are outstanding.

Repository: `main` at `98d83bd`, 58 commits ahead of `origin/main`, nothing pushed. `m3/gameplay` is 13 commits ahead of
main and unmerged. Figures below come from the developer sessions' committed reports; the lead session did not re-run them.

## Decision needed from the CEO
Approve or reject merging `m3/gameplay` into main. A trial merge built and passed 21/21 tests
(`docs/M3_GAMEPLAY_MERGE_TRIAL.md`). Main has moved since that trial, so re-verify after merging.

## Delivered
* City simulation: roads, lanes, signals, traffic, pedestrians, deterministic.
* Project Metropolis district (212 buildings, procedural, curved roads, park, water) running in the engine.
* Menu, Explore, Cinematic Showcase and Benchmark modes; on-foot player and drivable car.
* Day, sunset, night and rain; wet roads.
* Vulkan display path (`--vulkan`): clustered lights, spot shadows, sun shadow map, TAA, bloom, auto exposure, SSAO,
  fog and light shafts.
* Path-tracer many-light sampling and denoiser rework.
* Package v0.3 in `release/`: 86 s screen recording of the live showcase, screenshots, feature matrix, benchmarks,
  limitations, attribution, controls, technology overview, CEO manual checklist. Windows launcher tested.

## Path-tracing noise (director intervention)
Night showcase, 1920x1080, RTX 4070 Ti SUPER: **38 -> 65 traced FPS** (GPU average 11.7 ms, p99 14.1 ms); rain 65.
Static night view against an accumulated reference: RMS difference 11.5 of 255.

**Not accepted yet.** Dark blotches near building bases and occasional coloured fireflies remain. Flicker and ghosting in
motion are unverified. Not done: motion vectors for moving objects, diffuse/specular split, ReSTIR DI and NRD evaluation,
quality presets. Accumulation still restarts often in the city for an unidentified reason.

## Performance and stability
* City raster, 1600x900: Vulkan day 356-373 FPS, night 386-390 FPS. **Not measured at the 2560x1440 target.**
* The rendered benchmark had about 70 vehicles and 100 pedestrians. 100 vehicles + 200 pedestrians was measured only
  without rendering (66 us per frame for simulation, sync and animation preparation).
* 60-minute soak: completed, no crash. It found a mesh leak (+336 MB per city rebuild), now fixed. Private memory still
  grew 43 MB over the last 50 minutes, slowing but not flat. Three frame-rate dips (down to 15 FPS) are unexplained.
  The soak did not exercise path tracing or OpenGL/Vulkan switching.

## Tests and platforms
* Latest reports: city session Debug 16/16; renderer session Release 16/16 at `b2bc0f0`, Debug not re-run there.
  `release/BENCHMARK_REPORT.md` still quotes 13/13 and is stale.
* Windows: run on real hardware. Linux: builds in a container, city suites pass, launcher works only through the OpenGL
  fallback under software rendering; no real-GPU test. macOS: unverified.

## Outstanding mandatory work
1. Gameplay merge and integration.
2. OpenGL removal (still the default path), cascaded sun shadows, image-based lighting, decals and remaining lighting items.
3. Denoiser acceptance (see above).
4. City audio: events exist but do not drive the audio engine. Existing audio has not been heard by a person.
5. Rigged pedestrian animation, vehicle damage feedback, geometry streaming; city editor mouse interaction unverified.
6. Art quality: procedural, low-poly, untextured. This is a stylised prototype, not AAA-quality presentation.
7. Final integrated run: clean Debug and Release, all tests, new 60-minute soak with renderer switching and path tracing,
   1440p and 1080p benchmarks with the full agent count, VRAM figures.
8. `docs/MILESTONE3_REPORT.md` with the acceptance matrix; refresh the release package afterwards.

## Process notes
* Codex was not reachable from the lead session; no independent review by Codex is recorded here.
* Loose uncommitted scratch images and `scratch_dump/` are in the repository root.

## CEO manual checks
Audible output, physical gamepad, subjective visual quality (`release/CEO_MANUAL_CHECKLIST.md`).

## Launch
`MAGE_Runtime --city --vulkan` (details in `release/CONTROLS.md` and `release/README.md`).
