# Milestone 2.1 - Technical closure report

Status vocabulary: **Verified** = resolved and runtime verified; **Awaiting human** = resolved, needs a human check;
**Partial** = partly resolved; **Blocked/Not done** = not started or not achievable in this milestone.

## Closure matrix

| # | M2 limitation / item | Status | Evidence / remaining |
| --- | --- | --- | --- |
| 1 | Early soak growth unproven | Partial | 30 and 60 minute soaks (`build/soak30.csv`, `build/soak60.csv`): heap live memory flat (124.8 -> 125.3 MB over 60 min), heap committed flat after 10 min (151 MB), 360,021 audio callbacks 0 late, 30,000 sector loads. Process private memory rises 1246 -> 1327 MB, almost all in the first 50 min, then flat (3000 s 1326.7, 3600 s 1326.2). No leak located in engine code; the residual is allocator / driver / .NET heap warm-up. Not proven by a driver-level allocation tracker, so "no leak" rests on saturation evidence only. |
| 2 | Repeated init/shutdown | Verified | `--init-shutdown 10`: private memory flat, heap +50 KB per cycle. |
| 3 | Audio quality (HRTF, spatial) | Awaiting human | 53 objective signal checks pass (separation, impulse, curves, clipping, directions); 15 WAVs and `docs/AUDIO_LISTENING_TEST.md` for a person to listen. Nobody has listened. The HRTF remains parametric (no SOFA). |
| 4 | Path-traced water thin-walled | Verified (viewed) / Partial | Real dielectric with Fresnel, refraction, TIR, absorption, scattering, underwater sun. Viewed above and below the pond. No automated image test, no caustics, noisy underwater at low spp, no fine ripples in PT. |
| 5 | Grass not traced; no tree sway | Verified (viewed) | Grass, trees, bushes traced as instances; sway through per-instance shear without BLAS rebuild; grass capped at 30000 instances and thinned by distance. |
| 6 | Raster single light, street lamps light nothing | **Not done** | Clustered dynamic lights, local shadows not started. |
| 7 | No anti-aliasing in raster | **Not done** | TAA / FXAA not started. |
| 8 | Native Vulkan raster renderer, remove OpenGL | **Not done** | Multi-week rewrite; the raster path is still OpenGL 4.6 and the path tracer still reads back into a GL texture. |
| 9 | Surface field resolution (2 m cells) | Not done | Unchanged, documented in `ENVIRONMENT.md`. |
| 10 | Dormant chunks ignore weather volumes | Not done | Unchanged, documented. |
| 11 | Environment panel untested | Partial | Actions layer `src/tools/EnvironmentActions.*` with 72 automated checks (clamping, invalid input, save/load). Widget wiring itself is not automated; the `--open-env-panel` run did not crash but the panel was not captured. |
| 12 | Linux untested | Verified | Ubuntu 24.04 / gcc image in `tools/docker`: build, 7/7 ctest suites, Xvfb + llvmpipe runtime smoke ("runtime smoke: OK"), after the final code. Found and fixed two real portability bugs. |
| 13 | macOS untested | Partial | No Mac available: not built or run. `VulkanContext` now detects missing extensions, enumerates portability devices under `__APPLE__` and logs why a device is rejected. Unverified on hardware. |
| 14 | Unviewed effects | Partial | Rain, snow, fog, lightning, water, sparks, vegetation viewed in both renderers and several defects fixed (underwater black band, ballooning sparks, hidden river). Not visually confirmed: snow accumulation, light shafts. PT lamp bloom at night is large. |
| 15 | Stress demo | Verified (ran) | `assets/demo/environment/stress.json`, `--flythrough --stream-test`; numbers below. Raster lamps/headlights do not light anything because item 6 is not done. |
| 16 | Release + Debug regression | Verified | ctest 7/7 pass in Release (24 s) after the last build; Debug passed earlier (174 s) before the final sway / VulkanContext commit and was not re-run after it. |

## Benchmarks (Release, `--no-vsync`, 30 s after 3 s warm-up, `docs/M2_1_BENCHMARKS.csv`)

| Scenario | Avg FPS | p99 ms | 1% low FPS | Notes |
| --- | --- | --- | --- | --- |
| Raster 2560x1440 baseline (env demo) | 360 | 3.4 | 263 | M2 measured 505; target 120 |
| Path traced 1920x1080 baseline | 398 displayed, 161 traced | 3.8 | 239 | M2 measured 180 traced; target 60; GPU 6.4 ms |
| Raster 1440p stress | 306 | 6.0 | 139 | |
| Path traced 1080p stress | 228 displayed | 18.3 | 50 | traced FPS was recorded as 0 (measurement gap); GPU 4.1 ms |

Targets are met, but both baselines are below the old M2 numbers (raster -29%, traced -10%). Not investigated: M2.1 added
audio and C# scripts to the run, and the old runs may have been configured differently, so the comparison is not
like-for-like. Light and vegetation cost breakdowns were not measured (no light work exists; vegetation cost was not isolated).
Interim runs with vsync on were capped at 144 FPS and are not used.

## Known gaps to carry forward
1. Vulkan raster renderer, dynamic lights + shadows, TAA, OpenGL removal (items 6-8).
2. Human listening of the audio captures.
3. macOS hardware run; Debug re-run of the last commits.
4. PT stress traced-FPS metric; fixed regression analysis vs M2 numbers.
5. C# probe logs `check failed: pond sample` at ~11 s in the demo soak; not investigated.
