# Project Metropolis - known limitations

1. **Art**: everything is procedural and low-poly, with generated tiling textures; no baked lighting and no hand-authored art. Looks like a stylised prototype, not shipped-game art. Some shop awnings look like floating slabs from some angles.
2. **Lights**: real local lights need the Vulkan display path; on OpenGL the lamps/headlights are emissive geometry only. Hard cap 256 lights per frame.
3. **Editor**: viewport mouse editing is tested with a synthetic pointer; the ImGui panel widgets and real-mouse feel were not tested.
4. **Physics**: AI agents are sim-driven; their kinematic bodies are teleported each frame, so hitting an AI car transfers no momentum. No ragdoll. Water has no collider (walking into the sea is possible). Kerbs are visual only.
5. **Audio**: driven by city events (engine, brake squeal, tyre layers, surface footsteps, traffic bed, rain/wind) and tested as signals (ctest city_audio, sample WAVs), but **never listened to** by engineering. No voices, no per-vehicle engine timbres, tyre noise only dry/wet.
6. **Pedestrians** on main use a 7-part articulated figure. On the integrated trial build (unmerged gameplay branch) the nearest 28 within 40 m use the rigged, skinned mannequin with walk/run/idle clips (one shared mannequin: no clothing or body variety); farther ones are articulated figures.
7. **Streaming**: distance-based visibility LOD and agent streaming only. Static meshes stay in memory for the session; not suited to a large city.
8. **Memory**: in the final 60-minute soak the CRT heap is flat (302.6 -> 305.3 MB) after the path-tracer cache leak fix; private memory still rises about 36 MB per hour (driver / Vulkan side suspected, unattributed). A 126-154 ms hitch occurs once per full city rebuild (main-thread, one frame). No claim of "no leak".
9. **Platforms**: only Windows was run on real hardware. On Linux the project builds in an Ubuntu 24.04 container, the headless city suites pass and the launcher falls back to OpenGL under software rendering; display/GPU tests and real-GPU Linux were not verified. macOS not attempted.
10. **Chase camera** in the car has no collision test.
11. **Autowalk** enter-car test is timing dependent after kinematic AI bodies were added; use `--city-in-car --autodrive` for driving captures.
12. GL screenshots are not bit-identical to Vulkan (0.3-1.0/255 mean difference; rain is random).
13. **Gameplay branch not merged**: articulated characters, vehicle entry/exit, AI/player vehicle ownership transfer, camera polish and physical interactions exist on `m3/gameplay`; a trial merge builds and passes the Debug and Release suites (counts in docs/MILESTONE3_REPORT.md) (`docs/M3_GAMEPLAY_MERGE_TRIAL.md`) but is awaiting CEO approval, so this package's screenshots, cinematic and soak are from main WITHOUT it.
14. **Path tracing with the city** runs (63-75 traced FPS on the fixed benchmark route on a 4070 Ti SUPER, not measured elsewhere or in interactive play) but image quality is below acceptance (soft dark patches, smeared wet reflections).
15. **Audio, gamepad and subjective quality** were not judged by engineering; see CEO_MANUAL_CHECKLIST.md.
16. **Post effects** (bloom, ambient occlusion) are Vulkan-only; ambient occlusion can still darken close edges.
17. **Showcase shot jumps** (`--city-start` into a shot boundary) can capture a washed-out frame while the environment adapts; normal playback fades through black and did not show it in the recording.
