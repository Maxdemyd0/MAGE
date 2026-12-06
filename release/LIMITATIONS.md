# Project Metropolis - known limitations

1. **Art**: everything is procedural, low-poly, flat per-triangle colour (5 bits per channel), no textures, no baked lighting. Looks like a stylised prototype, not shipped-game art. Some shop awnings look like floating slabs from some angles.
2. **Lights**: real local lights need the Vulkan display path; on OpenGL the lamps/headlights are emissive geometry only. Hard cap 256 lights per frame.
3. **Editor**: the window builds and the model is tested (131 checks) and the live rebuild is exercised, but mouse picking / dragging / road placement was never driven automatically; treat as unverified.
4. **Physics**: Traffic-controlled vehicles are kinematic. Player takeover gives one vehicle a dynamic chassis with collision response. Off-lane cars require repositioning before AI can take them back. The local mannequin supports a constrained ragdoll. Water and kerb coverage remain limited.
5. **Audio**: Nearby pedestrian footsteps and vehicle impacts use spatial one-shots. The manual audible-output checklist is pending.
6. **Pedestrians** use a capped number of skeletal rigs near the camera and articulated low-poly figures at distance.
7. **Streaming**: entity streaming only. All ~1970 static entities exist for the session; not suited to a large city yet.
8. **Memory**: the 60-minute soak shows residual private-memory growth (+43 MB / 50 min after warm-up). Mesh upload caching fixed repeated-rebuild upload growth; longer large-world retention still needs work. See BENCHMARK_REPORT.md.
9. **Platforms**: Windows tested on real hardware. Linux build and launcher fallback were exercised in a software-rendered container; GPU display tests and real-GPU Linux are unverified. macOS not attempted.
10. **Chase camera** uses a swept sphere and damped recovery; tight vehicle geometry needs hands-on testing.
11. **Gameplay verification** uses `--city-gameplay-check` for traffic takeover, shared seating, AI ride, exit and ragdoll recovery. Physical controller validation is pending.
12. GL screenshots are not bit-identical to Vulkan (0.3-1.0/255 mean difference; rain is random).
13. **Gameplay integration approval**: gameplay is on the isolated feature branch and passed a full Debug and Release trial merge. It has not been merged into `main` pending device checks and director/CEO approval.
14. **Path tracing with the city** was exercised via the custom path-traced cinematic run; the 60-minute soak did not toggle it.
15. **Audio and physical gamepad** remain pending the manual checks in `docs/M3_GAMEPLAY_REPORT.md`.
