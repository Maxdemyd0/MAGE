# Project Metropolis - feature matrix (honest status)

Status words: **Done** = implemented and exercised by running it; **Partial** = works with stated gaps; **Not done** = absent. "Verified" says how.

| Feature | Status | Verified by |
| --- | --- | --- |
| Road network, lanes, junction connectors, signals | Done | ctest `city` (15 suites) |
| Traffic (IDM car following, lane changes, parking, yielding) | Done | ctest `city`, 4-minute sim stress test, live in engine |
| Pedestrians (sidewalks, crossings, waiting, umbrellas in rain) | Done | ctest, live in engine |
| Deterministic sim + replay-style save/load | Done | ctest `city_integration` (state hash equal on replay). Not a mid-run snapshot |
| Procedural urban geometry (roads, buildings with trim, trees, lamps, parks, beach, water, curved roads) | Done | ctest + screenshots |
| Project Metropolis district (26 nodes / 41 roads, 212 buildings, ~723k triangles) | Done | engine run |
| Engine hookup (meshes, agents, signals, physics colliders, env time/weather) | Done | `MAGE_Runtime --city`, screenshots, benchmark |
| Vehicle models (greenhouse, windows, wheel arches, lights, 16 looks) | Done (procedural, low-poly) | `--city-lineup` screenshot |
| Real local lights (streetlamps, headlights, brake lights, signals, lit windows) | Done on the **Vulkan display path only** (GL path ignores them) | night screenshots |
| Day/night and rain, wet roads | Done | screenshots (`engine_wet_roads_night.png`) |
| Player on foot, physical city vehicle takeover, passenger ride and handback | Partial | `gameplay_city_gl`, `gameplay_city_vk`; off-lane handback requires repositioning |
| Third person, collision-aware chase, first person, authored showcase | Done | camera tests, gameplay checks, showcase run |
| Menu, Cinematic Showcase, Benchmark | Done | run |
| City Editor (validated model + in-engine window, live rebuild) | Partial | model: 131 checks; rebuild: `--city-edit-test`; mouse interaction **unverified** |
| Vulkan display path | Done (renderer session) | GL vs Vulkan captures within 1/255 mean difference |
| Path tracer with the city | Verified for a custom path-traced showcase sequence; the 60-minute soak did not toggle it | `docs/M3_GAMEPLAY_REPORT.md` |
| One-click launchers | Windows done; Linux launcher exercised only in a software-rendered container (Vulkan failed, OpenGL fallback worked) | `tools/docker/test-launcher.sh` |
| 60-minute city soak | Done; residual private-memory growth (+43 MB / 50 min after warm-up) | `docs/m3/city_soak_60min.csv`, `tools/analyze_soak.py` |
| Gameplay layer (characters, vehicle entry/exit, AI/player ownership, cameras, interactions) | Complete on `m3/gameplay`; latest trial merge builds and 21/21 tests pass, awaiting device checks and approval | `docs/M3_GAMEPLAY_REPORT.md` |
| Real-time cinematic (86 s) | Done; live showcase recording | `release/video/` |
| Audio from city events | Partial; footstep and impact events dispatch, audible output pending | `docs/M3_GAMEPLAY_REPORT.md` manual checklist |
| Skeletal pedestrians, ragdoll and vehicle damage feedback | Partial; constrained mannequin ragdoll and cosmetic damage; content validation remains | Gameplay tests and report limitations |
| Geometry chunk streaming (all static entities stay loaded) | Not done | fine for one district |
| Textures / baked lighting / authored art | Not done (procedural, flat colour) | - |
| Linux / macOS | Not verified | - |
