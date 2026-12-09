# MAGE M3 gameplay report

The first sections record the standalone milestone at `f93a456`. The [production closure section](#production-closure-and-metropolis-integration) covers the current city integration.

## Ownership and baseline

Gameplay was developed on `m3/gameplay` in `D:/Main/Coding/MAGE-M3-Gameplay`, starting from `e9188fd`. The recent baseline history included the on-foot city follow camera in `581d7ce` and the optional Vulkan display path in `251e01b`. That baseline already had Jolt virtual characters, raycast vehicles, environment grip and vehicle audio, CPU skeletal skinning and clip crossfades, and an OpenGL runtime. It also contained the city’s Testbed-based player path. The gameplay branch owns `src/gameplay`, `src/animation`, `src/physics`, `src/scripting`, the managed APIs, and the gameplay proving ground. Changes to Engine, ECS, Camera, Input, CMake and the runtime entry point supply the integration hooks. Renderer, Vulkan, shader, city and Project Metropolis source files were outside the edit scope.

## Run the proving ground

From a configured Windows build, use the commands below.

```powershell
cmake --build build --config Release
./build/bin/Release/MAGE_Runtime.exe --gameplay-ground --gl --raster
```

WASD, arrows, or the left stick move. Shift or left-stick click sprints. Alt walks. Ctrl holds crouch and gamepad B toggles it. Space or A jumps. Right mouse or right stick orbits. V toggles cursor capture. Scroll adjusts camera distance. C or right-stick click toggles first person on foot. F or Y approaches and enters a nearby car or requests an exit while stopped. E or X picks up or drops an eligible crate. Hold G to overlay a wave on the upper body.

In a vehicle use W/S or the triggers for forward and reverse. An opposing input brakes first. A/D or left stick steers. Space or gamepad A applies the handbrake. The HUD displays speed, gear, suspension contact count and impact damage. The west side has slopes, stairs, a crouch tunnel and a moving platform. The east side has a blue low-grip skidpad alongside dry asphalt. Set `--weather rain` to also exercise the existing weather-based traction system.

Run the deterministic interaction scenario with `--gameplay-check --gl --raster --background --quit-after 35`. Add `--no-scripts` for the same scenario without CoreCLR.

## Native integration

- Use one `GameplayDriver` for a locally controlled character. Set its player entity, call `UpdateInput` once per frame and `FixedUpdate` before engine physics. `PlayerMovementTuning` controls base speeds and buffered jump window. `CharacterComponent` provides acceleration, deceleration, air control, turn rate, jump speed and crouch height. Step height, slope and push force apply when creating the capsule.
- Use `RequestVehicle` and `RequestExit` to initiate validation and transitions. The driver reserves the vehicle on approach. While `VehicleComponent::driver` identifies a live entity, the city should suppress AI commands for that vehicle. A released vehicle stays braked until another controller supplies input. The native driver uses physical wheels and preserves the same vehicle entity throughout transfer. The existing C# Testbed and city behavior are independently callable. Managed code can observe the new driver state by polling it on fixed ticks.
- The collision-aware camera uses a swept sphere with immediate contraction and damped recovery. The driving preset uses a longer chase distance, recenters toward the chassis, and adjusts FOV gradually. First person hides the local character mesh. The controller remains renderer-independent and only consumes an optional clearance callback.
- `PhysicsWorld` exposes swept-sphere clearance, kinematic motion with contact velocity, opt-in linear CCD for dynamic props, and collision-enter contacts after `Step`. Jolt already handles sleeping, wake-on-impulse, mass, friction and restitution. The crate interaction uses a capped spring-damper impulse and releases on obstruction or distance. Vehicle impacts can build cosmetic damage and trigger spatial impact audio.
- `MakeVehicleProfile` provides sedan, sport and heavy presets. The descriptors configure wheel dimensions, independent springs and dampers, tires, torque curves, gears, final drive, steering geometry and traction assistance. Jolt handles chassis response, load transfer, anti-roll, automatic shifts and differential constraints. The existing procedural wheel rendering uses Jolt's wheel transforms.
- `AnimatorComponent` supports phase-synchronized two-clip blending, an optional subtree overlay, additive offsets relative to the rest pose, model-space root displacement extraction, marker delivery and configurable pose evaluation cadence. The stock character graph picks grounded, airborne, crouched or knockdown behavior and blends speed tiers. Optional names include `sprint`, `strafe_left`, `strafe_right`, `walk_back`, `crouch_idle`, `crouch_walk`, `vehicle_enter` and `vehicle_exit`. Player and NPC components share the same pose evaluator. Model-space foot targets, ground normals, look yaw and lean are optional per-instance inputs.

## C# interfaces

| Area | Entry point |
| --- | --- |
| Movement | `CharacterController.Move`, `State`, `RequestCrouch`, `IsCrouched`, `KnockDown` |
| Input | `Input.IsKeyDown`, `IsKeyPressed`, `GamepadStick`, `IsGamepadDown`, `IsGamepadPressed` |
| Animation | Existing `Animator` playback/state API and `Entity.OnAnimationMarker(string)` for authored native clip markers |
| Vehicle control | Existing `VehicleController` input and telemetry |
| Interaction | `CharacterController.DriverState` returns the current native controller phase and vehicle Entity ID after a fixed tick |
| Camera | `Camera.Target`, `Position`, `Forward`, `FieldOfView` |
| Queries and impulses | `Physics.Raycast` and `Entity.ApplyImpulse` in newton-seconds |
| Collision events | Override `Entity.OnCollisionEnter(uint other, float approachSpeed)`. Dispatched on the game thread after Jolt completes. `uint.MaxValue` means no matching entity owner. |

Native/managed ABI is version 7. Build the native binary and Mage.Core together. Existing script API calls and the legacy city/Testbed controller remain available. Camera controllers can write their configured FOV each frame, so configure the active controller for a persistent FOV override.

## Known limits

- The shipped mannequin has idle, walk, run, wave, fall and knockdown clips. The runtime supports the optional clip names above, with procedural crouch and visual door motion in the proving ground. Authored entry/exit, directional and sprint clips need to be supplied to demonstrate those assets. Knockdown is clip-driven. Constrained per-bone ragdoll and a recovery asset pipeline remain future work.
- The interaction reserves one driver seat with either side as an access route. Passenger occupancy and navmesh routing around an inaccessible door remain future work. The approach aborts when blocked, interrupted or timed out. Doors are visual. The carry system is a physical hold on light props and has no hand grasp animation.
- Root motion exposes a horizontal delta for a gameplay consumer to apply through collision-aware movement. Rotation, world application and layered root motion are outside this implementation. Clip markers are currently added in native code. The character graph has fixed transition rules. Reusable animator settings expose its inputs and blend operations without a node editor. Ground-aware foot correction in the proving ground is intentionally limited to slow movement and conventional leg chains. LOD cadence is configurable per animator and has no automatic distance policy.
- Follow and chase transitions use the same damped camera. Cinematic authoring continues to use the existing city paths. The separate city cinematic paths are still owned by the city workstream. Native gameplay driver handoff hooks are available for city integration but were exercised in the proving ground only.
- Physical gamepad interaction, audible output and long live city sessions require separate hands-on validation.

## Verification

- Initial Release run passed the physics and animation assertions and the original scripted entry, obstruction, exit and crouch scenario on an OpenGL 4.6 core context. The managed probe applied an impulse and received a real collision callback.
- The full Debug CTest run passed 19/19 in 289.40 seconds. After the pickup interaction adjustment, the final Debug build succeeded and all three gameplay tests passed in 16.51 seconds. Release build and full CTest run passed 19/19 in 66.85 seconds. This included the headless gameplay tests, both OpenGL gameplay checks, existing character/animation/audio/environment coverage, Vulkan smoke tests and the city suites.
- The native gameplay tests cover crouch clearance, sphere sweep, camera contraction and recovery, impulse wake-up, contact events, linear CCD, marker crossings, layered poses, root displacement across loops, two-bone IK, and loaded suspension, wet grip inputs, acceleration and braking for all three profiles. The running checks verify physical crate lift/drop, reservation, entry, driving/braking, blocked exit, clear exit, camera ownership and crouch. The managed probe verifies startup, FOV read, gamepad query, impulse and collision delivery.
- A 90-second background OpenGL run with rain and scripts disabled ended normally after 3,948 rendered frames and 88.8 seconds of simulated time. The final profiling sample reported 0.428 ms average for the physics step and 0.925 ms for animation. The player stood at the spawn while the platform and weather ran. Separately, the runtime check exercised active controls.
- Captured and inspected two engine-rendered 1600 x 900 frames. [Dry third-person view](screenshots/m3_gameplay/player.png) and [rain overview](screenshots/m3_gameplay/overview.png).

Reproduce the suite with `ctest --test-dir build -C Debug --output-on-failure` and `ctest --test-dir build -C Release --output-on-failure`. Build, CTest, benchmark and soak logs are saved under the worktree’s local `build/` directory.

### CPU microbenchmarks

Run `./build/bin/Release/MAGE_GameplayTests.exe --benchmark` or use the Debug executable. These are average batch times across 1,800 ticks on a Ryzen 7 7800X3D with zero Jolt worker threads. The vehicle benchmark includes its own physics step. The animation benchmark measures pose sampling, blending and hierarchy evaluation, excluding skinning and rendering.

| Workload | Debug ms/tick | Release ms/tick |
| --- | ---: | ---: |
| 48 character capsules | 6.1654 | 0.1656 |
| 48 dynamic boxes with periodic impulses | 1.0413 | 0.0361 |
| 12 driven sedan constraints with physics | 1.2366 | 0.0475 |
| 48 poses, 64 rig nodes each | 3.7918 | 0.0882 |

### Integration review

The gameplay implementation is in `71424b7` and `d6fc1ab`. `git merge-tree --write-tree main m3/gameplay` returned a clean trial tree against `1b61db8` during verification. This is a textual merge check. City adoption still requires ownership review and runtime testing with the native gameplay driver. Keep the branches separate until that review is complete.


## Production closure and Metropolis integration

### Launch

```powershell
./build/bin/Release/MAGE_Runtime.exe --city --city-mode explore --vulkan --raster
./build/bin/Release/MAGE_Runtime.exe --city --city-mode explore --gl --raster
./build/bin/Release/MAGE_Runtime.exe --city --city-mode showcase --vulkan --raster
```

F or Y approaches and drives a stopped supported car. Alt+F or LB+Y requests a passenger seat. F or Y also exits a stopped car through a clear door. C or R3 switches to first person on foot. Hold RMB to face with the camera and strafe. F7 toggles city statistics and F8 opens the showcase timeline. The Exploration HUD displays an interaction prompt and keeps performance statistics collapsed by default.

### Ownership and asset changes

- A supported stopped traffic car keeps its city Entity and simulation ID. A driver takeover replaces the city kinematic collider with one dynamic Jolt chassis, suspends traffic transform writes and supplies a projected lane obstacle. Traffic and pedestrians continue updating. On release an aligned, unobstructed stopped car can rejoin the traffic planner. Off-lane or obstructed cars stay under physics and can be repositioned. The city caps concurrent external cars at eight.
- A kinematic AI car can host passengers without giving up traffic control. Seat reservations cover approach and entry, all seats have configurable local anchors and access points, and occupants pin the entity against normal distance streaming. Driver and passenger share clearance checks but only the driver can write throttle or steering. The parked Testbed car remains available as a fallback for residents. Explicit city rebuilds can unload a vehicle and trigger the driver's recovery path.
- The mannequin now contains 15 original procedural clips including sprint, backward walk, both strafes, crouch, seated, entry and exit. The speed blend preserves normalized gait phase between moving clips. Near city pedestrians use the same skeletal evaluator. The city uses a 16-pedestrian skinning budget and lower-frequency skeletal evaluation at distance. The player samples both feet against the collision world and damps IK weights by gait and contact. [Mannequin attribution](../assets/models/mannequin/ATTRIBUTION.md)
- Supported close humanoid impacts use 11 constrained rigid parts, a capped launch velocity, local joint limits and filtered limb collisions. The virtual character capsule resumes only at an available supported position and blends away from the last physics pose. The city player opts into physical knockdown. Distant, over-budget or unsupported characters retain the established clip response.
- The existing showcase path gained quaternion keyframes, optional player tracking and path-traced lens parameters. JSON remains compatible with older look-at keys. The 86-second Metropolis timeline uses spline interpolation, FOV animation, cuts and fade transitions. F8 exposes playback and existing-key editing with JSON export. Use `--city-showcase <file>` to play an authored sequence.

### Manual validation checklist

These physical-device checks are pending.

- [ ] Connect a supported physical controller. Check left-stick dead zone and diagonal motion, right-stick orbit, sprint/crouch, A jump and handbrake, Y driver entry and exit, LB+Y passenger request, triggers, automatic recenter, and input recovery after focus changes or reconnect.
- [ ] With audible output enabled, listen for near and distant footsteps on dry and wet streets, engine pitch and shift changes, tire slip, collision impacts and audio perspective on entry and exit. Check stereo placement, occlusion, mix balance and volume at the sidewalk and in a moving car.
- [ ] Walk slopes and curbs in first and third person. Inspect foot contact, stair behavior and door clearance on both sides. Repeat in a narrow gap, rain and nighttime traffic.
- [ ] Review the full showcase with the production camera and lighting settings. Judge cuts, camera motion, lens behavior, frame pacing and delivery quality on the target hardware.

### Remaining production work

- The procedural action clips and generated doors still need an art pass for mesh-specific hand contact, sliding and exact cabin alignment. The physics rig is a conventional mannequin profile with generic joint limits, rather than per-asset colliders and authored get-up motion.
- Normal distance streaming preserves occupied vehicles. Save/replay of live external chassis state, off-lane AI extraction and bulk physical NPC collisions remain outside the handoff contract.
- Lens parameters affect the path tracer. OpenGL and Vulkan raster exercise position, camera orientation, target, FOV and cuts. Headless output executes mixer paths without verifying what a listener hears.
- The session tools provide no direct channel to the running Claude sessions. Coordination used committed city and renderer changes, reviewed Git merges, and a separate worktree. Director approval remains pending for a merge into `main`.


### Handoff contracts

| Boundary | Owning code |
| --- | --- |
| Seat reservation and player camera | `GameplayDriver`. Default driver and passenger selectors consume the configurable `VehicleComponent::seats` array. Secondary controllers can disable local input and camera ownership. |
| Live traffic and lane re-entry | `TrafficSim::TakeControl`, `PlaceControlled` and `ReturnControl`. The traffic record and entity remain stable. `CityWorld` skips interpolation and retains externally controlled vehicles and occupied AI vehicles. |
| Physics and collider replacement | `CityDemo` removes the displaced kinematic collider, keeps the same city render parts and installs the Jolt chassis. The reverse transfer restores one kinematic body. |
| Pedestrian skeletal LOD | `CityDemo::SyncAgents` selects a bounded nearby set. `CityWorld` still owns their transforms, goals and crossing behavior. |
| Showcase data | `assets/city/showcase.json` and `city::ShowcaseSequence`. Optional keys include `rotation: [x,y,z,w]`, `focus`, `fStop` and shot-level `trackPlayer`. Keys with a look-at `target` remain supported. |

Reproduce the live ownership scenario on either backend.

```powershell
./build/bin/Release/MAGE_Runtime.exe --city-gameplay-check --city-vehicles 28 --city-peds 30 --vulkan --raster --background --no-scripts --quit-after 45
```

Use `--gl` for the OpenGL run. For engine frame capture, add `--resolution 960x540 --city-gameplay-frames <fresh-directory>`; frames are sampled at up to 12 Hz from the game render output.


### Runtime evidence and performance

- The repeatable city check includes two simultaneous occupants, duplicate-seat rejection, player takeover of an existing AI vehicle, acceleration and braking on the district road, exit, re-acquisition by the AI, a moving AI passenger ride, passenger exit and articulated recovery. It passed through both the OpenGL raster and Vulkan swapchain paths. The Vulkan capture used a rain level of 0.55.
- The Vulkan showcase ran through the 86-second authored sequence. The 89-second run rendered 10,312 frames and reported 88.9 seconds simulated. The check exercised the raster timeline and rendering paths. A separate path-traced Vulkan run rendered a custom rotation/FOV/focus/f-stop sequence and exited normally. Timeline tests also cover those values and JSON round trips.
- The 130-second OpenGL city soak cycled showcase, benchmark and native in-car Explore while changing the weather and streaming agents. It completed 18,277 frames and 130.0 simulated seconds. The final sample reported 62 active city vehicles and 98 pedestrians. Process private memory moved from 801.6 MB at 10 seconds to 810.0 MB at 130 seconds. This run did not reach the existing 10-minute editor rebuild interval.
- [OpenGL drive](screenshots/m3_gameplay/metropolis-drive-gl.png), [Vulkan rain drive](screenshots/m3_gameplay/metropolis-drive-vk.png), [articulated impact](screenshots/m3_gameplay/metropolis-drive-gl-ragdoll.png), [Vulkan showcase](screenshots/m3_gameplay/metropolis-showcase.png), [10-second gameplay recording](screenshots/m3_gameplay/metropolis-handoff.mp4). The MP4 uses 120 original engine frames at 960 x 540, sampled at 12 Hz and encoded with H.264 without an audio track.
- The final Release gameplay microbenchmark on a Ryzen 7 7800X3D measured 0.1788 ms for 48 character capsules, 0.0397 ms for 48 dynamic boxes, 0.0559 ms for 12 Jolt sedans including physics, and 0.1027 ms for 48 64-node pose batches. Each sample averaged 1,800 ticks. The separate city integration benchmark averaged 62.3 �s at p95 93.7 �s for the legacy CPU simulation/sync/pose loop with 100 vehicles and 200 pedestrians. These benchmark loops exclude GPU rendering and the first benchmark's animation batch excludes skinning.

### Trial merges

- `a9efe41` incorporates the city lineup, lighting, wet-road and soak work plus Vulkan post-processing at `82a371a`. The trial merge resolved two conflicts in `src/main.cpp` and `src/scene/CityDemo.h` by retaining both the city render callback and the gameplay fixed callback, plus the complete set of options and declarations.
- `3459674` incorporates the renderer's SSAO and tracker updates through main `e310e68`. The gameplay implementation commits are `4f40d48`, `8cf2e47` and `f4f5f45`. Initial pre-closure trial baseline merge and final evidence commit are in the branch history.
- Main advanced again to `7345280` with a mesh upload cache and configurable soak rebuild cadence. A separate preview, `m3/gameplay-integration-preview` at `a1a45b6`, combines that change with the gameplay branch. The options conflict retains both the gameplay capture directory and the rebuild cadence. The preview later incorporated storefront detail and the soak analyzer through `0dd65ac` at `b3b69e3`. It is separate from the full-suite baseline.


The integration preview was advanced through main `0dd65ac` and built in Release. Its gameplay OpenGL and Vulkan checks, city integration and city tooling tests all passed (4/4, 23.37 seconds). A forced rebuild soak completed three 10-second rebuild intervals (4,821 frames, 33.8 seconds simulated); private memory rose from 796.7 MB to 803.4 MB between the first and third samples. `tools/analyze_soak.py` reported no issues. This is a targeted integration check, not a rerun of the full suite on that later snapshot. Main had advanced to `b14516c` before that preview; the original main worktree contains uncommitted Claude work and was left untouched.

The latest main snapshot also carries a separate 60-minute city soak (without the gameplay feature enabled): 3,605 seconds, six rebuilds, 360 samples and normal shutdown. Private memory grew from 1,174 MB after warm-up at five minutes to 1,214 MB at 60 minutes (+40 MB across those marks; reported full interval +43 MB after warm-up). Growth slowed but did not reach zero. A first pre-cache run rose +336 MB at a rebuild; mesh upload caching in `7345280` corrected that repeated-upload growth. This city soak is evidence for the city baseline, not a 60-minute player-in-city gameplay soak.

The live Release Benchmark route used 72 traffic vehicles and 120 pedestrians at 1600 x 900. Following a three-second warm-up, the 12-second OpenGL raster sample averaged 144.0 FPS with a 7.40 ms p95 frame time. The Vulkan raster sample averaged 75.3 FPS with a 16.06 ms p95 frame time on the same machine (RTX 4070 Ti SUPER). These are observations from this shared workstation and are not delivery FPS guarantees.

The gameplay closure baseline passed the full Release suite (21/21, 90.91 seconds). After merging the latest committed `main` into the disposable integration trial, Debug passed all 21 tests in 292.53 seconds and Release passed all 21 in 84.81 seconds. The formerly failing Vulkan editor smoke passed in 5.24 seconds Debug and 5.01 seconds Release. The Vulkan path-traced smoke passed in 6.17 seconds Debug and 5.96 seconds Release. C# gameplay integration, both renderer paths, physics, animation, city integration and tooling are included in those suites.


### Merge gate

- The initial integration smoke exposed a Vulkan allocator leak at shutdown. Renderer commit `c546331` frees the path-traced staging buffers, and the fix passed the full Debug and Release suites in the latest trial. The code change is in renderer-owned `src/renderer/vk/VulkanRaster.cpp` on `main`, not in the gameplay implementation branch.
- The latest committed `main` snapshot `cf09794` merged into a clean, isolated integration trial as `ef9fd16`; there were no merge conflicts. Both configurations passed 21/21 tests. The previously failing Vulkan editor and path-traced smoke tests now exit normally.
- The gameplay branch remains separate from `main`. Merge is still pending explicit director or CEO approval and the physical gamepad and audible-output checks below. Do not treat simulated/background input or successful audio signal tests as substitutes for those device checks.

### Manual validation still required

- Test a physical gamepad: sticks, triggers, sprint, jump, crouch, orbit camera, driver and passenger seat selection, and repeated vehicle entry and exit. Confirm input focus and reassignment on foot, in the driver seat and as a passenger.
- Test audible output on a real audio device: spatial footsteps, vehicle impacts, city ambience and available vehicle audio. Record the device and observed result. Neither physical gamepad nor audible output was available for this automated workstation run.

### Release and integration commands

From the gameplay worktree run `./build/bin/Release/MAGE_Runtime.exe --city --city-mode explore --vulkan --raster`. Use `--gl` to select OpenGL. Repeatable player/AI ownership verification uses `./build/bin/Release/MAGE_Runtime.exe --city-gameplay-check --city-vehicles 28 --city-peds 30 --vulkan --raster --background --no-scripts --quit-after 45`. The live city retains pedestrian goals and traffic simulation; gameplay claims the existing vehicle entity for player control and hands state back at a valid lane position on exit.

The gameplay implementation is not merged into `main`. Trial integration branch `m3/gameplay-integration-preview` at `b3b69e3` is available for review. Merge readiness requires recorded physical gamepad and audible-output checks plus explicit director or CEO approval.


The tested tree was also merged into `m3/gameplay` from `main` without merging the gameplay branch into `main`. Feature-branch merge commit `e2800d1` retained both gameplay capture/check options and main's rebuild cadence/clean-city options in `src/main.cpp`; the release feature and limitation tables now describe the combined branch and approval state. Gameplay and main source files match the full-suite trial tree.

### Latest trial build evidence

The clean integration worktree `D:/Main/Coding/MAGE-M3-Latest-Trial` is at `ef9fd16` (gameplay preview `b3b69e3` merged with committed `main` `cf09794`). Fresh Visual Studio 2026 x64 Debug and Release builds completed. The latest full test logs are `build/latest-debug-ctest.log` and `build/latest-release-ctest.log` in that worktree. The original main worktree and the existing integration preview worktree were not changed by this trial.
