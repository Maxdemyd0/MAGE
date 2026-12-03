# MAGE Milestone 2 - Environmental Immersion and 3.5D Simulation: report

Prepared for Workflow Director review. Date: 2026-12-02. Branch: `main` (committed, not pushed).

## 1. Executive summary

MAGE now simulates an environment that changes over time and that the other systems respond to:

* A world clock drives the sun, moon, stars, sky colour, exposure and temperature.
* Weather blends between presets, varies by region and produces lightning with correctly delayed thunder.
* A persistent surface field gets wet, forms puddles, dries in sun and wind, and collects and melts snow.
* Lakes rise with rain, carry waves and float objects by their real density.
* GPU-instanced vegetation bends in the wind and gets trunk collision.
* GPU particles provide rain, snow, splashes, smoke, mist and sparks.
* A new spatial audio engine provides binaural HRTF, occlusion through walls, reverb zones and voice virtualization. Weather, surfaces, water and vehicles drive it.

Both renderers show the weather: the OpenGL raster path and the Vulkan hardware path tracer. Everything is available from C# and configurable in an editor panel and JSON files.

Every phase from A to L is implemented; none is blocked. The integrated demonstration (`--env-demo --autoplay`) runs the requested 11-step scenario and logs measured interactions. Examples:

* Tire grip drops from ×1.00 to ×0.75 on wet asphalt (×0.73 in the storm).
* Puddles reach 3.0 mm, then dry out by the evening.
* Inside the shop, the rain bed is heard at 0.35 of its outdoor level.
* Thunder follows each flash.

All 6 test suites pass in Release and Debug. Performance on the reference machine:

* Raster: 505 FPS at 2560×1440 in the full demo.
* Path traced: 180 traced FPS at 1920×1080, with 5.1 ms of GPU time per frame.

What automated tests cannot establish, and what I could not verify myself:

* Visual and acoustic quality. All audio ran on a silent null device or offline, so I never listened to it.
* Some features I did not view, listed in sections 6 and 9.

## 2. Implemented features and status

Status levels: **RV** = runtime verified, meaning observed in a real run, logged or in a screenshot. **AT** = automatically tested. **I** = implemented but neither tested nor observed. Several features carry both RV and AT.

| Area | Feature | Status | Evidence / note |
| --- | --- | --- | --- |
| **A** | Build, tests, baseline | RV | Clean Release and Debug builds; all pre-existing suites pass; baseline in section 7 |
| **B playback** | Mono / stereo assets | AT (mono), I (stereo) | Stereo files are downmixed to mono for 3D voices; no stereo asset was tested |
| | Uncompressed / compressed | AT (WAV), I (MP3/FLAC/OGG) | Decoders come from miniaudio; no encoder was available to make test files |
| | Streaming large files | AT | A 30 s WAV streams from disk; playback time advances correctly |
| | Sample-accurate loops, loop regions | AT | 1 kHz loop seam has no step larger than the sine slope; loop region respected |
| | Pitch / speed | AT | Pitch 2 plays at double speed |
| | Buses, mixing, master volume | AT | Bus mute silences output; seven buses plus master |
| | Voice priority and virtualization | AT, RV | Budget, priority and resume at the virtual cursor tested; soak shows virtualizations and bounded voices |
| | Asynchronous loading | AT | Streamed file loaded with the async flag |
| **B 3D** | Positional emitters, listener orientation | AT | Right-side source is louder in the right ear; frontal source is balanced |
| | HRTF binaural | AT (cues and levels) | Brown-Duda parametric model; Woodworth delay tested to 2 µs; perceptual quality not judged |
| | Attenuation curves | AT | Inverse, linear, exponential and custom; rendered level ratio matches |
| | Directional cones | AT | Gain and low-pass by angle |
| | Doppler | AT | Approaching source plays 343/(343-40) faster |
| | Stereo and multichannel output | AT | 5.1 offline render: right speaker gets the energy, LFE stays silent, centre carries front sources |
| | Smooth spatial transitions | I | Per-block parameter ramps; no click test except the loop seam |
| **B acoustics** | Geometry occlusion | AT (mixer), I (raycasts) | Physics raycasts weighted by material transmission, plus diffraction paths; only the mixer side is tested, with a stub |
| | Material absorption | I | Occlusion low-pass and `auto` zone reverb come from material absorption |
| | Indoor / outdoor | RV | Demo inside the shop: zone `Shop`, indoor true, rain bed heard at 0.35 versus 1.00 outside |
| | Reverb zones, smooth transitions | AT, RV | Zone weight blends at the edges (tested); street and shop zones in the demo |
| | Reflection / transmission approximations | I | Freeverb per zone, per-wall transmission, paths around obstacles |
| | Ambience emitters | RV | Birds by day (0.44), crickets at night (0.32), city bed, water lapping |
| **B integration** | ECS source / listener components | RV | Radio `AudioSourceComponent` from a sector file; listener on the player |
| | C# audio interface | RV | `EnvironmentProbe` plays and moves a looping emitter (19/19 checks) |
| | Editor audio configuration | RV (renders) | Panel section seen in an editor screenshot; individual controls not clicked |
| | Spatial audio debug view | I | F9 and the panel checkbox draw emitters and zones; not viewed |
| | Material footsteps | RV | Footstep counters rise while walking; sets chosen by material, puddle and snow |
| | Vehicle engine and tire audio | RV (runs), I (sound) | Emitters update from rpm, slip and road wetness; not listened to |
| | Weather audio | RV | Rain and wind bed levels follow the weather in the logs |
| | Safe create / destroy during streaming | RV | Demo soak: 500 sector loads, emitter count back to baseline, no errors |
| | Audio off the render / simulation thread | RV | Mixing runs on the audio thread: 0 late callbacks of 30,019; 0.31 ms average per 10 ms period |
| **C** | Clock, speed, day/night | AT, RV | Frame-rate independence, rollover and pause tested; the demo runs noon to night |
| | Sun and moon | AT (sun), I (moon) | Solar elevations tested within 1–2.5°; moon follows its phase |
| | Atmospheric scattering, sky transitions | RV | Raster single-scattering sky and path-traced atmosphere LUTs, seen in screenshots |
| | Stars, night sky | RV (raster) | Faint stars in the night screenshot |
| | Dynamic exposure | RV | Raster auto-exposure tracks time of day (tested night > day × 3); path tracer has its own auto-exposure |
| | Volumetric fog, light shafts | I | Ray-marched in-scattering with shadow-map visibility; shafts not specifically observed |
| | Local fog volumes | AT (density), I (render) | Pond mist volume present in the demo; not inspected |
| | Automatic lighting transitions | RV | Sun, moon, ambient and sky follow the clock and clouds |
| | C# / editor exposure | RV | `WorldClock`, `Weather`; panel Time and Weather sections |
| **D** | Clear / cloudy / overcast / rain / snow / fog / thunderstorm / wind | AT, RV | Presets, transitions and volumes tested; rain, storm and snow screenshots |
| | Intensity, smooth transitions, weather volumes | AT | Monotonic transitions; interruption continues from the current blend; one change per frame never jumps |
| | Wetness, puddles, evaporation | AT, RV | Wet 1.00 and 3.0 mm puddles after rain; dry by the evening |
| | Snow accumulation and melting | AT, RV (accumulation) | Tested accumulate-then-thaw; snowfall and white streets in a screenshot |
| | Wet material appearance | RV | Raster and path-traced screenshots: darker, glossy, puddle ripples, lamp reflections |
| | Weather visibility | AT | Rain visibility 1–5 km; fog shorter |
| | Lightning light, thunder delay | RV | Flash up to 0.89, 50 strikes; thunder scheduled distance / 343 m/s later (sample-accurate delay tested) |
| | Friction changes | AT, RV | Dry 1.0 > wet > puddle; snow and ice lower; demo tire grip ×0.75 |
| | Wind on vegetation and particles | RV | Slanted rain, bending trees (magnitude corrected after the first run) |
| **E** | Lakes / rivers / ocean | RV (lake), I (river, ocean) | River flow and ocean wave spectrum implemented; only the demo pond was run |
| | Waves, normals, reflection, refraction, Fresnel, absorption, foam | I (render), AT (wave math) | Raster SSR, refraction, depth absorption and foam; path-traced dielectric surface; pond not inspected closely |
| | Underwater rendering and audio filter | I (render), AT (master low-pass) | Underwater fog and inverted surface; 520 Hz master low-pass; not viewed in a run |
| | Splashes, ripples | I | Entry bursts and sound; rain ripples on water |
| | Buoyancy | AT | 500 kg/m³ crate floats half submerged; steel sinks to the bottom |
| | Entry / exit detection | AT | Body and character events |
| | Rain-fed water level | AT | Rises up to `maxRise` in heavy rain and falls in dry weather |
| **F** | GPU-instanced grass, bushes, trees | RV | Screenshots |
| | Placement | AT | Only on vegetation surfaces; deterministic; tree density in range |
| | Distance LOD, culling | I | Grass thinning, low-detail canopy beyond 110 m, cluster frustum and distance culling |
| | Wind animation | RV | Rain and storm screenshots |
| | Collision | AT, RV | Trunk bodies created and removed with chunks; an orphaned-body bug was found and fixed by the demo soak |
| | Weather-dependent vegetation | I | Wet darkening and snow tint in the vegetation shader |
| | GPU particles: rain and snow | RV | Screenshots |
| | Dust, smoke, mist, sparks, splashes; emitters, wind, gravity, collision | I | Chimney smoke, pond mist and fountain spray are in the demo but not inspected; collision against field heights |
| **G** | Environmental state: temperature, humidity, wind, wetness, snow, water level, visibility, surface temperature, acoustic environment | AT | Section 4 matrix |
| | Persistence across sector unload and reload | AT, RV | Geometry removed and recreated keeps its water; demo soak |
| | Spatial partitioning, regional simulation, LOD, update frequencies, parallel updates | AT | 2 m cells in 32 m chunks; near and far rates; dormant catch-up tested; up to 4 workers |
| **H** | Editor panel (time, weather, atmosphere, water, vegetation, sounds, zones, volumes, particles, materials, debug, statistics) | RV (renders) | Editor screenshot shows the panel with live statistics; controls not exercised one by one |
| | JSON serialization, no native recompilation | AT | Full config round trip is byte-identical; state save and load tested |
| **I** | Raster environment path | RV | |
| | Path-traced weather materials, overcast sky, lightning, trees, animated water | RV (weather, trees), I (water) | Wet path-traced street screenshot; traced pond not inspected |
| | Acceleration structure updates for dynamic water | I | The water grid is submitted as skinned geometry, so its BLAS rebuilds at 20 Hz |
| | Temporal accumulation during changes | RV | Weather inputs quantized; the light moves in 0.05° steps |
| | Documented fallbacks | done | docs/ENVIRONMENT.md, Rendering table |
| **J** | Demonstration scene and scenario | RV | Section 6 |
| **K** | Optimization, quality levels | RV | Section 7; four quality presets |
| **L** | Tests | AT | Section 5 |

Nothing is classified **Blocked** or **Not implemented**.

## 3. Architecture changes

New modules:

* `src/environment/`: simulation, configuration and persistence, water physics, environment audio.
* `src/audio/`: the spatial `AudioEngine` rewrite on miniaudio's node graph and the procedural `SoundBank`.
* `src/core/JobSystem`: a fork/join worker pool.
* `src/core/EngineEnvironment.cpp`: engine glue.
* `src/renderer/RendererEnvironment.cpp` and `EnvironmentShaders.h`: the HDR raster path.
* `src/renderer/EnvironmentRender.h`: per-frame renderer input.
* `src/tools/EnvironmentPanel`, `src/scene/EnvironmentDemo`, and the generator `tools/make_environment_demo.py`.

Changed modules:

* `PhysicsWorld`: multi-consumer static changes, box queries, density-correct buoyancy, body volume and user data, per-wheel surface friction through Jolt's tire-impulse callback, wheel state.
* `Renderer`: split into passes; the environment path; the PBR shader gains weather and HDR output.
* `PathTracer`: surface-field storage buffer at binding 26; weather fields in the UBO; overcast sky and lightning; weather on materials.
* `SectorStreamer`: entity `surface` and `sound`, sector `environment` block.
* `ECS`: `SurfaceComponent`, `AudioSourceComponent`, `AudioListenerComponent`, `ParticleEmitterComponent`; footstep and water fields on characters.
* C# interop: version 5 → 6, 15 new native functions; `WorldClock`, `Weather`, `Audio`, `SoundEmitter`; `Entity.SetSurface`, `AttachSound`, `MakeAudioListener`.
* `Engine`: environment, water physics, environment audio, tree bodies, listener, footsteps and vehicle audio. Automated (`--background`) runs now render off screen into a hidden window.

Behaviour kept for compatibility:

* The v1 `AudioEngine::Play / Stop / Update` and C# `Audio.Play / Stop`.
* `--no-environment` returns to the previous renderer path.
* Sector files without the new fields still load.

The raster renderer remains OpenGL and the path tracer Vulkan, exactly as before. The milestone's "preserve Vulkan" requirement is met by the path tracer. Moving the raster renderer to Vulkan was out of scope and was not attempted.

No new third-party dependencies. miniaudio, stb_vorbis, Jolt, GLM and nlohmann/json were already used.

## 4. Environmental interaction matrix

| Cause → | Effect | Where |
| --- | --- | --- |
| Clock | sun and moon position, sky colour, stars, exposure, air temperature, birds by day, crickets by night | Environment, raster sky, path-tracer sun, EnvironmentAudio |
| Clouds | sun strength (raster and path tracer), overcast sky, temperature range, evaporation (less sun) | Environment, renderers |
| Rain | surface water: wetness, puddles, rising water levels; wet materials; rain bed audio; ripples on puddles and water; visibility; particles | Field, renderers, audio |
| Temperature | rain or snow; snow settling, melting, ice grip; evaporation rate | Field |
| Sun and temperature | evaporation, snow melt, surface heating | Field |
| Wind | gusts; vegetation sway; precipitation and particle drift; waves; wind audio; evaporation | Renderer, particles, water, audio, field |
| Wetness, puddles, snow | material appearance (raster and path tracer), tire grip per wheel, shoe grip, footstep sets, tire hiss, spray | Physics callback, engine, audio, particles |
| Water bodies | buoyancy, wading speed, splash audio and particles, underwater rendering and muffled mix, lapping audio | WaterPhysics, engine, renderer, audio |
| Buildings (collision) | shelter from rain and snow (field top height), sound occlusion and transmission, indoor zones, `auto` reverb | Field, audio |
| Lightning | flash in sky, clouds and ambient; thunder after distance / 343 m/s | Environment, renderers, audio |
| Sector streaming | adds and removes water, vegetation, zones, sounds, fog and particles; the field keeps its state | Engine |

## 5. Automated test results

`ctest` (headless), Release and Debug:

| Suite | Result | Notes |
| --- | --- | --- |
| import | pass | pre-existing |
| animation | pass | pre-existing |
| character | pass | pre-existing |
| navigation | pass | pre-existing (137 checks) |
| **audio** (new) | pass, 95 checks | Attenuation, cones, Doppler, binaural cues, presets; offline-rendered spatial levels, distance law, occlusion, master low-pass, bus mute; loop seams, loop regions, pitch, delayed start, Doppler time, one-shot cleanup; virtualization (budget, resume, priority, inaudible); 400 create/destroy cycles; zones and edge blend; streaming a 30 s file; 5.1 panning; sound bank levels |
| **environment** (new) | pass, 124 checks | Solar positions, sunset reddening, clock rollover, frame-rate independence, pause; render settings day versus night; weather transitions and interruption, volumes, fog volumes, lightning rate; friction ordering; rain, puddles, shelter, roof; evaporation; save and restore; dormant catch-up; snow and thaw; config JSON round trip; waves, buoyancy, entry and exit; rain-fed water level; vegetation placement, determinism and tree bodies; sector unload and reload; 30-day accelerated run with automatic weather; rapid weather changes; update cost |

Release: 15.9 s in total. Debug: 177.7 s, of which the environment suite takes 172 s because of the 30-day run.

C# integration runs as a runtime check rather than a ctest suite, because it needs the .NET host and a scene. The `EnvironmentProbe` script passed 19/19 checks in every autoplay run after the pond check moved past sector streaming.

## 6. Runtime validation results

**Demo autoplay** (`--env-demo --autoplay`, 2560×1440 raster, logged by `EnvironmentDemo::Measure`):

| Step | Time | Weather | Under player | Puddle | Grip | Car | Audio zone / indoor | Rain bed / heard | Birds / crickets | Thunder |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Dry street | 12:04 | clear | asphalt, wet 0.00 | 0.0 | ×1.00 | – | Avenue / no | 0.00 / 0.00 | 0.44 / 0 | 0 |
| Wet street | 13:07 | rain | asphalt, wet 1.00 | 3.0 mm | ×0.72 | tires ×0.75 | Avenue / no | 1.00 / 1.00 | 0.01 / 0 | 0 |
| Driving | 13:13 | rain | asphalt, wet 1.00 | 0.4 | ×0.75 | 56 km/h, tires ×0.75 | Avenue / no | 1.00 / 1.00 | 0 / 0 | 0 |
| Outside the shop | 13:23 | thunderstorm | concrete, wet 1.00 | 0.6 | ×0.80 | tires ×0.73 | Avenue / no | 1.00 / 1.00 | 0 / 0 | 21 |
| Inside the shop | 13:28 | thunderstorm | under the roof, dry | 0 | ×1.00 | – | **Shop / yes** | 1.00 / **0.35** | 0 / 0 | 36 |
| After the rain | 13:39 | clear | wet 0.93 | 0 | ×0.81 | – | – | 0 / 0 | 0.43 / 0 | 50 |
| Evening | 17:39 | clear | asphalt, dry | 0 | ×1.00 | – | Avenue / no | 0 / 0 | 0.45 / 0 | 50 |
| Night | 22:54 (sun -25°) | clear | asphalt, dry | 0 | ×1.00 | – | Avenue / no | 0 / 0 | 0 / **0.32** | 50 |

* The 50 strikes came from the storm's Poisson process plus one forced strike. Thunder for the forced strike 990 m away was scheduled 2.9 s after its flash.
* Screenshots of the same steps exist for both renderers: wet street, rain ripples, wind, snow, the shop interior, night (raster and path traced), and the editor.
* The rain ran with time sped up 240×, so the wetness and puddle values reflect about an hour of game time.

**Other runs:**

* **Soak, procedural city** (`--stream-test`, 300 s): 2,500 sector loads and 2,475 unloads; entities and bodies alternate between the same two values; field chunks stay bounded (dry far chunks are evicted); 0 of 30,019 audio callbacks ran late.
* **Soak, demo world** (60 s): 500 sector loads; sounds, zones, water and vegetation are added and removed with their sectors; 0 errors. This run found orphaned tree-trunk bodies (107 left behind 1 km away), which is now fixed: 0 trunks remain away from the trees.
* **Debug runtime** (raster and path traced, rain and storm): no OpenGL errors (one driver recompilation note) and no path-tracer errors. Vulkan validation layers were not installed.
* **Snow**: snowfall particles, streets and sidewalks whitening, partial cover on grass.

**Not verified:**

* Audible quality. Every run used the null or offline audio output.
* Underwater view, river and ocean bodies, smoke, sparks and mist particles, light shafts.
* Vegetation LOD transitions, and the editor panel's controls one by one.
* Linux and macOS.

## 7. CPU and GPU benchmarks

Reference machine:

* AMD Ryzen 7 7800X3D (16 threads), 32 GB RAM.
* NVIDIA RTX 4070 Ti SUPER, driver 617.42, used for both renderers. An RTX 3060 is present but unused.
* Windows 11, MSVC 14.51, Release build.
* Measured with vsync off, rendering off screen into a hidden window. The path tracer presents its newest finished frame, so presented FPS is higher than traced FPS.

| Scene | Mode | Resolution | Before M2 | After M2 |
| --- | --- | --- | --- | --- |
| Testbed city, `--autodrive` | Raster | 1600×900 | 1661 FPS | 815 FPS (1.22 ms frame) |
| Testbed city, `--autodrive` | Path traced | 1600×900 | 281 traced FPS, 3.58 ms GPU | 240 traced FPS, 3.94 ms GPU |
| Environment demo, full autoplay | Raster | **2560×1440** | – | **505 FPS** (1.97 ms frame, peak 2.03 ms) |
| Environment demo, full autoplay | Path traced | **1920×1080** | – | **180 traced FPS**, 5.12 ms GPU, 9.9 ms latency; 327 presented FPS |

The targets were 120 FPS raster at 1440p and 60 FPS path traced at 1080p; both are met with a large margin on this content. The scenes are simple: boxes, low-poly vegetation, and a few hundred instances. These numbers should not be extrapolated to dense content.

CPU costs per frame or callback:

| Cost | Value |
| --- | --- |
| Environment update | 0.04–0.08 ms average, 0.3–0.7 ms peak (chunk sampling) |
| Environment suite benchmark (High quality, ~145 chunks) | 0.074 ms average |
| Audio mix (audio thread) | 0.09–0.31 ms average per 10 ms callback, 1.23 ms peak; 0 late |
| Water physics | 0.001 ms per fixed step |
| Environment render submit | under 0.01 ms (CPU) |

## 8. RAM and VRAM

* Private memory comes from the OS (Process.PrivateMemorySize64, or GetProcessMemoryInfo in the soak log).
* VRAM is the total used on GPU 0 from nvidia-smi. Idle was 2,038–2,058 MB in these sessions.

| Run | Private memory | VRAM peak (idle → peak) |
| --- | --- | --- |
| Testbed raster, before | 233 MB | – |
| Testbed raster, after | 323 MB (+90 MB: sound bank, field, particle and instance buffers) | 2,062 → 2,245 MB |
| Testbed path traced, before | 1.14 GB | 2,356 → 3,057 MB |
| Testbed path traced, after | 1.21 GB | 2,058 → 2,856 MB |
| Demo raster 1440p, 114 s | 570–605 MB, flat | 2,038 → 2,426 MB (≈ +390 MB) |
| Demo path traced 1080p, 114 s | 1.23–1.26 GB, flat | 2,038 → 3,185 MB (≈ +1.15 GB) |
| Soak, city, 300 s | 328 → 344 MB | – |

In the city soak, private memory grew by 8 MB, then 5 MB, then 3 MB per 100 s. The slowing growth is consistent with allocator warm-up, but I have not proven the absence of a slow leak. A longer soak, of 30 minutes or more, is recommended.

## 9. Known limitations and unresolved defects

See docs/ENVIRONMENT.md, Known limitations, for the full list. The main points:

* **Raster lighting**: one directional light only, so lamps don't light anything in raster mode. No anti-aliasing on the environment path. Fog volumes, precipitation and particles appear in path-traced frames only as a raster overlay.
* **Path-traced water and vegetation**: water is a thin-walled dielectric, with no refraction bending or depth absorption. Grass is not traced; traced trees don't sway.
* **Surface field**: wetness resolution is one 2 m cell, top surface only. Dormant chunks catch up from the global weather history, so regional weather volumes are ignored for them.
* **Audio**:
  * The HRTF is parametric; SOFA files are not supported.
  * Compressed formats and stereo assets are untested.
  * Occlusion depends on the collision geometry.
  * Only one listener.
* **Platforms**: Linux and macOS were not built or run. On OpenGL 4.1 (macOS), GPU particles are disabled.
* **Unresolved**: no open defects are known. Two defects found during validation were fixed:
  * Orphaned tree-trunk bodies.
  * The demo's start state overrode the weather and time options on the command line.
* **Process**: early validation windows appeared on the desktop and were minimized, closed or sent Escape from outside while they ran, which skewed a few early runs. Automated runs now use a hidden window with off-screen rendering. Those early runs are not used in this report.

## 10. Changed files

62 files changed, about 13,100 insertions and 150 deletions since `212b839`, the last pre-milestone commit:

| Area | Files |
| --- | --- |
| `src/environment/` (new) | Environment.h/.cpp, EnvironmentConfig.cpp, WaterPhysics.h/.cpp, EnvironmentAudio.h/.cpp |
| `src/audio/` | AudioEngine.h/.cpp (rewrite), SoundBank.h/.cpp (new) |
| `src/renderer/` | Renderer.h/.cpp, RendererEnvironment.cpp, EnvironmentShaders.h, EnvironmentRender.h, GL.h, Shader.h/.cpp |
| `src/raytracing/` | PathTracer.h/.cpp |
| `shaders/` | common.glsl, pathtrace.comp, atmosphere.glsl |
| `src/core/` | Engine.h/.cpp, EngineEnvironment.cpp (new), ECS.h, JobSystem.h/.cpp (new), Window.h/.cpp |
| `src/physics/` | PhysicsWorld.h/.cpp |
| `src/streaming/`, `src/scripting/` | SectorStreamer.h/.cpp, InteropTypes.h, ScriptHost.cpp |
| `src/scene/`, `src/tools/`, `src/editor/`, `src/main.cpp` | Testbed, EnvironmentDemo (new), EnvironmentPanel (new), EditorMain, runtime options |
| `scripting/` | Mage.Core: InternalCalls.cs, Entity.cs, Assets.cs, World.cs (new); GameScripts/EnvironmentProbe.cs (new) |
| `tests/` | AudioTests.cpp, EnvironmentTests.cpp (new) |
| Assets and tools | assets/demo/environment/ (generated), tools/make_environment_demo.py |
| Docs and build | docs/ENVIRONMENT.md, docs/MILESTONE2_REPORT.md, README.md, CMakeLists.txt |

## 11. Commits (on `main`, not pushed)

| Commit | Summary |
| --- | --- |
| `7a8e6fc` | Spatial audio engine and environment simulation core |
| `f6391a5` | Engine, raster renderer and path tracer integration |
| `9d40dfd` | Demonstration, C# environment and audio API, authoring panel |
| `a1e5f5a` | Soak test, more tests, wave timing, docs |
| `d032274` | Fix orphaned tree bodies and demo weather options |
| (this report) | Milestone report |

## 12. Demonstration instructions

```powershell
cmake --build build --config Release --parallel
./build/bin/Release/MAGE_Runtime.exe --env-demo
./build/bin/Release/MAGE_Runtime.exe --env-demo --autoplay --screenshot demo.bmp
./build/bin/Release/MAGE_Runtime.exe --env-demo --weather snow --time 8 --time-scale 900
./build/bin/Release/MAGE_Runtime.exe --stream-test --quit-after 300
./build/bin/Release/MAGE_Editor.exe
```

* The first `--env-demo` command plays interactively; add `--raster` for the raster renderer, or press F3 to switch while running.
* `--autoplay` runs the scripted scenario of about 2 minutes, with logs and a screenshot per step.
* The editor's environment panel is under Window > Environment.

Keys in the demo:

| Key | Action |
| --- | --- |
| F5 | Next weather |
| F6 | +2 hours |
| F7 | Time speed |
| F8 | Lightning |
| F9 | Audio debug |
| F10 | Surface debug |
| F11 | Environment panel |
| F | Enter or leave the car |
| WASD | Walk |

A step-by-step manual verification procedure for visual and acoustic quality, best done with headphones, is in docs/ENVIRONMENT.md under Manual verification.

## 13. Recommended next milestone

1. **Lighting completeness for raster**: clustered point and spot lights (street lamps, headlights, interiors), so that nights look right without path tracing. Also temporal anti-aliasing or MSAA resolve on the HDR path.
2. **Traffic and city life on top of the environment**: lane graph and traffic AI that respond to wet roads (braking distance) and to night (headlights). The engine already has pedestrians.
3. **Perceptual validation pass**:
   * Human listening tests of the HRTF and occlusion, with optional SOFA HRTF loading.
   * Compressed-asset and stereo tests.
   * A long soak to settle the memory-growth question.
   * A Linux CI build.
4. **Content pipeline for terrain**: heightfield terrain with material splats feeding the surface field, wider than box sectors.
