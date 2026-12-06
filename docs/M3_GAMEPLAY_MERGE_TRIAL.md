# M3 gameplay -> main trial merge (NOT merged; awaiting CEO approval)

Trial branch `trial/gameplay-merge` (worktree `D:/Main/Coding/MAGE_trial`, commit `00222a0`) = main at `7345280` + `git merge m3/gameplay`. main is untouched.

## Merge result
* Textual conflicts: one, `src/main.cpp` (the city option block: both sides had added options). Resolved by keeping both (`cityGameplayCheck`, `cityRecordDirectory` from the gameplay branch, `citySoakRebuild` from main). `CityDemo.cpp/.h` auto-merged (gameplay's city adoption and main's lights/visuals/soak/wet roads).
* The gameplay branch carries its own earlier trial merge of the city baseline; the later main commits (mesh-reuse fix, storefront polish) are not in `00222a0` and would merge on top without touching the same files except `CityDemo.*`/`main.cpp` (re-check when merging).

## Verification on the merged tree (Windows, Release)
* Clean configure + full build, 0 errors.
* `ctest -C Release`: **21/21 passed** (47.8 s) - includes gameplay_runtime, gameplay_city_gl, gameplay_city_vk, gameplay_csharp, vulkan_* smokes, city, city_integration, city_tools.
* `MAGE_Runtime --city --city-gameplay-check --vulkan --raster --background --quit-after 60`: `[CityGameplayCheck] PASS AI takeover, city driving, exit, AI reacquisition, passenger boarding/exit, ragdoll recovery`.
* Night Explore capture on the merged build: articulated player character, gameplay HUD hints, city lights and shadows all present.
* Linux (Docker, Ubuntu 24.04, same tree): builds; headless suites city, city_bench_smoke, city_integration, city_integration_bench_smoke, city_tools pass in the container run. Display/GPU tests (gameplay_*, vulkan_*) do not pass in the container (no display in the plain ctest run: `glfwInit` fails; under xvfb + llvmpipe the Vulkan swapchain tests segfault). These are container limits, not evidence about real Linux GPUs.

## Gameplay items vs the order
| Item | State on the merged tree |
| --- | --- |
| Character animation quality | Integrated (articulated mannequin, blends, crouch); only the stock mannequin clips exist (no authored entry/exit/sprint clips) |
| Vehicle entry / exit | PASS in city gameplay check |
| Player-controlled city vehicles | PASS (city driving) |
| AI <-> player ownership transfer | PASS (AI takeover, AI reacquisition) |
| Camera polish | Collision-aware follow/chase camera from the branch; not judged subjectively |
| Cinematic camera authoring | Branch extends `CameraPath`; authoring UI beyond existing paths not verified by me |
| Physical interactions | Crate carry, impacts, ragdoll recovery (gameplay report); in-city use limited |
| City gameplay integration | gameplay check above; long live sessions not run on the merged tree |

## Not verified
Physical gamepad input, audible output and subjective feel (CEO manual checklist), Windows soak on the merged tree, real-GPU Linux.

## Decision needed
Approve (or reject) merging `m3/gameplay` into main. Nothing has been merged.
