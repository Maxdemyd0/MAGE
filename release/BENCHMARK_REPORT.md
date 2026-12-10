# Project Metropolis - benchmarks and stability

Hardware: RTX 4070 Ti SUPER (display GPU), Windows 11. One machine; no other GPU or OS measured.

## Current figures (use these)
Controlled A/B on 2026-12-10 (details below): 2560x1440 Vulkan raster, **day, about 160-170 FPS** on the old trial, the pre-merge trial and merged main alike, which agrees with the 2026-12-08 table (171.8). The 2026-12-09 rows (327-341 FPS raster, 63-75 traced FPS path traced) came from an unlogged machine state, could not be reproduced and **are not quoted as achieved**.

| Scene | 1440p raster avg FPS | 1080p path traced (avg FPS / traced FPS) | Status |
| --- | --- | --- | --- |
| Day | **about 165** (A/B, three builds, 159-170) | 56.6 / 49 (2026-12-08) | raster reproduced; path traced = the 12-08 row, plus a 12-10 night confirmation (61.5 / 53) on the merged build taken under CPU load |
| Night | 197.7 (2026-12-08) | 59.1 / 55 (2026-12-08) | not re-measured |
| Rain | 172.8 (2026-12-08) | 54.8 / 46 (2026-12-08) | not re-measured |
| Stress | 120.3 (2026-12-08) | 41.9 / 40 (2026-12-08) | not re-measured |

The 12-08 rows are consistent with the reproducible day level, but only the raster day figure was re-checked. **The 60 traced FPS target is not demonstrated**: the only rows above 60 are the unverified 2026-12-09 ones. Path-traced image quality is below acceptance. A re-measurement of the path-traced scenes with the machine state logged (power plan, SM clock, temperature, background GPU load) is pending until the PC is free; no GPU benchmark was run for this update.

## 2026-12-09 measurement (UNVERIFIED: unlogged machine state, not reproducible, do not quote)
Build: clean Release of the **integrated trial** `d8e728d` (main `bf2a918`-era code with the renderer's `e29d5e1` emitter sampling and `f02c791` leak fix, plus the gameplay branch). The gameplay branch was merged into main afterwards as `aabe45d` (same code, documentation differs), so these numbers describe the code now in main.
Method: hidden window (`--background`), vsync off, no frame cap, `--city-mode benchmark --benchmark 40` on the fixed route (half street level, half aerial), 150 vehicles / 350 pedestrians simulated (stress: 450 / 1050), hours 13 (day), 22 (night), 15 with rain 1.0 (rain), 22 with rain 1.0 (stress); GPU used by nothing else (renderer session idle by agreement). Raw data: `docs/m3/city_bench_final.csv`.
Loaded on screen (unchanged from the earlier measurement): day 106 vehicles + 179 pedestrians, night 108 + 181, rain 106 + 102 (rain keeps pedestrians indoors), stress 285 + 321. **200 pedestrians were never all on screen**. Sim step 0.05-0.15 ms. GPU memory and CPU/GPU split beyond the path tracer's own GPU time were not sampled in this run (the soak has GPU memory).

### 2560x1440, Vulkan raster
| Scene | avg FPS | frame ms p50 / p95 / p99 | 1 % low | 0.1 % low | process private (start / end) |
| --- | --- | --- | --- | --- | --- |
| Day | 327.3 | 3.00 / 3.67 / 3.99 | 229.7 | 166.4 | 1333 / 1335 MB |
| Night | 341.4 | 2.89 / 3.60 / 3.98 | 235.7 | 199.8 | 1329 / 1331 MB |
| Rain | 336.3 | 2.83 / 3.93 / 4.36 | 219.8 | 193.6 | 1332 / 1333 MB |
| Stress | 201.0 | 5.04 / 5.68 / 6.08 | 157.2 | 135.8 | 1339 / 1310 MB |

### 1920x1080, path traced
| Scene | avg FPS (display) | **traced FPS** | frame ms p50 / p95 / p99 | 1 % low | path-tracer GPU ms avg / p99 | process private (start / end) |
| --- | --- | --- | --- | --- | --- | --- |
| Day | 117.8 | **66.4** | 7.21 / 15.39 / 16.34 | 57.0 | 11.8 / 15.8 | 1943 / 2157 MB |
| Night | 129.2 | **75.3** | 6.56 / 13.47 / 14.33 | 62.8 | 10.4 / 13.7 | 1942 / 2084 MB |
| Rain | 115.7 | **63.4** | 6.49 / 15.90 / 17.56 | 51.4 | 12.2 / 17.3 | 1944 / 2153 MB |
| Stress | 96.3 | **72.0** | 9.99 / 14.59 / 15.93 | 54.2 | 11.6 / 15.4 | 1956 / 2093 MB |

"Traced FPS" is the rate at which path-traced frames complete; the display rate is higher because the display loop keeps presenting (raster base + latest traced image). These rows were taken in the same unlogged machine state as the raster rows that failed to reproduce, so they are **unverified until re-measured**; they are not evidence that 60 traced FPS is met. This is the **fixed benchmark route only**, on a 4070 Ti SUPER; it says nothing about other GPUs, interactive play (dynamic resolution applies there, not in the benchmark) or path-traced image quality, which is still below acceptance.

**These numbers are about 2x the previous measurement** (below) for the same scene counts and nearly the same commands, and the raster rows were later shown not to be reproducible (A/B below). Part of the path-traced gain is real (renderer `e29d5e1`: emitter sampling limited to two path vertices, 52 -> 62-65 FPS on their night benchmark), but the raster rows doubled with no raster change between the two builds, so the earlier run was probably slowed by something not controlled (GPU clocks or another load). The cause was not established. Candidate explanations from the renderer session, none verified: GPU contention during the earlier run (their own baselines swung 39-57 FPS whenever another MAGE_Runtime, a soak or a build/browser used the GPU), power plan or thermal state, content changes between the builds; the stats overlay was checked and ruled out (above). The decisive check was done on 2026-12-10 (next section): the cause of the higher numbers is not in the code. Treat the previous table as superseded and do not compare the two quantitatively. Overlay check: the same raster day run without `--city-clean` gave 341.9 FPS, so the stats overlay is not the difference.

### Controlled A/B of the raster discrepancy (2026-12-10, renderer session)
Question: why does 1440p raster day read 327 FPS in the final table but 172 in the previous one. Method: three clean Release builds, each in its own worktree and build folder (`old` = trial `d6fb14c`, the previous table; `new` = trial `d8e728d`, the final table; `main3` = main `aabe45d` with gameplay merged), plus the very executable of the final run (`MAGE_trial/build/clean`, built 2026-12-09 21:18). Same command for all (`--city --vulkan --background --resolution 2560x1440 --no-vsync --max-fps 0 --benchmark 40 --raster --city-mode benchmark --city-hour 13 --city-rain 0 --city-vehicles 150 --city-peds 350`), alternating A/B order, nothing compiling, no other MAGE process, power plan High performance, GPU SM clock 2775-2790 MHz (pre-run idle 210-555 MHz), GPU 142-146 W, GPU temperature at most 65 C in every run. Script `docs/m3/raster_ab/ab.sh.txt`, raw rows `docs/m3/raster_ab/s2.csv s3.csv s4.csv s6.csv` (an earlier series s1 was mostly skipped by a too strict idle gate and discarded; one burner series was stopped by the user).

| Arm | runs | avg FPS (each run) | p50 ms |
| --- | --- | --- | --- |
| old `d6fb14c` | 3 | 169.7, 164.0, 168.2 | 5.8-6.0 |
| new `d8e728d` | 3 + 3 + 3 | 167.4, 166.2, 161.6; 162.3, 163.5, 163.7; 167.6, 163.0, 159.2 | 5.9-6.1 |
| main `aabe45d` | 3 | 164.0, 166.2, 160.9 | 6.0-6.1 |
| executable of the final run | 3 | 157.2, 158.6, 163.4 | 6.1-6.2 |
| new, with `--city-clean` (no stats overlay) | 3 | 159.6, 159.8, 158.8 (plain: 162.3, 163.5, 163.7) | 6.1-6.2 |
| new, quiet vs 4 busy workers at BELOW_NORMAL, 30 s window (partial test) | 2 + 2 | quiet 153.9, 166.9; burn 157.5, 167.1 | 6.0-6.3 |

Result: **the builds do not differ** (old 164-170, new 159-168, main 161-166; spread within one arm about 5 %), the overlay is not the cause (-2 %), and the executable that produced 327 FPS now produces 157-163 FPS. So the code, the commits between the builds and the stats overlay are ruled out as the cause of the doubling; the 327-341 FPS values came from the state of the machine during the 2026-12-09 22:36-22:41 runs, which was not recorded (no clocks, load or desktop state were logged then). **The cause of that higher state remains unknown.** What was ruled out here: build differences, `--city-clean`, power plan (High performance now; the earlier plan was not recorded), GPU clocks (full boost in all A/B runs) and temperature. The desktop was in normal use during the A/B runs (other applications on the GPU at 5-40 % before launch), which may be the difference to the quiet-machine state of 22:36; this is a hypothesis, not a finding.
Contention test (partial): 4 busy worker processes at BELOW_NORMAL priority, 100 % duty, one 30 s window inside the 40 s run, 2 rounds, gave no measurable change (157.5 vs 153.9 and 167.1 vs 166.9). That is a weak load on 16 logical cores; the null result does **not** rule CPU contention out. The heavy 16-worker test was cancelled at the user's request and is deferred until the user says the PC is free.
**Which numbers to use**: the reproducible 1440p raster level on this machine today is about 160-170 FPS (day) for all three builds, matching the previous table (171.8). The final table's 327-341 FPS raster rows could not be reproduced and should not be quoted as the achieved frame rate; the previous table's raster rows and today's A/B agree. The path-traced rows were not re-measured in this A/B (the 52 -> 62-65 FPS gain of `e29d5e1` was measured separately on the renderer session's night benchmark).

## 2026-12-08 measurement (agrees with the reproducible level)
## 2560x1440, Vulkan raster
| Scene | avg FPS | frame ms p50 / p95 / p99 | 1 % low | loaded veh / peds | sim step | process private | GPU memory (whole card, peak) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Day | 171.8 | 5.74 / 6.52 / 7.15 | 131.6 | 106 / 179 | 0.08 ms | 1314 MB | 5.2 GB |
| Night | 197.7 | 5.00 / 5.74 / 6.31 | 140.0 | 108 / 181 | 0.07 ms | 1316 MB | 5.5 GB |
| Rain | 172.8 | 5.72 / 6.48 / 6.96 | 134.6 | 105 / 102 | 0.05 ms | 1313 MB | 5.9 GB |
| Stress (night + rain) | 120.3 | 8.23 / 9.53 / 10.50 | 87.8 | 285 / 321 | 0.16 ms | 1290 MB | 5.6 GB |

## 1920x1080, path traced
| Scene | avg FPS | **traced FPS** | frame ms p50 / p95 / p99 | 1 % low | path-tracer GPU ms avg / p99 | process private | GPU memory (peak) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Day | 56.6 | **49** | 17.1 / 21.7 / 22.8 | 42.4 | 13.1 / 17.9 | 1885 MB | 6.1 GB |
| Night | 59.1 | **55** | 16.3 / 20.8 / 21.9 | 43.6 | 12.3 / 16.8 | 1884 MB | 6.1 GB |
| Night, `MAGE_PT_DISOCCLUSION_SPP=1` | 61.4 | **58** | 15.7 / 20.0 / 21.6 | 44.3 | 11.8 / 16.3 | 1884 MB | - |
| Rain | 54.8 | **46** | 17.2 / 23.2 / 24.6 | 38.7 | 13.7 / 19.5 | 1886 MB | 6.3 GB |
| Stress | 41.9 | **40** | 23.2 / 29.7 / 31.8 | 30.5 | 14.4 / 19.7 | 1906 MB | 6.2 GB |

**60 traced FPS is not reached on the city route.** The renderer session measured 60-62 FPS average on the night *showcase* camera (`docs/m3/pt_1080p_night_benchmarks.txt`), with 1 % lows around 46: an average pass on that camera only, not a floor.
GPU memory is the whole card's usage including other applications (about 4.5 GB before launch). CPU cost beyond the simulation step was not broken down separately. Streaming stalls are covered by the soak.


## 60-minute soak
Build: trial branch `trial/gameplay-merge-2` at d57d7cb (main up to 05eae02 plus the gameplay merge trial), Release, Vulkan, 1280x720 window, RTX 4070 Ti SUPER. Command: `MAGE_Runtime --city --city-soak --city-soak-csv ... --city-soak-rebuild 600 --quit-after 3620` (hidden). Data: `docs/m3/city_soak_integrated.csv` (10 s samples), stall log `docs/m3/city_soak_integrated_stalls.txt`, GPU memory `docs/m3/city_soak_integrated_gpu.csv`.

Exercised in the loop: city load/unload (6 forced rebuilds, one per 600 s), geometry streaming around the moving camera/player, path-traced <-> raster switching (182 samples path traced, 180 raster), Explore / Showcase / Benchmark mode changes every 120 samples, weather (rain 0.7 at the end), vehicle entry/exit, carrying/knock-down interactions and cinematic showcase (gameplay soak driver), audio running throughout.

Result: **ran 3621 s without a crash or hang.**

| Metric | Value |
| --- | --- |
| FPS (10 s samples) | median 144, p5 113, p1 41, min 30 |
| Worst single frame per 10 s window | median 20.6 ms, p95 36.7 ms, max 250 ms (first window, startup) |
| Private memory | 1858 MB mean over minutes 1-10, 1922 MB mean over the last 10 min (+64 MB), peak 1965 MB; sawtooth of about 100 MB that follows the mode (Explore/Showcase/Benchmark) |
| CRT heap live | 288.0 -> 289.6 MB (flat); heap blocks 63.5k -> 64.7k (flat, noise) |
| Audio emitters | bounded (the emitter leak found earlier is fixed, see commit dd9ec6f) |
| VRAM (nvidia-smi, whole GPU) | 4.4-7.0 GB, no upward trend (5.5 GB at the start of the window, 5.5 GB at the end) |
| Stalls > 50 ms | 43 in total |

Reading, without over-claiming:
* The 43 MB growth of the earlier soak does not reproduce as a heap leak. Live heap and block counts are flat, so the remaining private-memory difference (+64 MB between the first and last ten minutes, on top of a 100 MB mode-dependent sawtooth) is not CRT heap: it is driver/Vulkan allocations or fragmentation that were not attributed. One hour is too short to call it flat; it is bounded in this run.
* Stalls fall in three groups. (a) One 150-159 ms frame at each 600 s city rebuild + renderer switch (9 of them; `Environment` 5-7 ms, the rest is the rebuild itself, not further attributed). (b) A cluster of about 30 frames of 50-54 ms between 1801 s and 1861 s with FPS dropping to ~33, all inside `Render.Present` (the CPU waiting on the GPU), no agents or rebuild involved. The GPU was shared that hour: another session was working on the renderer and I was told it might use the GPU, but I have no record that it did, so the cause is **unproven**: either GPU contention or a path-tracing cost spike. (c) Isolated 60-125 ms frames (`Render.Present`, `Render.ImGui`, `Animation` 28.8 ms once at 881 s).
* The three frame-rate dips of the old soak are therefore matched by (a) and (b) in kind (rebuild hitch and GPU-side waits), but a fix for (b) would need a rerun on a GPU with nothing else running.
* Not covered: any run longer than one hour, other GPUs, Linux.

### Second integrated soak, idle GPU (2026-12-09)
Build: trial `trial/gameplay-merge-2` at `54b9340` (main `9bbc923` + gameplay, skinned city pedestrians within 40 m, soak events staggered). Exclusive GPU (the renderer session ran nothing; checked by process list), hidden 1280x720, 3620 s, one rebuild per 600 s (offset 17 s), mode change every 60 s, renderer switch every 60 s (offset 90 s). Data: `docs/m3/final_soak/`.

* No crash. FPS median 144, p5 141, p1 135, min 119 (10 s samples).
* **Stalls over 50 ms: 7** (earlier soak 43). Six are the full city rebuild: `[CityRebuild]` timed 126-154 ms on the main thread and each stall frame is 140-168 ms, so they are fully attributed (rebuild geometry/entity/sim creation runs on the main thread in one frame). One is a 94.8 ms `Render.Present` wait at 2284 s, not attributed.
* The 30-frame cluster of 50 ms `Render.Present` frames at 1800 s of the earlier soak **did not reappear** with the GPU idle and the events staggered. That supports GPU contention as its cause, but it is circumstantial (the cause of the earlier cluster was not proven at the time).
* Private memory: sawtooth of about 100 MB gone in this run (mode means 1893 / 1891 / 1898 MB); +30 MB between the first and last ten minutes.
* **New finding, heap growth**: CRT heap live rose linearly from 312 to 401 MB (+~1.5 MB/min, blocks 62k -> 70k) although the earlier soak was flat. Bisect with 15-minute runs (`docs/m3/final_soak/bisect/`): raster with skinned pedestrians flat (287 -> 290 MB), path tracing without skinned pedestrians flat (297 -> 297), raster without skinned flat; **path tracing with skinned pedestrians grew +27 MB in 15 minutes** at both 960x540 and 1280x720. The leak needs path tracing and animated (skinned) models together. Handed to the renderer session (path-tracer side). Fixed in `f02c791`, confirmed in the third soak below.

### Third integrated soak, with the leak fix (2026-12-09, `docs/m3/final_soak2/`)
Build: trial `d8e728d` (main `9bbc923`+ renderer `e29d5e1` and `f02c791` + gameplay), same command and conditions as the second soak, GPU not used by any other session (the renderer session reports running nothing in the window).

* 3620 s, no crash. FPS median 144, p5 122, p1 100, min 76 (10 s samples). 21 samples below 125 FPS with worst frames of only 17-21 ms: short throughput dips without hitches; cause not determined (the second soak had none that low; the renderer session reports it ran nothing in that window, so other desktop load, e.g. the Claude app, is possible but unchecked).
* **Heap fixed**: CRT heap live 302.6 MB (minutes 1-10) -> 305.3 MB (last ten minutes), blocks flat. The cause was a per-skinned-id previous-pose cache in the path tracer that was cleared only at 2048 entries (fix `f02c791`, renderer session).
* Private memory 1718 -> 1755 MB (+36 MB per hour, between the first and last ten minutes; peak 1759); the heap does not account for it (driver / Vulkan side suspected, not attributed). GPU memory (whole GPU) 4.4-5.3 GB without trend.
* Stalls over 50 ms: 8: six city rebuilds (123-127 ms measured, frames 136-144 ms), two `Render.Present` waits (88 ms at 100 s, 144 ms at 1194 s) not attributed.


### Confirmation run on the merged tree (2026-12-10, `aabe45d` built clean in `build/final3`)
A short run on the merged main code: 5-minute class soak (420 s, rebuild every 120 s, mode/renderer cycling): no crash, heap 293 -> 299 MB (flat), 3 stalls (the three rebuilds), 145 FPS. Two 40 s benchmarks: raster 1440p day 150.5 FPS and path traced 1080p night 61.5 FPS (traced 53). **These two are lower than the 12-09 final table and match the older 12-08 table.** They were taken while the renderer session was compiling two clean builds on the same machine, so they may be slightly CPU-contended; 150 FPS is at the low end of the reproducible 160-170 level. The later controlled A/B showed the 12-09 raster figures (327-341 FPS) were the outlier, not these. The 12-09 soaks and benchmarks ran on the pre-merge trial `d8e728d`, whose code is identical to main `aabe45d` apart from documentation; a full 60-minute soak on main itself was not repeated (the 7-minute confirmation above is the only run on main).

## Platforms and tests
Clean builds on Windows: see `docs/MILESTONE3_REPORT.md`. Linux: container only (no real GPU). macOS: not attempted.
