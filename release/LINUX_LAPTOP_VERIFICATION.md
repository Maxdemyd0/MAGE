# Linux verification guide (CEO laptop: Ryzen 5 5500U, integrated Radeon, real Vulkan)

Status: **nothing here has been run on real Linux hardware.** The only Linux evidence so far is a software-rendered Ubuntu 24.04 container (build + headless city suites). macOS is not verified and no claim is made.

Two separate questions, kept apart on purpose:

* **Part A, raster verification** (Vulkan raster renderer, the city, audio, gameplay): should work on the Radeon iGPU through the open-source RADV driver.
* **Part B, hardware path tracing**: needs hardware ray queries (`VK_KHR_ray_query` + acceleration structures). To the best of our knowledge the Vega-class graphics of a Ryzen 5 5500U does **not** expose them, so path tracing is **expected to be unavailable** on that laptop; the engine then runs raster only and says so in its log. Verifying path tracing on Linux needs a GPU with ray-tracing hardware (NVIDIA RTX, AMD RDNA2 or newer with a recent Mesa, Intel Arc). Do not count a Part A pass as a path-tracing pass.

## 1. Prepare (Ubuntu 24.04 or similar)
```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build git curl python3 pkg-config \
  libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev \
  libwayland-dev libxkbcommon-dev wayland-protocols libegl1-mesa-dev libgl1-mesa-dev \
  libvulkan-dev libasound2-dev dotnet-sdk-8.0 mesa-vulkan-drivers vulkan-tools
vulkaninfo --summary
```
Expect `deviceName = AMD Radeon Graphics (RADV ...)` and `apiVersion = 1.3.x` (1.2 or higher is required). If only `llvmpipe` is listed the GPU driver is not installed: stop, that is a software run.

## 2. Build
```sh
git clone <repository> mage && cd mage      # or use the delivered source folder
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target MAGE_Runtime
```
The first configure downloads dependencies (network needed) and the build takes several minutes on 6 cores.

## 3. Part A: raster checks
```sh
cd build/bin
./MAGE_Runtime --city --vulkan --raster                      # normal start, menu opens
./MAGE_Runtime --city --vulkan --raster --city-mode benchmark --benchmark 40 --bench-label linux_raster --no-vsync --max-fps 0 --resolution 1280x720
```
Check and note:
1. The log shows `Vulkan device: AMD ... (ray tracing off, graphics on, swapchain on)`. If it says `OpenGL renderer` or `llvmpipe`, the run is not a real-GPU Vulkan run.
2. The menu opens, Explore starts, you can walk, enter a car with F and drive; Cinematic Showcase plays.
3. The benchmark prints average FPS and percentiles; write them down with the exact resolution. An integrated GPU is expected to be far slower than the desktop numbers in `BENCHMARK_REPORT.md`; try `--resolution 1280x720` and `--city-peds 100 --city-vehicles 50`.
4. Sound: audio comes through ALSA/PulseAudio (needs `libasound2`). Note if it is missing or crackles.
5. `./launch_metropolis.sh` works and falls back to `--gl` only if Vulkan fails.
6. Optional suites: `cd build && ctest --output-on-failure` (display/GPU tests need a desktop session; headless ones are `city`, `city_integration`, `city_tools`, `city_audio`).

Pass criteria for Part A: Vulkan device is the real Radeon, the city renders without validation crashes, 10 minutes of Explore do not crash.

## 4. Part B: hardware path tracing (only on a ray-tracing GPU)
```sh
./MAGE_Runtime --city --vulkan                 # without --raster: path tracing can be toggled in the app
./MAGE_Runtime --city --vulkan --city-mode benchmark --benchmark 40 --bench-label linux_pt --resolution 1920x1080 --no-vsync --max-fps 0
```
The log must show `ray tracing on`. On the 5500U it will show `ray tracing off`; record that as "path tracing unavailable on this GPU", not as a failure of the engine.

## 5. What to send back
`vulkaninfo --summary`, the engine log (`MAGE_Runtime ... 2> log.txt`), the benchmark numbers, and a note per numbered check above (pass / fail / not tried). Items you could not try stay "unverified".
