# Audio listening test (human assessment)

The objective tests (`MAGE_AudioSignalTests`, `MAGE_AudioTests`) measure levels, delays, spectra and
timing. They cannot tell whether MAGE *sounds* right. Nobody has listened to it yet: the development runs
used a silent output. This procedure is for a person with headphones.

## 1. Generate the recordings

```powershell
./build/bin/Release/MAGE_AudioSignalTests.exe --capture listening
```

This writes 15 stereo WAV files (48 kHz, 16-bit) into `listening/`, rendered by the real mixer with the
binaural (headphone) spatializer. They are deterministic: the same build always produces the same files.

Use closed or open headphones (not speakers: binaural cues need headphones), at a comfortable fixed
volume, in a quiet room. Play each file at least twice.

## 2. What each file should sound like

Score each item: **2** clearly as described, **1** recognisable but weak or odd, **0** wrong or absent. Note
anything unpleasant (clicks, zipper noise, distortion, pumping).

| File | Scenario | Listen for | Score | Notes |
| --- | --- | --- | --- | --- |
| 01_circle_horizontal | music circles your head once in 8 s, starting in front, going right | front → right ear → behind (duller) → left ear → front; smooth, no jumps or clicks | | |
| 02_elevation_sweep | noise rises from below to above, in front of you | some sense of rising, brighter as it goes up; elevation is the weakest cue of a generic HRTF, so "a change in colour" counts as 1 | | |
| 03_distance_walk_away | music walks from 2 m to 60 m away | steady fade with distance, getting slightly duller far away; no steps in level | | |
| 04_car_pass_doppler | a car passes 4 m to your right at 90 km/h | engine approaches from front-right, pitch drops as it passes, recedes behind | | |
| 05_wall_occlusion_walk | you walk sideways past a wall with music behind it | clear → muffled and quieter behind the wall → clear again, transitions smooth | | |
| 06_rain_outdoor_to_indoor | heavy rain, you walk into a room with a radio | rain around you, then muffled once inside; the radio sounds like it is in a room | | |
| 07_impulse_outdoor / 07_impulse_room | one click outdoors, one in a room | outdoor: a short click with little tail; room: a click with a clear reverberant tail | | |
| 08_footsteps_materials | 4 steps each on concrete, asphalt, wood, metal, grass, gravel, snow, carpet | each group distinguishable; wood hollow, metal ringing, grass swishy, gravel crunchy, snow soft crunch, carpet dull | | |
| 09_flash_then_thunder | a click marks a lightning flash 1.3 km away | silence of about 3.8 s, then rolling thunder from the front-right | | |
| 10_tires_dry_then_wet | a car at 60 km/h nearby; the road turns wet half way | dry rumble, then an added hiss / spray sound | | |
| 11_cone_rotation | a loudspeaker in front turns around once | loud and bright when facing you, quieter and duller when facing away | | |
| 12_many_emitters_limited | 48 loud sources at once (1 s) | loud but **not** distorted or crackling (the limiter holds the output below full scale) | | |
| 13_underwater_dip | music nearby, you dive under water from 3 s to 6 s | sudden strong muffling with a bubbly bed, then clear again | | |
| 14_wind_rising | wind rising from calm to a gale over 8 s | gusty, growing wind bed, not a static hiss | | |

**Pass mark** (proposal): no 0 scores in 01, 03, 04, 05, 06, 09, 12, 13; at least 22 of 30 points overall.

## 3. In the engine (live device)

Run with sound on a machine with headphones:

```powershell
./build/bin/Release/MAGE_Runtime.exe --env-demo
```

1. Stand in the street with your back to the shop and turn the camera (right mouse button): the radio
   should stay put in the world.
2. Walk around the shop outside: the radio is dull through the walls and clear at the door (west side).
3. Walk inside: the street ambience drops, the radio gets the room's reverb. Walk out: the reverb fades.
4. F5 until rain, then thunderstorm: rain bed, wind gusts; F8 for a flash with delayed thunder.
5. Walk on asphalt, the park grass and the gravel path on the hill: different footsteps; walk through a
   puddle.
6. F at the car, drive through the wet street: engine follows the throttle, hiss on wet road, screech in a
   hard turn on a dry road.
7. Walk into the pond (west park): splash, then muffled under water.
8. F9 shows the audio debug view (green = clear path, red = occluded, grey = virtual voice).

Record any problem with the time of day, weather, place and what you heard.

## 4. Result

| Date | Listener | Headphones | Score | Pass | Problems found |
| --- | --- | --- | --- | --- | --- |
| | | | | | |

Until this table has an entry, the audio quality of MAGE is **unverified by listening**.
