# Linux checks for the Vulkan raster path (CEO laptop: Ryzen 5 5500U, integrated Radeon)

Status: **nothing here has been run on a real Linux GPU.** The Linux build and the headless suites pass in an Ubuntu 24.04
container (`tools/docker`); the display, Vulkan and GPU paths have only been run on Windows (NVIDIA RTX 4070 Ti SUPER). These
checks are written so the first run on the laptop produces evidence either way.

## What to expect

* **Raster Vulkan** (meshes, shadows, lights, sky, city) should work on Mesa RADV: it needs Vulkan 1.2 with dynamic rendering,
  multi-draw indirect and descriptor indexing, which RADV provides on GCN/Vega. Not verified.
* **Hardware path tracing is a separate check and is probably unsupported** on this laptop. It needs `VK_KHR_ray_query` and
  `VK_KHR_acceleration_structure`; Ryzen 5 5500U graphics (Vega) have no ray-tracing hardware and Mesa does not offer these
  extensions there by default. The code detects the missing extensions and starts without path tracing (raster only). If the
  game says path tracing is unavailable, that is the expected result, not a bug. Even if an emulation switch exposed it, the
  performance would be unusable.
* The launcher falls back to the OpenGL display path if the Vulkan start fails; OpenGL needs 4.5 from Mesa (radeonsi provides it).
* macOS stays unverified (MoltenVK has no ray query either).

## Build

```sh
sudo apt install build-essential cmake ninja-build git python3 pkg-config \
  libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev libwayland-dev libxkbcommon-dev \
  wayland-protocols libegl1-mesa-dev libgl1-mesa-dev libvulkan-dev libasound2-dev dotnet-sdk-8.0 \
  mesa-vulkan-drivers vulkan-tools
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## Checks, in order (stop and report at the first failure)

1. `vulkaninfo --summary` lists the Radeon (RADV), not only `llvmpipe`. Save the output.
2. `cd build && ctest --output-on-failure`. Expect 18 suites; the GPU ones print `SKIPPED` and pass when no suitable device is
   found, so also read `vulkan_raster` in `ctest -V`: lines saying `SKIPPED` mean the raster tests did not run on the GPU.
3. Raster tests on the GPU: `./build/bin/MAGE_VulkanRasterTests`. Expect `0 failed`; path tracer tests print
   `SKIPPED path tracer tests: no ray query device` on this laptop, which is correct.
4. Windowed raster run: `./build/bin/MAGE_Runtime --city --vulkan --raster --city-mode explore`. Check it opens, the city and sky
   render, the frame rate in the stats panel, and the mouse and keyboard.
5. Hidden capture for evidence: `./build/bin/MAGE_Runtime --city --vulkan --raster --background --quit-after 8 --screenshot linux_vk.bmp`.
6. Same with `--gl` to compare the two display paths.
7. With the Khronos validation layer (`sudo apt install vulkan-validationlayers`): repeat step 3 and 4 with `MAGE_VK_VALIDATION=1`
   and report any `VUID` lines. Validation has never been run on this project, so expect findings.
8. Path tracing (expected to be unavailable): `./build/bin/MAGE_Runtime --city --vulkan` and read the log line starting with
   `Path tracer`.

Report: the command output of 1-3 and 8, the two screenshots from 5 and 6, the average FPS of 4 at the laptop's native
resolution, and the first error line if any step failed.
