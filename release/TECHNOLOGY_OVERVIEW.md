# MAGE technology overview (investor summary, draft)

MAGE is a C++20 game engine with a native Vulkan raster path, an OpenGL path, a Vulkan path tracer, Jolt physics, a C# scripting host, skeletal animation, an environment system (time of day, weather) and an ImGui editor. **Project Metropolis** is the proof that these pieces work together on a game-scale scene.

## What Metropolis demonstrates
* **A living city simulated independently of rendering** (`src/city`): lane network, signals, IDM car-following, lane changes, parking, pedestrians that cross at signals and use umbrellas in rain. Deterministic and headlessly tested; costs ~0.07 ms per frame for ~100 vehicles and ~200 pedestrians (Release, sim + ECS sync + animation prep).
* **Procedural urban construction**: roads, junctions, kerbs, crosswalks, buildings with trim and storefronts, trees, lamps, parks, beach and water generated from a small JSON description (~735k triangles, ~2000 static entities, ~890 colliders).
* **Engine integration**: the same city runs through the engine's ECS, mesh library, physics and environment systems; vehicles and pedestrians are entities streamed in around the player.
* **Local lights**: lamps, headlights, brake lights, signals and lit windows as real lights on the Vulkan path.
* **Playable**: third person on foot and in a car, camera paths, showcase, benchmark and an in-engine editor with validated undo/redo.
* **Gameplay layer (merged into main, CEO-authorized)**: articulated characters, physical vehicles with entry / exit and AI-to-player vehicle ownership transfer, collision-aware cameras, physical interactions. Verified on a trial merge (see `docs/M3_GAMEPLAY_MERGE_TRIAL.md`).

## Engineering quality evidence
* **Measured performance** (RTX 4070 Ti SUPER, Windows, fixed benchmark route): 2560x1440 Vulkan raster about 160-170 FPS on the day scene (reproduced three times, three builds); 1080p path traced 40-55 traced FPS on 2026-12-08 (below the 60 FPS goal, not re-measured since). Later higher readings (327-341 FPS raster, 63-75 traced FPS) could not be reproduced and are not claimed. Details: `BENCHMARK_REPORT.md`.
* ctest: suite counts on main and on the gameplay trial, Debug and Release, are in `docs/MILESTONE3_REPORT.md` (Test results); 75k assertions in the city integration suite alone.
* Two 60-minute soaks with mode / weather / clock cycling and periodic full rebuilds (the second on the gameplay trial, with path-tracing switching, vehicle entry/exit and interactions): results in `BENCHMARK_REPORT.md`. They found and fixed a 335 MB-per-rebuild mesh leak and an audio emitter leak.
* Honest limits are listed in `LIMITATIONS.md`; capabilities that are missing are marked as such in `FEATURE_MATRIX.md`.
