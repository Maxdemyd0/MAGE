# Project Metropolis - known limitations

1. **Art**: everything is procedural, low-poly, flat per-triangle colour (5 bits per channel), no textures, no baked lighting. Looks like a stylised prototype, not shipped-game art. Some shop awnings look like floating slabs from some angles.
2. **Lights**: real local lights need the Vulkan display path; on OpenGL the lamps/headlights are emissive geometry only. Hard cap 256 lights per frame.
3. **Editor**: the window builds and the model is tested (131 checks) and the live rebuild is exercised, but mouse picking / dragging / road placement was never driven automatically; treat as unverified.
4. **Physics**: AI agents are sim-driven; their kinematic bodies are teleported each frame, so hitting an AI car transfers no momentum. No ragdoll. Water has no collider (walking into the sea is possible). Kerbs are visual only.
5. **Audio**: city events exist but the audio engine is not driven by them.
6. **Pedestrians** use a 7-part articulated figure, not the engine's rigged character path.
7. **Streaming**: entity streaming only. All ~1970 static entities exist for the session; not suited to a large city yet.
8. **Rebuild memory**: every city rebuild (editor Apply, soak) uploads the meshes again and the mesh library has no removal, so repeated rebuilds grow memory. See BENCHMARK_REPORT.md for the measured effect.
9. **Platforms**: only Windows was run. The Linux script is untested; macOS not attempted.
10. **Chase camera** in the car has no collision test.
11. **Autowalk** enter-car test is timing dependent after kinematic AI bodies were added; use `--city-in-car --autodrive` for driving captures.
12. GL screenshots are not bit-identical to Vulkan (0.3-1.0/255 mean difference; rain is random).
