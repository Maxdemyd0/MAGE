# Milestone 3 (Project Metropolis): production closure report

Date: 2026-12-09 (supersedes the 2026-12-08 version). Status: **Milestone 3 is incomplete. No release candidate is claimed.** This report lists what exists, what was measured and what was not. It does not claim AAA quality; the art is original procedural low-poly with generated PBR textures.

Independent review: **none happened.** The independent reviewer (Codex) was not available to this work, so every result below is the author sessions' own verification.

Merge state: the gameplay branch `m3/gameplay` (`64cd7e6`) is **not merged into main**; the CEO has not explicitly approved it (the Director recommends approval). Gameplay evidence and the playable package come from the trial branch `trial/gameplay-merge-2` (main plus `m3/gameplay`, worktree `D:/Main/Coding/MAGE_trial`), ready to merge instantly on approval. Everything marked "main" is without gameplay.

Classes: **IV** Implemented and verified, **IU** Implemented but unverified, **PI** Partially implemented, **BL** Blocked, **NI** Not implemented. "Verified" means an automated test or a measured run on this Windows machine (RTX 4070 Ti SUPER); it never means subjective quality, listening or feel, which stay with the human checklist (`release/CEO_MANUAL_CHECKLIST.md`).

## Revisions
| Item | Revision |
| --- | --- |
| main at the time of the final test run | `bf2a918` (code identical to `f02c791` plus the city art, docs and tools since `de52f7f`) |
| gameplay branch | `m3/gameplay` `64cd7e6` (unmerged) |
| integrated trial (tested, benchmarked, soaked, packaged, recorded) | `trial/gameplay-merge-2` `d8e728d` |
| repository bundle | `D:/Main/Coding/MAGE-backups/MAGE-2026-12-09.bundle` (all branches, verified); the 12-08 bundle is kept |
| clean baseline before the closure work | `2654904` |

## Requirement matrix
| # | Requirement | Class | Evidence | Commits |
| --- | --- | --- | --- | --- |
| 1 | Fresh gameplay trial merge against current main, conflicts resolved, clean Debug and Release builds and all suites | IV (trial only) | trial `d8e728d`: Release 24/24, Debug 24/24 (`final_Release/Debug` runs); conflicts were only in three `release/` docs at the first merge, later merges clean; `docs/M3_GAMEPLAY_MERGE_TRIAL.md` | `e3f4505` `ec6de0c` `175b326` `d57d7cb` `d8e728d` |
| 1a | Merge into main | NI (awaits explicit CEO approval) | not done | - |
| 1b | Movement, crouch, jump, first/third-person camera, carry/drop, C# script probe inside Metropolis | IV (trial only, automated) | `--city-gameplay-check`, ctest `gameplay_city_gl/vk/scripted` | `77c8315` |
| 1c | Vehicle control, entry/exit, AI to player and back ownership transfer, passenger | IV (trial only, automated) | same check; the soak driver enters, drives and exits a car repeatedly | `77c8315` `175b326` |
| 1d | Physical interactions (carry, knock-down, ragdoll recovery) | IV (trial only, automated; feel not judged) | gameplay check, soak knock-downs | `175b326` |
| 1e | Rigged (skinned) pedestrian animation | IV on the trial build; NI on main | nearest 28 city pedestrians within 40 m use the skinned mannequin with walk/run/idle, desynchronised and speed-varied; far ones stay articulated primitives; one shared mannequin (no clothing/body variety) | branch `4f40d48`, trial `8f84b20` and earlier |
| 1f | Basic vehicle damage feedback | IV (trial only, objective) | darker bodywork, smoke above 35 %, HUD percentage | `77c8315` |
| 4 | City audio from city events (engine, accel/brake, tyre/surface, footsteps, ambience, rain/wind, spatial, attenuation, occlusion, reverb, virtualization) | IV for objective behaviour (ctest `city_audio`, sample WAVs); **no one has listened** | `docs/m3/city_audio/` | `eda7155` `dd9ec6f` |
| 4a | Human listening verification | NI (human) | `docs/m3/city_audio/LISTENING_CHECKLIST.md`, `release/CEO_MANUAL_CHECKLIST.md` | - |
| 5a | Textured PBR materials (asphalt, paving, brick, plaster, wood, sand) | IV (present and used; look judged only through screenshots) | original procedural generation, no third-party assets | `8b3583b` `bc86bf5` |
| 5b | Facade and storefront variety, window frames and depth, street furniture, vegetation, vehicles, night lighting | PI | per-building variants (balconies, shutters, awnings, accent pilasters, curtains, AC units, rooftop tanks, window rhythm and glass tint), four tree species plus shrubs, two-tone car roofs; still low-poly, repetitive at distance; night street shots are dark between lamps | `ef60c76` `ead61dc` `84376ec` `b14516c` |
| 5c | Consistent scale, atmospheric depth | PI | metric scale throughout; fog, light shafts, sky IBL; no new atmosphere work this round | `9629468` |
| 5d | Geometry streaming and LOD | IV (distance visibility LOD; agents streamed within 220 m); no mesh-level LOD chain | `--city-no-lod`, `city_integration` | `5428b94` |
| 5e | City editor mouse interactions | IV (synthetic pointer test) | ctest `city_editor_mouse` | `27b7b63` |
| 5f | Menu presentation | IV (renders; look judged only from a screenshot) | `release/screenshots/m3_final_menu.png` | `ead61dc` |
| 5g | Original or licensed assets, attribution | IV | `release/ATTRIBUTION.md` (all procedural/original; no new third-party asset this round) | `c950675` |
| 6a | Investigate the 43 MB private-memory growth | PI | the original heap growth was an audio emitter leak (fixed). New in this round: a second heap leak (path-tracer previous-pose cache of skinned meshes, +1.5 MB/min) was found by the integrated soak and bisect and fixed by the renderer session (`f02c791`); heap is flat in the third soak (302.6 -> 305.3 MB). Residual private memory growth 36 MB/h is **not attributed** (driver/Vulkan side suspected) | `dd9ec6f` `8a2e0a4` `f02c791` |
| 6b | Instrument and explain the three frame-rate dips | IV (6 of 8 stalls attributed; 2 not) | `[CityStall]` plus `[CityRebuild]` timing: the 126-154 ms full-city rebuild equals the stall frame; the earlier 1800 s cluster did not reappear with an idle GPU (so contention, circumstantial); 2 `Render.Present` waits (88 ms, 144 ms) unattributed; 21 ten-second samples at 76-124 FPS in soak 3 without frame stalls, cause unknown | `dd9ec6f` `8a2e0a4` `4334863` |
| 6c | New 60-minute soak exercising load/unload, streaming, PT/raster switching, weather, vehicle entry/exit, interactions, cinematic, audio | IV on the trial build; not on main (no gameplay) | three soaks: `b7253b8` (first, GPU shared), `8a2e0a4` (idle GPU, found the leak), `4334863` (final: 3620 s, no crash, heap flat, median 144 FPS, 8 stalls) | those |
| 6d | Benchmark the rendered city, 200 pedestrians + 100 vehicles, 1440p raster and 1080p path traced, day/night/rain/stress | IV (measured); caveat below | `release/BENCHMARK_REPORT.md`, `docs/m3/city_bench_final.csv` | `f574009` |
| 6e | Traffic crash with more vehicles than roads can hold | IV (fixed, regression test) | ctest `city` | `05eae02` |
| 7a | Clean Debug and Release builds and all suites on the final revision | IV: trial `d8e728d` 24/24 Debug and 24/24 Release; main `bf2a918` 18/18 Debug and 18/18 Release | see "Test results" | - |
| 7b | Windows on real hardware | IV | all runs on this machine | - |
| 7c | Linux Vulkan on a real GPU | NI: no Linux GPU available here; a guide for the CEO's laptop separates raster from path-tracing verification; container build and headless suites only | `release/LINUX_LAPTOP_VERIFICATION.md`, `docs/M3_GAMEPLAY_MERGE_TRIAL.md` | `eccd827` |
| 7d | macOS | NI, no claim | - | - |
| 8 | Release package refresh (launchers, modes, settings, recording, screenshots, matrix, benchmarks, limitations, overview, attribution, CEO checklist, final playable build) | IV for the files; package built and started from its own folder (8 s hidden run, Vulkan device found) | `release/`, `tools/make_package.sh`, `dist/MAGE-Metropolis-integrated` (untracked, 66 MB, from trial `d8e728d`) | `9d5e7d0` `16717c0` `aa87755` |
| 9 | This report | IV | - | - |

## Renderer items (owned by the renderer session; status as reported to this session)
| Item | Class |
| --- | --- |
| Named history resets, previous transforms for moving instances, per-pixel rejection, extra disocclusion samples, quality presets (path tracer) | IV (`75b23cb` `05ca608`) |
| Per-pixel motion for skinned meshes, dynamic resolution for interactive play | IV (`de52f7f`); the skinned-pose cache leak it introduced was fixed in `f02c791` |
| Emitter sampling limited to the first two path vertices | IV (`e29d5e1`; their night benchmark 52 -> 62-65 FPS) |
| Cascaded sun shadows (Vulkan raster) | IV (`aea2585`) |
| Vulkan as the runtime default, `--gl` fallback | IV (`c524071`); the editor still defaults to OpenGL |
| Sky image based lighting, projected decals (raster only) | IV (`348add3`); nothing in the city submits decals |
| BLAS rebuild hitches removed, depth-only raster under traced frames | IV (`eeb32e1`) |
| Path-traced image quality | PI: below acceptance (soft dark patches, wet-road reflections smear) |
| Diffuse/specular split, ReSTIR DI / NRD, per-object TAA motion vectors | NI |
| OpenGL removal | BL (tracker blocker; deprecation plan documented in `4865c11`) |
| Flicker/ghosting and long-duration path-tracing image verification | PI: soaks toggled path tracing every two minutes for an hour without crash; image stability was not judged |

## Performance (details and methodology in `release/BENCHMARK_REPORT.md`)
RTX 4070 Ti SUPER, trial `d8e728d`, hidden window, vsync off, fixed 40 s route, 150 vehicles / 350 pedestrians simulated (stress 450 / 1050). On screen: day 106 + 179, night 108 + 181, rain 106 + 102, stress 285 + 321 (vehicles + pedestrians), **so 200 pedestrians were never all on screen**.

| Mode | Day | Night | Rain | Stress |
| --- | --- | --- | --- | --- |
| 2560x1440 Vulkan raster, avg FPS | 327.3 | 341.4 | 336.3 | 201.0 |
| 1920x1080 path traced, traced FPS (display avg FPS) | 66.4 (117.8) | 75.3 (129.2) | 63.4 (115.7) | 72.0 (96.3) |

Caveats: (1) the fixed benchmark route only, one GPU, not interactive play (dynamic resolution applies there, not in the benchmark); (2) these are about 2x my 2026-12-08 measurements for the same scene counts; part of the path-traced gain is the renderer's `e29d5e1`, but the raster doubling has no code explanation and the earlier numbers are treated as superseded, not as a regression or an improvement; (3) path-traced image quality is still below acceptance, so a traced-FPS figure is not a quality claim. Soak 3: median 144 FPS, p5 122, p1 100, min 76, 8 stalls over 50 ms in an hour.

## Test results
| Tree | Revision | Release | Debug |
| --- | --- | --- | --- |
| Gameplay trial (main + `m3/gameplay`), clean configure/build, 0 build errors | `d8e728d` | **24/24 passed** (151 s) | **24/24 passed** (356 s) |
| main, without gameplay | `bf2a918` | **18/18 passed** (62 s) | **18/18 passed** (261 s) |

The trial run includes `gameplay_city_gl`, `gameplay_city_vk`, `gameplay_csharp`, the Vulkan smokes, `city` (including the overfull-network regression), `city_audio`, `city_editor_mouse`, `city_integration` and `city_tools`. GPU tests ran on the RTX 4070 Ti SUPER; none was skipped for lack of a device. Run once each; no flakiness study. The renderer session separately reports 274/274 checks in its GPU test suite at `f02c791`.

## Known limitations and open risks
* No independent review. No human playtest, listening test or visual sign-off.
* Gameplay and skinned city pedestrians exist only on the trial branch; the merge awaits explicit CEO approval. The release package and the benchmark/soak numbers come from the trial build, while main alone has no gameplay.
* Path-traced image quality is below goal; the traced frame rate was measured only on the fixed route on one GPU.
* A one-frame 126-154 ms hitch occurs at every full city rebuild (editor Apply, settings Apply); two `Render.Present` waits and some short throughput dips in the soak are unexplained; private memory still creeps up about 36 MB/h (not the CRT heap).
* The raster benchmark numbers doubled between two measurements without a code explanation (see Performance).
* No Linux GPU run and no macOS result; the CEO's Ryzen 5 5500U laptop is expected to run raster only (no hardware ray queries), which the Linux guide states.
* Art is procedural low-poly; night street scenes are dark between lamps; city pedestrians share one mannequin.
* The package under `dist/` is untracked (ignored) and must be rebuilt with `tools/make_package.sh` from the final approved merge.

## What would close M3 (not done)
Explicit CEO approval and the merge of `m3/gameplay`, followed by a rerun of the suites, a short soak and the package from main; the human checks in `release/CEO_MANUAL_CHECKLIST.md` (audio, gamepad, visual); the Linux verification on the CEO's laptop; and the renderer's path-tracing quality work.
