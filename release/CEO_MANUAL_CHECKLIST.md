# CEO manual checklist (things an automated run cannot judge)

Tick on the final build. Engineering has verified the automated behaviour (see `docs/MILESTONE3_REPORT.md`); nothing below has been judged by a human, and nobody has listened to the city audio.

Prepared build: `dist/` (see `release/README.md`), started with `Launch_Metropolis.bat`.

## Launch (2 minutes)
- [ ] Double-click `Launch_Metropolis.bat`: the styled menu appears over the orbiting city.
- [ ] Explore starts on Main Street; Cinematic Showcase plays about 86 s and loops without a visible hitch; Quit closes the app.

## Audio (use headphones; samples to compare against: `docs/m3/city_audio/`, checklist `docs/m3/city_audio/LISTENING_CHECKLIST.md`)
- [ ] Drive the car: engine pitch rises with speed and load; braking squeal on hard braking; AI traffic occasionally sounds its horn (the player car has no horn key).
- [ ] Tyre sound changes between asphalt and sand/paving; footsteps change with the surface.
- [ ] Walk away from a busy street: traffic ambience gets quieter and comes from the correct side (turn the camera).
- [ ] Rain (Settings, rain slider) is audible and wind changes with it; sound is muffled behind buildings.
- [ ] No crackle, no stuck loop after leaving the car, going to the menu or reloading the city.

## Gamepad (only keyboard was exercised on the city)
- [ ] Left stick moves, right stick orbits the camera, jump, enter/leave car and triggers for drive respond.
- [ ] Unplug and replug the pad: keyboard control still works.

## Visual quality (subjective)
- [ ] Day, sunset, night, rain: acceptable for a stylised prototype; no uniformly glowing windows, no excessive bloom.
- [ ] Buildings look varied (balconies, shutters, awnings, accent colours, curtains); trees vary in shape and colour; cars have different roofs and colours.
- [ ] Night streets show pools of light from lamps and headlights; wet roads in rain look glossy.
- [ ] Pedestrians near the camera walk with a rigged (skinned) animation (only on the gameplay branch build, see below); far ones are simple articulated figures.
- [ ] Watch `release/video/metropolis_showcase_88s.mp4`: is it good enough to show an investor? Look at the white flash just after the night to rain cut.

## Gameplay (only in a build with the gameplay branch merged; skip if the package says "without gameplay")
- [ ] Walk, run, jump, crouch; first and third person cameras do not clip through walls.
- [ ] Enter a car, drive, leave it; AI traffic reacts; crashes show darker bodywork and smoke at high damage.
- [ ] Carry and drop a crate; knocked pedestrians recover.
- [ ] Enter an AI car, drive, leave; the AI resumes driving it.

## Stability
- [ ] 10+ minutes in Explore: frame rate stable, Task Manager memory not climbing noticeably.
- [ ] Toggle path tracing (if your GPU supports it) while moving: no crash; note image quality (known weak: soft dark patches, smeared wet reflections).

## City Editor (F6)
- [ ] Draw a road with the mouse, split it, Apply, undo/redo, Save, Load. (Mouse picking is covered by an automated synthetic-pointer test; real-mouse feel is not.)

## Linux (separate guide)
- [ ] Follow `release/LINUX_LAPTOP_VERIFICATION.md` on the Ryzen laptop: Part A raster only; path tracing is not expected there.
