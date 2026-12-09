# Milestone 3 (Project Metropolis): production closure report

Date: 2026-12-08. Status: **Milestone 3 is incomplete. No release candidate is claimed.** This report lists what exists, what was measured and what was not. It does not claim AAA quality; the art is original procedural low-poly with generated PBR textures.

Independent review: **none happened.** The independent reviewer (Codex) was not available to this work, so every result below is the author sessions' own verification.

Merge state: the gameplay branch `m3/gameplay` (`64cd7e6`) is **not merged into main**; the CEO has not approved it. All gameplay evidence comes from the trial branch `trial/gameplay-merge-2` (a merge of main plus `m3/gameplay`, kept in the worktree `D:/Main/Coding/MAGE_trial`). Everything marked "main" is without gameplay.

Classes: **IV** Implemented and verified, **IU** Implemented but unverified, **PI** Partially implemented, **BL** Blocked, **NI** Not implemented. "Verified" means an automated test or a measured run on this Windows machine (RTX 4070 Ti SUPER); it never means subjective quality, listening or feel, which stay with the human checklist.

## Revisions
| Item | Revision |
| --- | --- |
| main (this report) | `de52f7f` plus closing doc commits; city/audio/art/soak/benchmark work `eda7155` ... `15dee64` |
| clean baseline before this closure | `2654904` |
| gameplay branch | `m3/gameplay` `64cd7e6` (unmerged) |
| trial merge | `trial/gameplay-merge-2` `aa37701` (tested) |
| soak build | trial `d57d7cb` |

## Requirement matrix
| # | Requirement | Class | Evidence | Commits |
| --- | --- | --- | --- | --- |
| 1 | Gameplay trial merge against current main, conflicts resolved, Debug and Release tests | IV (trial only) | trial branch; conflicts only in three `release/` docs; see "Test results"; `docs/M3_GAMEPLAY_MERGE_TRIAL.md` | `e3f4505` `ec6de0c` `175b326` `ea3472f` `d6fb14c` `d57d7cb` |
| 1a | Merge into main | NI (awaits CEO) | not approved, not done | - |
| 1b | Movement, crouch, jump, first/third-person camera, carry/drop, C# script probe inside Metropolis | IV (trial only) | `--city-gameplay-check` stage 10, ctest `gameplay_city_gl/vk/scripted`, 3 of 3 repeated passes | `77c8315` |
| 1c | Vehicle control, entry/exit, AI to player and back ownership transfer, passenger | IV (trial only) | same check; soak driver enters, drives and exits a car repeatedly | `77c8315` `175b326` |
| 1d | Physical interactions (carry, knock-down, ragdoll recovery) | IV (trial only, automated) | gameplay check and soak driver knock-downs; feel not judged | `175b326` |
| 1e | Rigged pedestrian animation | PI | gameplay branch brings the articulated mannequin and blends for the player; city pedestrians on main are articulated procedural models with a walk cycle, not skinned meshes | branch `4f40d48` (unmerged) |
| 1f | Basic vehicle damage feedback | IV (trial only, objective) | bodywork darkens with damage, smoke above 35 %, HUD percentage; visual quality not judged | `77c8315` |
| 4 | City audio from city events (engine, accel/brake, tyre/surface, footsteps, ambience, rain/wind, spatial, attenuation, occlusion, reverb, virtualization) | IV for objective behaviour; subjective listening NOT done | ctest `city_audio`, samples and listening checklist in `docs/m3/city_audio/` | `eda7155` `dd9ec6f` |
| 4a | Human listening verification | NI (human) | `docs/m3/city_audio/LISTENING_CHECKLIST.md` is for the CEO | - |
| 5a | Textured PBR materials (asphalt, paving, brick, plaster, wood, sand) | IV (present and used; look judged only through screenshots) | original procedural generation, no third-party assets | `8b3583b` `bc86bf5` |
| 5b | Facades, storefronts, window frames/depth, street furniture, vegetation, vehicles, balanced night lighting | PI | present and improved (door frames, lanterns, planters, vehicle detail, restrained signal spill); still low-poly, repetitive at distance | `84376ec` `b14516c` `bc86bf5` |
| 5c | Rigged pedestrians, consistent scale | PI | see 1e; scale is metric throughout the sim | - |
| 5d | Atmospheric depth | PI | fog, light shafts, sky IBL (main) | `9629468` |
| 5e | Geometry streaming and LOD | IV (distance visibility LOD; agents streamed within 220 m); no mesh-level LOD chain | `--city-no-lod`, `city_integration` | `5428b94` |
| 5f | City editor mouse interactions | IV | ctest `city_editor_mouse` (synthetic pointer: place, split, delete, undo, redo) | `27b7b63` |
| 5g | Original or licensed assets, attribution | IV | `release/ATTRIBUTION.md` | `c950675` |
| 6a | Investigate the 43 MB private-memory growth | IV (cause of the heap growth found and fixed); residual private growth bounded but not explained | audio emitter leak (553 emitters after 4 min) fixed; new soak: heap flat, private +64 MB over an hour on a 100 MB mode-dependent sawtooth | `dd9ec6f` |
| 6b | Instrument the three frame-rate dips | IV (instrumented); causes only partly attributed | `[CityStall]` lines with timing split; rebuild hitch ~150 ms per forced rebuild, one 60 s window of `Render.Present` waits at 1800 s with an unproven cause | `dd9ec6f` `b7253b8` |
| 6c | New 60-minute soak: load/unload, streaming, PT/raster switching, weather, vehicle entry/exit, interactions, cinematic, audio | IV on the trial build; not on main (no gameplay on main) | 3621 s, no crash; `docs/m3/city_soak_integrated.csv`, `release/BENCHMARK_REPORT.md` | `b7253b8` |
| 6d | Benchmark the rendered city, 200 pedestrians + 100 vehicles, 1440p raster and 1080p path traced, day/night/rain/stress | IV (measured); **path-traced 60 traced FPS is not reached** | `release/BENCHMARK_REPORT.md`, `docs/m3/city_bench_integrated.csv` | `646ee88` `c7394de` |
| 6e | Traffic crash with more vehicles than roads can hold | IV (fixed, regression test) | ctest `city` 526 checks | `05eae02` |
| 7a | Clean Debug and Release builds and all suites on the final revision | IV on the trial tree (24/24 both configs); main Release 18/18, main Debug not re-verified on the final revision | - | - |
| 7b | Windows on real hardware | IV | all runs on this machine | - |
| 7c | Linux Vulkan on a real GPU | NI: no Linux GPU available; container build and headless suites only | `docs/M3_GAMEPLAY_MERGE_TRIAL.md`, container notes in `release/LIMITATIONS.md` | - |
| 7d | macOS | NI, no claim | - | - |
| 8 | Release package refresh (launchers, modes, settings, recording, screenshots, matrix, benchmarks, limitations, overview, attribution, CEO checklist) | IV for the files; the package describes main without gameplay | `release/` | `c950675` `646ee88` `b7253b8` `15dee64` and the closing doc commit |
| 9 | This report | IV | - | - |

## Renderer items (owned by the renderer session; status as reported to this session)
| Item | Class |
| --- | --- |
| Named history resets, previous transforms for moving instances, per-pixel rejection, extra disocclusion samples, quality presets (path tracer) | IV (`75b23cb` `05ca608`) |
| Cascaded sun shadows (Vulkan raster) | IV (`aea2585`) |
| Vulkan as the runtime default, `--gl` fallback | IV (`c524071`); the editor still defaults to OpenGL |
| Sky image based lighting, projected decals (raster only) | IV (`348add3`); nothing in the city submits decals |
| BLAS rebuild hitches removed, depth-only raster under traced frames | IV (`eeb32e1`) |
| Path-traced image quality | PI: below acceptance (soft dark patches, wet-road reflections smear) |
| Diffuse/specular split, ReSTIR DI / NRD, per-object TAA motion vectors | NI |
| OpenGL removal | BL (tracker blocker) |
| Flicker/ghosting and long-duration path-tracing verification | PI: the integrated soak toggled path tracing 6+ times in an hour without a crash; image stability was not judged |

## Performance (details and methodology in `release/BENCHMARK_REPORT.md`)
RTX 4070 Ti SUPER, idle GPU, integrated Metropolis build (trial), 200 pedestrians + 100 vehicles requested, on-screen counts stated in the report.

| Mode | Day | Night | Rain | Stress |
| --- | --- | --- | --- | --- |
| 2560x1440 Vulkan raster, FPS | 171.8 | 197.7 | 172.8 | 120.3 |
| 1920x1080 path traced, FPS (traced FPS) | 56.6 (49) | 59.1 (55) | 54.8 (46) | 41.9 (40) |

The "60 FPS path traced" goal is **not met** under the city load (the renderer session measured 60-62 on the night showcase camera only). Soak: median 144 FPS, p5 113, 43 stalls over 50 ms in an hour.

## Test results
| Tree | Revision | Release | Debug |
| --- | --- | --- | --- |
| Gameplay trial (main + `m3/gameplay`), clean build dir, 0 build errors | `trial/gameplay-merge-2` `aa37701` (contains main `de52f7f`) | **24/24 passed** (154 s) | **24/24 passed** (360 s) |
| main, without gameplay | `de52f7f` | 18/18 passed (run by the renderer session) | Debug on `de52f7f` was still running in the renderer session when this report was written; Debug 18/18 was last verified by me on `eeb32e1` (before the traffic crash fix, recorder and path-tracer changes) |

The trial run includes `gameplay_city_gl`, `gameplay_city_vk`, `gameplay_csharp`, the Vulkan smokes, `city` (with the overfull-network regression test), `city_audio`, `city_editor_mouse`, `city_integration` and `city_tools`. Tests that need a GPU ran on the RTX 4070 Ti SUPER; none was skipped for lack of a device. Run once each; no flakiness study.
## Known limitations and open risks
* No independent review. No human playtest, listening test or visual sign-off.
* Gameplay is verified on the trial branch only; the merge awaits CEO approval and the release package describes main without it.
* Path-traced quality and the traced frame rate under city load are below the stated goals.
* The soak's 60-second window of 50 ms `Render.Present` stalls at 1800 s is unexplained (possible GPU sharing with another session); the residual +64 MB private growth is not attributed to the CRT heap.
* No Linux GPU, no macOS result.
* Art is procedural low-poly; city pedestrians are procedural articulated models, not skinned meshes.
