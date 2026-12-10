# MAGE - Project Metropolis: investor package (v0.5; main now includes the gameplay branch, merged 2026-12-10 with CEO authorization)

A playable, living coastal city built on the MAGE engine: simulated traffic and pedestrians, time of day and weather, a drivable car, cinematic camera paths and an in-engine editor. This is a **prototype package**: art is procedural low-poly and the gameplay branch is not merged yet (see LIMITATIONS.md). Every status is the measured state, not a roadmap. Quick start: `Launch_Metropolis.bat` (Windows) or `./launch_metropolis.sh` (Linux, minimally tested).

| File | Contents |
| --- | --- |
| [FEATURE_MATRIX.md](FEATURE_MATRIX.md) | what is done / partial / not done and how each was verified |
| [BENCHMARK_REPORT.md](BENCHMARK_REPORT.md) | frame rates, sim cost, 60-minute soak (memory, heap) |
| [LIMITATIONS.md](LIMITATIONS.md) | what is weak or missing |
| [CONTROLS.md](CONTROLS.md) | launch + keys |
| [TECHNOLOGY_OVERVIEW.md](TECHNOLOGY_OVERVIEW.md) | investor summary |
| [CEO_MANUAL_CHECKLIST.md](CEO_MANUAL_CHECKLIST.md) | audio, gamepad and visual-quality checks that need a human |
| [ATTRIBUTION.md](ATTRIBUTION.md) | asset provenance (all procedural / original) |
| `video/` | 87 s Cinematic Showcase captured from the running engine (Vulkan raster build of the integrated code; recorded on the pre-merge trial, identical code to main from the merge on) |
| `screenshots/` | captures produced by the running engine (not mock-ups) |

Detailed engineering notes: `docs/M3_INTEGRATION_REPORT.md`, `docs/M3_TRACKER.md`. Art provenance: `assets/city/ATTRIBUTION.md` (all procedural / original).

## Current build
| | |
| --- | --- |
| ![](screenshots/engine_final_day.png) Day | ![](screenshots/engine_final_sunset.png) Sunset |
| ![](screenshots/engine_final_night.png) Night | ![](screenshots/engine_final_rain.png) Rain |
| ![](screenshots/engine_final_park.png) Park | ![](screenshots/engine_final_junction.png) Junction markings |

## Earlier captures (from older builds; kept for the modes they show)
| | |
| --- | --- |
| ![](screenshots/engine_aerial.png) Aerial | ![](screenshots/engine_day_main_street.png) Main Street, day |
| ![](screenshots/engine_sunset_ocean_avenue.png) Sunset | ![](screenshots/engine_night_downtown.png) Night downtown |
| ![](screenshots/engine_lights_night_street.png) Real street / head lights (Vulkan) | ![](screenshots/engine_wet_roads_night.png) Wet roads in rain at night |
| ![](screenshots/engine_vehicle_lineup.png) Vehicle models | ![](screenshots/engine_driving_third_person.png) Driving |
| ![](screenshots/engine_on_foot_third_person.png) On foot | ![](screenshots/engine_curved_beach_drive.png) Curved beach road |
| ![](screenshots/engine_editor.png) Editor | ![](screenshots/engine_main_menu.png) Menu |

Also: `engine_rain_main_street`, `engine_lights_rain_night`, `engine_showcase_3_aerial`, `engine_vulkan_night`.
