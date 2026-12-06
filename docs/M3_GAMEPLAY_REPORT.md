# MAGE M3 gameplay report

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
