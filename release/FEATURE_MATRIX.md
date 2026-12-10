# Project Metropolis - feature matrix (honest status)

Status words: **Done** = implemented and exercised by running it; **Partial** = works with stated gaps; **Not done** = absent. "Verified" says how.

| Feature | Status | Verified by |
| --- | --- | --- |
| Road network, lanes, junction connectors, signals | Done | ctest `city` (15 suites) |
| Traffic (IDM car following, lane changes, parking, yielding) | Done | ctest `city`, 4-minute sim stress test, live in engine |
| Pedestrians (sidewalks, crossings, waiting, umbrellas in rain) | Done | ctest, live in engine |
| Deterministic sim + replay-style save/load | Done | ctest `city_integration` (state hash equal on replay). Not a mid-run snapshot |
| Procedural urban geometry (roads, buildings with trim, trees, lamps, parks, beach, water, curved roads) | Done | ctest + screenshots |
| Project Metropolis district (26 nodes / 41 roads, 212 buildings, ~723k triangles) | Done | engine run |
| Engine hookup (meshes, agents, signals, physics colliders, env time/weather) | Done | `MAGE_Runtime --city`, screenshots, benchmark |
| Vehicle models (greenhouse, windows, wheel arches, lights, 16 looks) | Done (procedural, low-poly) | `--city-lineup` screenshot |
| Real local lights (streetlamps, headlights, brake lights, signals, lit windows) | Done on the **Vulkan display path only** (GL path ignores them) | night screenshots |
| Day / sunset / night / rain, wet roads | Done | `screenshots/engine_final_day|sunset|night|rain.png` on the current build |
| Bloom and ambient occlusion | Done on Vulkan only | same captures; `--city-no-post` turns them off |
| Road markings (lines, crosswalks, stop lines, lane arrows), park planting | Done | `engine_final_junction.png`, `engine_final_park.png` |
| Player on foot + drivable car, traffic reacts to player | Done / Partial | headless tests for the reaction; autowalk enter-car run is timing dependent |
| Camera: third person, showcase paths, camera collision on foot | Done | screenshots. Car chase camera has no collision |
| Menu, Cinematic Showcase, Benchmark | Done | run |
| City Editor (validated model + in-engine window, live rebuild) | Done; panel widgets not driven automatically | model tests; `--city-edit-test`; viewport mouse picking/drag/split/delete through a synthetic pointer (ctest `city_editor_mouse`) |
| Vulkan display path | Done (renderer session) | GL vs Vulkan captures within 1/255 mean difference |
| Path tracer with the city | Runs in the city; toggled with raster for an hour in the integrated soak without a crash. 1080p path traced on the fixed benchmark route measured 41.9-59.1 FPS display / 40-55 traced FPS on 2026-12-08 (4070 Ti SUPER); a 2026-12-09 re-run showing 63-75 traced FPS could not be reproduced and is unverified until re-measured with the machine state logged; 60 traced FPS is not demonstrated; image quality below acceptance (docs/M3_TRACKER.md) | `docs/m3/city_soak_integrated.csv`, `BENCHMARK_REPORT.md` |
| One-click launchers | Windows done; Linux script exercised only in a software-rendered container (Vulkan failed, OpenGL fallback worked) | Windows run exit 0 on the final main build; Docker test `tools/docker/test-launcher.sh` |
| 60-minute soak | Done twice. Integrated soak (gameplay trial, 3621 s): no crash, heap flat, private +64 MB over the hour on a mode-dependent sawtooth, 43 stalls over 50 ms (cause of one 60 s cluster unproven) | `docs/m3/city_soak_integrated.csv`, `docs/m3/city_soak_60min.csv` |
| Gameplay layer (characters, vehicle entry/exit, AI<->player ownership, cameras, interactions) | **In main since the merge `aabe45d`** (CEO-authorized 2026-12-10). Verified automatically on the integrated tree: Release 24/24 and Debug 24/24, `--city-gameplay-check` and on-foot checks in Metropolis. Feel, camera and gamepad not judged by a human | `docs/M3_GAMEPLAY_MERGE_TRIAL.md`, `docs/MILESTONE3_REPORT.md` |
| Real-time cinematic (86 s) | Done (screen recording of the live showcase) | `release/video/` |
| Audio from city events (engines, braking, tyres dry/wet, horns, footsteps by surface, traffic bed, downtown reverb, occlusion, virtualization) | Done, **not listened to** | ctest `city_audio` (offline render); samples and checklist in `docs/m3/city_audio/` |
| Pedestrian rigged animation, ragdoll, vehicle damage | In main since `aabe45d`: nearest 28 pedestrians within 40 m are rigged and skinned (one shared mannequin); ragdoll recovery tested; damage is cosmetic (darker bodywork, smoke) | `docs/M3_GAMEPLAY_MERGE_TRIAL.md` |
| Geometry LOD / streaming | Partial: distance-based visibility LOD for small static detail; agents stream by distance; static meshes stay resident | `--city-no-lod` to compare |
| Textures | Done: original procedural base-colour + normal textures (asphalt, paving, brick, render, wood, sand). No baked lighting, no authored art | screenshots |
| Linux | Partial: builds, 5 city suites pass, launcher runs via OpenGL fallback (software GL container); no real GPU | `tools/docker/test-launcher.sh` |
| macOS | Not verified | - |
