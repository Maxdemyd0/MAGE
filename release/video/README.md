# Real-time cinematic (87 s)

`metropolis_showcase_88s.mp4` (1280x720, 30 fps, no audio) is the engine's own Cinematic Showcase captured frame by frame from the running engine (`--record-frames`, a hidden window, 20 captures per second of wall clock with the real timing kept in the encode list). Build: main at the commit that introduced `--record-frames`, Release, Vulkan **raster** (the path tracer is not used for this capture), textured procedural city with image-based sky lighting.

```
MAGE_Runtime --city --city-mode showcase --city-clean --background --resolution 1280x720 --record-frames <dir> --quit-after 88
```

Shots: sunrise approach, Main Street at noon, district aerial, sunset, night, rain. Frame pacing in the file is the wall-clock pacing of the capture (about 20 captured frames per second, duplicated to 30 fps), so motion is slightly steppier than live play. It does not show the gameplay branch (`m3/gameplay`, not merged). Procedural low-poly art, not final quality, no audio track.
