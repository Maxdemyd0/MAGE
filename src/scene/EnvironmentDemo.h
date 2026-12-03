// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - the integrated environment demonstration (assets/demo/environment).
//
// Interactive: F5 next weather, F6 +2 hours, F7 time speed (1x / 60x / 600x), F8 lightning, F9 audio debug,
// F10 surface field debug. With 'autoplay' a reproducible ~2 minute timeline walks, drives and changes
// the weather and time, and logs what every system measured along the way:
//   dry noon street -> clouds -> rain -> wet roads and puddles -> wind -> driving on wet asphalt (grip,
//   tire audio) -> thunderstorm (flash, then thunder) -> walk into the shop (outdoor sound muffled)
//   -> rain stops -> evaporation -> night.

#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace mage {

class Engine;
class Testbed;

class MAGE_API EnvironmentDemo {
public:
    bool autoplay = false;
    std::string screenshotPrefix;   // autoplay: a .bmp per measurement (prefix_<n>.bmp)
    // Call after Engine::Init with config.sectorDirectory / environmentFile pointing at the demo.
    void Start(Engine& engine, Testbed& testbed);
    void Update(Engine& engine, Testbed& testbed, float dt);
    void DrawHud(Engine& engine);
    bool Finished() const { return m_finished; }
    const std::vector<std::string>& Report() const { return m_report; }

private:
    void Phase(Engine& engine, Testbed& testbed, const char* name);
    void Measure(Engine& engine, Testbed& testbed, const char* label);
    double m_time = 0.0;
    int m_phase = -1;
    int m_speed = 1;
    bool m_finished = false;
    std::string m_phaseName = "free play";
    std::vector<std::string> m_report;
    float m_maxFlash = 0.0f;
    float m_maxThunderDelay = 0.0f;
};

} // namespace mage
