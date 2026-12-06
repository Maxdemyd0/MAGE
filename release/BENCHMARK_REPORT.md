# Project Metropolis - benchmark and soak report

Machine: the development PC (Windows 11, single GPU shared with other sessions during several runs; absolute numbers vary run to run). Release builds, 1600x900.

## 1. Frame rate (`--city-mode benchmark`, 20 s, `--no-vsync`, ~60-100 vehicles + ~80-100 pedestrians streamed)
| Display path | FPS avg | p99 frame | 1 % low | private memory |
| --- | --- | --- | --- | --- |
| OpenGL | 565 | 3.69 ms | 238 FPS | 643 -> 645 MB |
| Vulkan | 879 | 1.63 ms | 568 FPS | 720 -> 725 MB |

Measured before the real local lights, vehicle/facade upgrades (triangles 300k -> ~735k) and wet roads were added; not re-measured since. Treat as a lower bound on geometry cost, not a current number.

## 2. City simulation cost (`MAGE_CityIntegrationBench`, 60 s at 60 Hz, 100 vehicles + 200 pedestrians)
Simulation 22 us, ECS sync 18 us, animation prep 26 us: **66 us mean per frame** (p99 104 us). Excludes rendering, physics and audio.

## 3. 60-minute soak (`--city-soak`, Vulkan display, raster, `--background`)
Cycles Showcase / Benchmark / Explore every 60 s, rain level every 20 s, a compressed 24 h clock every 10 min, full city rebuild every 10 min. Data: `docs/m3/city_soak_60min.csv` (360 samples, 10 s apart); analysis: `python tools/analyze_soak.py <csv>`.

* **Completed**: exit at 3605 s with a normal shutdown; no crash, no gaps in the CSV, no ERROR/WARN lines in the log, 6 full rebuilds.
* **Private memory** (the number that matters, not just heap): 1122 MB at 10 s, 1174 MB at 300 s (warm-up), 1171 at 600 s, then 1192 (1200 s), 1201 (1800), 1205 (2400), 1210 (3000), 1214 (3600). After warm-up that is **+43 MB over 50 minutes; the growth rate is falling (about +21, +9, +4, +5, +4 MB per 10 minutes) but it never reaches zero**. Heap live grew only 265 -> 278 MB. Rebuild steps are now small (-7 to +13 MB). This is **not** a proof of "no leak": roughly 4 MB per 10 minutes persists, and a longer run would be needed to see whether it levels off.
* **Leak found and fixed by this soak**: the first soak (before the fix, `docs/m3/city_soak_before_mesh_cache.csv`) jumped private memory +336 MB at the first rebuild (heap only +56 MB) because every rebuild re-uploaded all meshes and the mesh library cannot remove any. Identical geometry is now reused across rebuilds (commit `7345280`).
* **Frame rate**: median 133 FPS (capped near 144 by vsync), min 15. 9 of 360 samples were below 60 FPS: six in the first 190 s while other builds/Docker jobs were saturating the CPU on the same machine, plus single samples at 1630 s, 3130 s (15 FPS) and 3520 s; the last three are **not explained**.
* **Path tracing was never toggled** (`pt toggles 0`): `PathTracingAvailable()` was false in this configuration, so the soak says nothing about path tracing with the city.
* **Renderer switching** was limited to raster modes (Showcase / Benchmark / Explore); GL <-> Vulkan switching is not part of the soak.

## 4. Test results
Main: 13/13 ctest suites (Debug and Release). Trial merge with `m3/gameplay`: 21/21 Release (`docs/M3_GAMEPLAY_MERGE_TRIAL.md`). Linux container: city suites pass; GPU/display tests could not run there.
