# Project Metropolis - benchmarks and stability

Hardware: RTX 4070 Ti SUPER (display GPU), Windows 11. One machine; no other GPU or OS measured.
Build: clean Release of the **integrated trial** (main `eeb32e1` + gameplay branch, trial `d6fb14c`; stress rows after the crash fix `05eae02`, trial `d57d7cb`). Gameplay is not merged into main.
Method: hidden window, vsync off, no frame cap, 3 s warm-up then 40 s on the fixed benchmark camera route (half street level, half aerial), idle GPU. Raw data: `docs/m3/city_bench_integrated.csv`.
Population: 150 vehicles / 350 pedestrians **simulated** (above the required 100 / 200). Only agents near the camera are loaded and drawn: 105-108 vehicles and 102-181 pedestrians in the day/night/rain runs, so **200 pedestrians were never all on screen** (rain also keeps them indoors). Stress: 450 / 1050 requested (about 285 vehicles and 320 pedestrians loaded at the end of the run).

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
Pending.

## Platforms and tests
Clean builds on Windows: see `docs/MILESTONE3_REPORT.md`. Linux: container only (no real GPU). macOS: not attempted.
