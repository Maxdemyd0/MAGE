# Project Metropolis - controls and how to start

## Start
* Windows: double-click `Launch_Metropolis.bat` (runs `MAGE_Runtime.exe --city --vulkan --raster`, retries on the OpenGL path if Vulkan fails).
* Linux: `./launch_metropolis.sh` (**written but never run on Linux**).
* Manual: `MAGE_Runtime --city [--city-mode menu|explore|showcase|benchmark] [--vulkan|--gl] [--raster]`
  * `--city-hour <h>` start hour, `--city-rain <0..1>`, `--city-vehicles <n>`, `--city-peds <n>`, `--city-seed <n>`
  * `--city-in-car`, `--city-player <x> <z>`, `--city-lineup` (vehicle model row), `--city-editor`, `--city-soak`

## Explore mode
| Key | Action |
| --- | --- |
| W A S D | run (on foot) / throttle-brake and steer (in the car) |
| Left Shift | sprint |
| Left Alt | walk |
| Space | jump (on foot) / handbrake (in the car) |
| Left Ctrl | crouch |
| F / controller Y | drive a stopped vehicle, or leave through a clear door once stopped |
| Alt+F / LB+Y | request a passenger seat |
| Right mouse / right stick | orbit, with camera-facing movement on foot while holding right mouse |
| V | toggle mouse capture |
| C / right-stick click | first person on foot |
| E / controller X | pick up or drop a supported light object |

## Anywhere in the city app
| Key | Action |
| --- | --- |
| Esc / F10 | back to the menu |
| F6 | City Editor window |
| F7 | statistics overlay |
| F8 | showcase timeline preview and keyframe editor |

## Modes
* **Explore**: third person on foot, driving a supported traffic vehicle, or riding in an AI vehicle.
* **Cinematic Showcase**: six camera-path shots (sunrise, noon, aerial, sunset, night, rain), loops.
* **Benchmark**: fixed 40 s route, prints frame statistics.
* **City Editor** (F6): select / move, place road, delete, add destination, toggle signal, split road, undo / redo, validate, apply, save, load. Mouse picking has **not** been verified by an automated test (see LIMITATIONS.md).
