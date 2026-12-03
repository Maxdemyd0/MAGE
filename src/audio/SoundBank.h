// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - built-in procedural sound bank.
//
// Every sound is synthesized at start-up (deterministic, ~1 s of CPU on one thread for the whole bank)
// and registered under a "mage://" name, so environmental audio works without shipping audio files.
// Games override any of them by registering their own sound under the same name, or by pointing the
// environment configuration at files.
//
//   mage://footstep/<surface>/<0..3>   concrete asphalt wood metal grass dirt gravel water snow carpet glass
//   mage://footstep/wet/<0..3>         splash layer for wet surfaces
//   mage://rain_loop  mage://wind_loop  mage://thunder/<0..2>  mage://city_loop  mage://birds_loop
//   mage://crickets_loop  mage://water_lap_loop  mage://underwater_loop  mage://splash/<0..2>
//   mage://engine_loop (60 Hz firing at pitch 1 = 1800 rpm)  mage://tire_roll_loop  mage://tire_wet_loop
//   mage://tire_skid_loop  mage://radio_loop  mage://impact/<0..2>  mage://tone_loop (1 kHz test tone)

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mage {

class AudioEngine;

struct SynthSound {
    std::string name;
    std::vector<float> samples; // mono, 48 kHz
    bool loop = false;
};

MAGE_API std::vector<SynthSound> SynthesizeSoundBank(uint32_t sampleRate = 48000);
MAGE_API int RegisterBuiltinSounds(AudioEngine& audio); // returns the number registered
MAGE_API const std::vector<std::string>& FootstepSurfaces();

// 16-bit PCM WAV writer (tools and tests).
MAGE_API bool WriteWav(const std::filesystem::path& file, const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate);

} // namespace mage
