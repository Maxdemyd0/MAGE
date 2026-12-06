# Project Metropolis - known limitations

1. **Art**: everything is procedural, low-poly, flat per-triangle colour (5 bits per channel), no textures, no baked lighting. Looks like a stylised prototype, not shipped-game art. Some shop awnings look like floating slabs from some angles.
2. **Lights**: real local lights need the Vulkan display path; on OpenGL the lamps/headlights are emissive geometry only. Hard cap 256 lights per frame.
3. **Editor**: the window builds and the model is tested (131 checks) and the live rebuild is exercised, but mouse picking / dragging / road placement was never driven automatically; treat as unverified.
4. **Physics**: Traffic-controlled vehicles are kinematic. Player takeover gives one vehicle a dynamic chassis with collision response. Off-lane cars require repositioning before AI can take them back. The local mannequin supports a constrained ragdoll. Water and kerb coverage remain limited.
5. **Audio**: Nearby pedestrian footsteps and vehicle impacts use spatial one-shots. The manual audible-output checklist is pending.
6. **Pedestrians** use a capped number of skeletal rigs near the camera and articulated low-poly figures at distance.
7. **Streaming**: entity streaming only. All ~1970 static entities exist for the session; not suited to a large city yet.
8. **Rebuild memory**: mesh upload caching now limits repeated uploads during city rebuilds. A three-interval forced rebuild soak is in `docs/M3_GAMEPLAY_REPORT.md`; longer editor rebuilds and large-world retention still need validation.
9. **Platforms**: only Windows was run. The Linux script is untested; macOS not attempted.
10. **Chase camera** uses a swept sphere and damped recovery. Tight geometry still needs hands-on testing.
11. **Gameplay verification** uses `--city-gameplay-check` for traffic takeover, shared seating, AI ride, exit and ragdoll recovery. Physical controller validation is pending.
12. GL screenshots are not bit-identical to Vulkan (0.3-1.0/255 mean difference; rain is random).
