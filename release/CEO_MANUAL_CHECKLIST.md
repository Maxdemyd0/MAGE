# CEO manual checklist (things an automated run cannot judge)

Tick on the final integrated build. Nothing here has been verified by the engineering sessions.

## Launch
- [ ] Windows: double-click `Launch_Metropolis.bat` -> the city menu appears; Explore starts on Main Street.
- [ ] Menu -> Cinematic Showcase plays about 86 s and loops without a visible hitch.

## Audible output (nobody has listened to the city)
- [ ] Engine loop of the car rises / falls with speed; the horn is audible when held up.
- [ ] Footsteps / ambience: **not implemented for city events** (expected to be silent or generic).
- [ ] No crackling, no stuck loop after leaving the car or going to the menu.

## Physical gamepad (only keyboard input was exercised in the city)
- [ ] Left stick moves, right stick orbits the camera, A jumps, Y/F enters and exits the car, triggers drive.
- [ ] Gamepad hot-plug does not break keyboard control.

## Subjective visual quality
- [ ] Day, sunset, night and rain look acceptable (flat-colour procedural art - expect a stylised prototype).
- [ ] Night streets show light pools from lamps and headlights (Vulkan path; the GL fallback has none).
- [ ] Wet roads in rain look glossy rather than flat.
- [ ] Watch `release/video/metropolis_cinematic_86s.mp4`: is it good enough to show an investor?
- [ ] Dark edges from ambient occlusion around windows are not distracting (compare with `--city-no-post`).
- [ ] Car and pedestrian motion looks natural (no sliding, popping when streaming in).
- [ ] Camera: no clipping through walls on foot; chase camera in the car feels right.

## Behaviour
- [ ] Traffic stops for you at crosswalks / you can bump AI cars without crashes.
- [ ] Enter a stopped AI car, drive, leave; the AI resumes driving it.
- [ ] Run 10+ minutes in Explore: frame rate stable, no memory growth you can see in Task Manager.
- [ ] City Editor (F6): draw a road with the mouse, Apply, undo (mouse picking is untested by automation).

## Linux
- [ ] `./launch_metropolis.sh` on a real Linux GPU machine (only a software-rendered container was tested).
