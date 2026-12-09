# City audio - listening checklist (for a human; nothing here has been listened to)

The tests (`MAGE_CityAudioTests`, ctest `city_audio`) measure level, left/right balance, distance attenuation, voice limits and virtualization on audio rendered offline through the real `AudioEngine`. They do **not** judge how it sounds. All sounds are synthesized by this project (no recordings).

## Captured samples (this folder; regenerate with `MAGE_CityAudioTests --capture docs/m3/city_audio`)
| File | Listen for | OK? |
| --- | --- | --- |
| `tyres_right_dry.wav` | tyre roll clearly on the right | [ ] |
| `tyres_right_wet.wav` | audibly "wetter" than dry, on the right | [ ] |
| `pass_by_and_brake.wav` | car crosses left to right, then one brake squeal | [ ] |
| `horn_front_left.wav` | a car horn, front left, not harsh | [ ] |
| `footsteps_asphalt/concrete/grass/gravel.wav` | four distinct, believable surfaces | [ ] |

## In the running city (headphones; `Launch_Metropolis.bat`)
- [ ] Traffic is audible and follows direction as cars pass.
- [ ] Engines brighten when accelerating and dull when coasting.
- [ ] Brake squeals and horns happen when they should and are not annoying or constant.
- [ ] Footsteps change between pavement, road, park grass and beach; wet layer in rain.
- [ ] Rain and wind are audible in rain; the distant traffic bed rises with traffic.
- [ ] Sounds behind buildings are muffled (occlusion); downtown has some street reverb.
- [ ] No clicks, dropouts, stuck loops after mode changes or city rebuild (F6 apply).
- [ ] Overall mix: nothing drowns the rest.

## Not implemented
Voice / pedestrian chatter, tyre skid on hard cornering, per-vehicle-type engine timbres, surface-specific tyre noise (only dry / wet).
