# Environment, weather, water, vegetation and spatial audio

Milestone 2 turns MAGE's static 3D world into a "3.5D" one: the world is still three-dimensional, but its
physical, visual and acoustic state now evolves over time, and each system reads what the others changed.
Rain wets the roads, wet roads lose grip and sound different, puddles dry in the afternoon sun, and the
rain bed goes quiet when you walk under a roof.

This document covers the architecture, the simulation model, the audio engine, the C# API, the editor panel,
quality settings, renderer support (raster and path traced), known limitations and the demonstration scene.

## Architecture

```
            EnvironmentSystem (src/environment)                        consumers
  world clock -> sun, moon, stars, temperature                 Renderer (raster)  sky, fog, wet/snowy materials,
  weather presets + transitions + weather volumes ------->                        water, vegetation, particles
  lightning (Poisson)          -> strikes ------------------>  Path tracer        field buffer, overcast sky, trees,
  surface field: 2 m cells in 32 m chunks, persistent                             wave-animated water, overlay
     sky exposure + material (static collision raycasts)       EnvironmentAudio   rain, wind, thunder, ambience,
     water film, puddles, snow, surface temperature                               water, footsteps, vehicles
  water bodies: level (rain in, evaporation out), waves       Physics            tire grip per wheel, shoe grip,
  vegetation placement (field surfaces + areas), tree bodies                      buoyancy, tree trunks
  EnvRenderSettings (per frame)                                C#                 WorldClock, Weather, Audio
```

| Piece | Files |
| --- | --- |
| Simulation, configuration, persistence | `src/environment/Environment.h/.cpp`, `EnvironmentConfig.cpp` |
| Water physics (buoyancy, entry / exit events) | `src/environment/WaterPhysics.h/.cpp` |
| Environment audio orchestration | `src/environment/EnvironmentAudio.h/.cpp` |
| Spatial audio engine | `src/audio/AudioEngine.h/.cpp`, built-in sounds `src/audio/SoundBank.h/.cpp` |
| Engine glue (surfaces, footsteps, vehicles, listener, render input) | `src/core/EngineEnvironment.cpp` |
| Raster environment path | `src/renderer/RendererEnvironment.cpp`, `src/renderer/EnvironmentShaders.h` |
| Renderer input | `src/renderer/EnvironmentRender.h` |
| Path tracer weather | `src/raytracing/PathTracer.cpp`, `shaders/common.glsl`, `shaders/pathtrace.comp`, `shaders/atmosphere.glsl` |
| Worker pool | `src/core/JobSystem.h/.cpp` |
| Authoring panel | `src/tools/EnvironmentPanel.h/.cpp` (editor window, runtime F11) |
| Demonstration | `src/scene/EnvironmentDemo.h/.cpp`, `assets/demo/environment/`, `tools/make_environment_demo.py` |

Everything advances in **game time** (`clock.timeScale` game seconds per real second) and is independent of
the frame rate: one update of 1 s equals one hundred updates of 10 ms (tested).

### ECS components

| Component | Purpose |
| --- | --- |
| `SurfaceComponent` | Surface material id of a static body (wetness, puddles, snow, grip, footsteps, acoustics). Set from `SpawnDesc::surface` or the sector field `"surface"`. |
| `AudioSourceComponent` | A sound that follows the entity; the emitter is created on the next frame and destroyed with the entity, so sectors can stream it in and out safely. |
| `AudioListenerComponent` | The listener follows this entity instead of the camera (the demo puts it on the player, so "indoors" follows the character). |
| `ParticleEmitterComponent` | Smoke, sparks, mist, splashes or dust emitted at the entity. |
| `CharacterComponent` (extended) | Footstep distance and water depth at the feet. |

## Simulation model

### Clock, sun and moon

* Solar position from the day of year, latitude and time (declination + hour angle). +X is east, +Y up, +Z north.
* Sun colour: Kasten-Young air mass with Rayleigh (680 / 550 / 440 nm) and aerosol optical depth, so sunsets redden.
* Moon: follows the sun by its phase (29.53 days), illumination `(1 - cos 2*pi*phase) / 2`. Stars appear below -4 deg
  sun elevation and fade behind clouds.
* Air temperature: daily mean + diurnal cosine peaking at 15:00 (damped by clouds) + weather offset - rain cooling.

### Weather

A weather is a continuous state (`WeatherState`: cloud cover, cloud darkness, precipitation mm/h, fog 1/km,
wind speed / direction / gustiness, lightning rate, temperature offset, humidity). Presets: clear, partly cloudy,
overcast, rain, heavy rain, thunderstorm, snow, fog. Transitions blend with a smoothstep over game time; starting a
new transition mid-way starts from the current blend, so rapid changes never jump (tested with a new weather every
frame). `WeatherVolume`s override the weather inside a box with a blend margin (fog banks, a snowy hill).
Precipitation falls as snow below about 0.5 C (linear mix between -0.5 and 1.5 C). Automatic weather picks a new
preset every `autoWeatherMinutes` (randomised).

Lightning is a Poisson process: each frame `Poisson(rate x gameDt / 60)` strikes, 250 m - 3 km away. The flash is
immediate and decays in real time; the audio schedules thunder `distance / 343 m/s` later, sample accurate.

### Surface field

The world is divided into 2 m cells (configurable) grouped in 32 m chunks. A chunk samples, once, the highest static
surface of each cell with a downward raycast (tree trunks are skipped) and its material, plus a smooth "low spot"
noise that decides where puddles can form. Each cell then integrates:

| Quantity | Model |
| --- | --- |
| Surface temperature | relaxes (30 min) towards air temperature + solar heating x (1 - albedo) - wind and evaporative cooling |
| Rain | adds `P x (1 - snow fraction)` mm/s |
| Snow | settles when the surface is <= 0.5 C, scaled by the material's snow retention; otherwise melts on contact |
| Melt | absorbed sunlight (snow albedo 0.8) / latent heat of fusion + degree-day term + warm rain |
| Evaporation | Penman-style: vapour pressure deficit x (1 + 0.5 x wind) + radiation term; slower under snow |
| Infiltration and run-off | soaks in at the material rate; anything above film + puddle capacity runs off (90 s) |

Wetness is the film saturation (0..1), puddles are the water above the film (mm), friction comes from the material's
dry / wet / snow / ice values plus aquaplaning above 2 mm. Cells only describe the top surface, so floors under a
roof stay dry, and the renderer lets walls take the weather of the cell in front of them.

**Level of detail and persistence.** Chunks within `nearRadius` update every `nearInterval` real seconds, the rest of
the active area every `farInterval`, in parallel on the job system. Chunks beyond the field radius go dormant but keep
their state; when they come back they catch up by integrating the recorded weather history (one sample per 5 game
minutes, 7 game days). Dormant chunks that are dry and have not been visited for two game days are forgotten, which
bounds memory. Because the field is keyed by world position, sector unloading and reloading does not lose it
(tested: geometry removed and recreated, the water is still there). `EnvironmentSystem::SaveState` / `LoadState`
store the clock, weather, water levels and every non-neutral chunk.

### Water bodies

Lakes, rivers and oceans are rectangles with a rest level and a bottom. Waves are four Gerstner waves derived from
the wind (fetch-limited for lakes and rivers, wind-sea for the ocean) plus the river flow. Rain raises the level
(`catchment` x rainfall, up to `maxRise`), evaporation lowers it. `WaterPhysics` applies Jolt's buoyancy impulse to
every moving body inside a body of water, with the buoyancy factor computed from the body's real density (a 500 kg/m^3
crate floats half submerged, steel sinks; tested), the local wave plane as surface and the flow as fluid velocity. It
also reports entry / exit events (splash sound and particles) for bodies and characters. Characters wade slower in
deep water.

### Vegetation

Layers (grass, bush, tree) are placed deterministically from cell hashes: grass automatically on every surface whose
material has `vegetation: true`, bushes and trees in `VegetationArea`s. Trees get static cylinder bodies (tagged so
the field ignores them); the navigation mesh sees them. The renderer draws all layers with GPU instancing, culled per
32 m cluster, with distance thinning of grass, a lower-detail canopy beyond 110 m, and procedural wind that grows with
the wind speed and gusts.

## Spatial audio engine

```
emitter (ma_sound: decoded / streamed / async, resampled for pitch + Doppler)
  -> voice node: distance + cone gain, occlusion low-pass, air absorption,
                 binaural HRTF (headphones) or pairwise panning (speakers), reverb send
     |- dry  -> bus (Music, Effects, Ambience, Voice, UI, Vehicles, Footsteps)
     '- send -> reverb (Freeverb + pre-delay, parameters blended from acoustic zones)
  buses + reverb -> master low-pass (underwater) -> device / null sink / offline render
```

* **Formats:** WAV, FLAC, MP3, OGG Vorbis (miniaudio + stb_vorbis); mono or stereo; files above 2 MB stream from disk,
  smaller ones decode (asynchronously by default). Built-in procedural sounds are registered under `mage://` names.
* **Spatialisation:** binaural on stereo output, using the Brown-Duda spherical-head model (Woodworth interaural delay
  per ear, head-shadow filter, a pinna reflection for elevation, rear treble loss). This is a parametric HRTF, not a
  measured (SOFA) one. Multichannel outputs use pairwise constant-power panning over the speaker angles.
* **Distance and direction:** inverse, linear, exponential or custom attenuation curves (all fade to silence at the
  maximum distance), sound cones with an outer gain and low-pass, Doppler from listener and source velocities,
  area emitters (the sound comes from the box's closest point, enveloping when inside).
* **Environment:** occlusion queries (a budget per frame, round robin) trace the collision world: each wall passes its
  material's transmission and dulls the sound; paths over and around obstacles let part through (diffraction
  approximation). Acoustic zones set the reverb (presets or `auto`, measured from the surrounding materials), and
  `outdoor` emitters (rain, wind, city) are attenuated and low-passed while the listener is inside a zone or under a
  roof.
* **Voices:** emitters beyond `maxRealVoices` (by priority, then audibility) or below -62 dB are virtualised: their sound
  is released and a virtual cursor keeps time, so they resume at the right sample (tested).
* **Timing:** sample-accurate loop regions and delayed starts (thunder). The main thread only writes atomics; all mixing
  runs on the audio thread. The engine reports the average and peak mix time per callback and how many callbacks ran
  longer than their period.

### What plays automatically

| Source | Behaviour |
| --- | --- |
| Rain, wind | beds around the listener, volume from the weather, muffled under roofs and indoors |
| Thunder | after every flash, delayed by distance / 343 m/s |
| Birds / crickets / city | birds by day in calm weather, crickets at warm calm nights, a city bed always |
| Water | lapping along every water body, louder in wind; splashes on entry; muffled mix under water |
| Footsteps | every stride and on landing, by the material under the feet; puddle and snow variants and a wet layer |
| Vehicles | engine (rpm, load opens the low-pass, directional cone), tire roll, wet hiss from the road water, skid squeal from wheel slip |
| Placed sounds | from the environment config or sectors, optional day / night filter |

## Rendering

| Feature | Raster (OpenGL 4.6 / 4.1) | Path traced (Vulkan RT) |
| --- | --- | --- |
| Sky | single-scattering atmosphere, cloud layer, stars, moon with phase | physically based atmosphere LUTs + overcast cloud deck blend |
| Sun / moon light | sun by day, moon by night (one directional light) | sun NEE; night sky radiance follows the moon (no moon disc light) |
| Lamps at night | emissive only (no point lights in raster) | lit by emissive light sampling |
| Wet / puddles / snow | per pixel from the field texture, rain ripples in puddles | per hit from the field buffer: darker albedo, clear-coat water film, snow |
| Fog | ray-marched in-scattering with sun shadows (light shafts), height fog, up to 8 fog volumes | aerial perspective with haze from fog / rain; fog volumes are raster only |
| Water | Gerstner waves, refraction, screen-space reflections, absorption by depth, shore foam, underwater fog | wave-animated grid (BLAS rebuilt like a skinned mesh), smooth thin-walled dielectric |
| Vegetation | instanced grass, bushes, trees with wind, LOD and cluster culling, shadows | trees and bushes within 160 m as instances (static, no wind); grass in the raster overlay |
| Particles | GPU compute (rain streaks, snow, ripples, splashes, smoke, mist, sparks, dust), soft | raster overlay, depth-tested against a depth pre-pass |
| Lightning | sky, clouds and ambient flash | sky flash + night sky boost |

Weather changes restart the path tracer's temporal accumulation only when they change noticeably (cloud cover,
darkness and lightning are quantised; the surface field at most a few times per second).

The raster environment path renders into an HDR target without MSAA (the basic path keeps 4x MSAA). GPU particles need
OpenGL 4.3 compute shaders; on 4.1 drivers (macOS) precipitation and particles are disabled with a warning.

## Quality levels

| Setting | Low | Medium | High (default) | Ultra |
| --- | --- | --- | --- | --- |
| Surface field radius / near radius (m) | 96 / 40 | 128 / 52 | 160 / 64 | 224 / 96 |
| Near / far update interval (s) | 0.25 / 1.0 | 0.15 / 0.75 | 0.1 / 0.5 | 0.05 / 0.3 |
| Grass density / distance (m) | 0.35 / 35 | 0.6 / 50 | 1.0 / 70 | 1.5 / 110 |
| Tree distance (m) | 200 | 300 | 400 | 600 |
| Particles | 8 k | 24 k | 64 k | 128 k |
| Volumetric steps | 12 | 20 | 32 | 48 |
| Water reflections | sky | SSR | SSR | SSR |
| Audio voices | 24 | 32 | 48 | 64 |

`--quality low|medium|high|ultra`, `EnvironmentSystem::SetQuality`, or the environment panel.

## Configuration

An environment is a JSON file (`--environment <file>`, default `assets/environment/default.json` when it exists):

```json
{ "climate": { "latitude": 40, "dayOfYear": 172, "meanTemperature": 17, "diurnalRange": 9 },
  "clock": { "timeOfDay": 12.0, "timeScale": 30 },
  "weather": "clear", "autoWeather": false, "transitionMinutes": 10, "quality": "high",
  "materials": [ { "name": "cobblestone", "frictionWet": 0.6, "footsteps": "gravel", "puddleCapacity": 9 } ],
  "water": [ { "name": "Pond", "type": "lake", "min": [-34, 4], "max": [-18, 20], "surfaceHeight": -0.35, "bottomHeight": -2.2 } ],
  "vegetationAreas": [ { "layer": "tree", "min": [-47, -46], "max": [-12, 2], "densityScale": 2 } ],
  "fogVolumes": [ { "name": "Mist", "min": [-36, -0.5, 2], "max": [-16, 1.6, 22], "density": 0.02 } ],
  "weatherVolumes": [ { "name": "Hill", "min": [0, 0, 0], "max": [50, 100, 50], "weather": "snow", "blend": 15 } ],
  "sounds": [ { "name": "Birds", "file": "mage://birds_loop", "position": [-30, 6, -20], "area": [16, 4, 22], "timeOfDay": "day" } ],
  "acousticZones": [ { "name": "Shop", "min": [14, 0, -6], "max": [26, 4, 6], "preset": "auto" } ],
  "particles": [ { "name": "Chimney", "kind": "smoke", "position": [30, 23, 30], "rate": 10 } ] }
```

Sector files accept the same lists under `"environment"` (positions relative to the sector centre); they are added
when the sector loads and removed when it unloads. Entities accept `"surface": "<material>"` and
`"sound": "<file>"` (`"soundVolume"`, `"soundRange"`). Built-in materials: concrete, asphalt, brick, wood, metal,
glass, grass, dirt, gravel, water, fabric, foliage.

## C# API

```csharp
using System;
using Mage;

public sealed class StormDirector : Entity
{
    private SoundEmitter? _siren;

    public override void OnCreate()
    {
        WorldClock.TimeOfDay = 19.5f;          // hours
        WorldClock.TimeScale = 60f;            // one game minute per second
        Weather.Set(WeatherType.Thunderstorm, transitionGameSeconds: 600f);
        _siren = Audio.PlayAt("sounds/siren.ogg", Position, volume: 0.8f, loop: true, maxDistance: 200f);
        SetSurface("metal");                   // this entity's collision is metal for footsteps and grip
        AttachSound("mage://radio_loop", 0.6f, range: 30f);
    }

    public override void OnUpdate(float dt)
    {
        SurfaceInfo road = Weather.Surface(Position);
        if (road.PuddleMm > 2f) Log.Info($"Aquaplaning risk: grip x{road.Grip:F2}");
        if (Weather.Water(Position).Inside) Log.Info("Under water");
        if (_siren != null) _siren.Pitch = 1f + 0.05f * MathF.Sin(WorldClock.TimeOfDay * 100f);
    }
}
```

Also available: `Weather.Rain`, `Snow`, `Wind`, `Temperature`, `Humidity`, `Visibility`, `GroundWetness`,
`LightningFlash`, `Weather.Lightning(position)`, `WorldClock.SunDirection`, `IsNight`, `DayOfYear`,
`Audio.PlayFlat`, `Audio.SetBusVolume`, `Audio.ListenFromCamera`, `Entity.MakeAudioListener`, and the v1
`Audio.Play` / `Audio.Stop` handles.

## Editor

**Window > Environment** in the editor, or **F11** in the runtime. New objects are placed at the camera target.

* **Time**: time of day, speed, pause, day of year, latitude, mean temperature.
* **Weather**: presets with a transition time, automatic weather, a custom weather (every parameter, optionally live),
  a lightning button.
* **Atmosphere and quality**: haze, sun intensity, night brightness, quality level, automatic grass.
* **Water**: add a lake (size, depth), edit level, waves, flow, turbidity, absorption; see the rain-raised level.
* **Vegetation**: plant a layer over an area, list and remove areas, layer colours.
* **Sounds and acoustics**: bus volumes, place built-in sounds, add acoustic zones (presets or `auto`), mix levels of
  rain / wind / ambience / thunder / footsteps / vehicles.
* **Volumes and particles**: fog volumes, snow (weather) volumes, particle emitters.
* **Surface materials**: porosity, film and puddle capacity, grip (wet, snow, ice), sound transmission and absorption.
* **Debug and statistics**: surface field / volume visualisation, audio emitters (green clear, red occluded, grey
  virtual) and zones, field, vegetation, particle and audio statistics.
* **Save / load** the configuration as JSON under `assets/` (no native recompilation).

## Demonstration

```powershell
./build/bin/Release/MAGE_Runtime.exe --env-demo
./build/bin/Release/MAGE_Runtime.exe --env-demo --autoplay --screenshot demo.bmp   # ~2 min, logs + a screenshot per step
```

Four streamed sectors (regenerate them with `python tools/make_environment_demo.py`): a north-south street with
sidewalks, lamp posts and crates; an enterable shop with a radio and an `auto` acoustic zone; tall buildings; a park
with trees, bushes, grass, a pond with mist; an east-west cross street with a garage (garage reverb) and an office with
a smoking chimney; a grassy hill (terrain elevation) with a gravel path; a plaza with a fountain. You start on foot
next to the car.

Interactive keys: **F5** next weather, **F6** +2 hours, **F7** time speed (1x / 60x / 600x), **F8** lightning,
**F9** audio debug, **F10** surface debug, **F11** environment panel, **F** enter / leave the car.

The autoplay timeline: dry noon street -> clouds -> rain -> wet roads and puddles (time x240) -> wind -> driving on
wet asphalt (grip, tire audio) -> thunderstorm (flash, then thunder) -> into the shop (outdoor sound muffled, shop
reverb) -> rain stops -> evaporation (time x900) -> night. Each step logs time, sun, weather, surface state and grip
under the player, area wetness and puddles, tire grip, the audio zone, indoor state, the rain bed's level and what
reaches the listener, voices, thunder, footsteps and lightning.

### Manual verification (what tests cannot judge)

Automated tests check numbers, not how things look or sound. To judge quality, with headphones:

1. Start `--env-demo` (windowed, with sound), press F7 twice (600x) and watch a full day: sunrise colour, noon,
   sunset, stars and moon, then press F7 to slow down.
2. F5 to rain: streaks should slant with the wind, puddles should form in patches with ripples, the street should
   darken; trees and grass should sway harder as the wind rises.
3. Walk (WASD) on asphalt, grass, gravel (hill path) and through puddles: footstep sounds should change.
4. Walk into the shop: the rain should become muffled and the radio should sound like it is in a room; walk around the
   shop outside and the radio should be dull through the walls and clearer at the door.
5. F8: the flash comes first, thunder about 3 s later.
6. Drive (F at the car) through the wet street and brake: longer stopping distance than dry; the tire hiss should rise
   with speed; screech in a hard turn on dry roads.
7. Walk into the pond: splash, muffled sound under water, blue-green fog.
8. F3 to compare raster and path traced in every step.

## Known limitations

* The raster renderer has a single directional light (sun or moon); street lamps are emissive but light nothing in
  raster. The path tracer lights from them.
* The raster environment path has no anti-aliasing (the HDR target is not multisampled).
* Path traced water is a real dielectric (exact Fresnel, Snell refraction, total internal reflection, Beer-Lambert
  absorption, single-channel volume scattering, refracted-sun lighting underwater). Limits: no caustics, the refracted sun
  assumes a flat surface, emitters underwater are not light-sampled, underwater views are noisy at low sample counts,
  and the traced surface lacks fine ripple detail. Fog volumes, precipitation and particles are raster-only (an overlay
  on path traced frames, with raster lighting).
* Grass, trees and bushes are path traced as instances (shared BLAS, wind as a per-instance shear, density thinned by
  distance, capped at 30000 grass instances). Grass beyond the quality grass distance is not traced; the raster path
  draws grass itself.
* Wetness is per 2 m cell (top surface only); vertical walls take the weather of the cell in front of them. Overhangs
  smaller than a cell are approximated.
* Dormant chunks catch up from the global weather history, not the weather of their own region (weather volumes are
  ignored for them).
* The HRTF is parametric (spherical head), not measured; no SOFA loading. Occlusion uses collision geometry, so open
  doors and windows count only if the collision has openings.
* Snow does not deform or add geometry; vehicles do not leave tracks.
* Only one listener.
* Rain falls everywhere within the precipitation box around the camera (it stops at roofs via the field heights, but
  not at overhangs smaller than a cell).
