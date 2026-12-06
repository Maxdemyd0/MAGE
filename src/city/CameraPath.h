// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Camera path system + cinematic showcase sequencing. Pure data / maths (no engine dependency):
// Catmull-Rom splines over position, look-at target and field of view, shots with time of day and
// weather, fade-through-black transitions, JSON loadable. Used by the Showcase and Benchmark modes.

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>
#include <vector>

namespace mage::city {

struct CameraKey {
    float time = 0.0f;
    glm::vec3 position{0.0f};
    glm::vec3 target{0.0f, 0.0f, 1.0f};
    float fovDegrees = 60.0f;
    glm::quat rotation{1,0,0,0};
    bool useRotation = false;
    float focusDistance = -1.0f; // negative leaves renderer defaults alone
    float fStop = -1.0f;
};

struct CameraPose {
    glm::vec3 position{0.0f}, target{0.0f, 0.0f, 1.0f};
    float fovDegrees = 60.0f;
    glm::vec3 up{0,1,0};
    float focusDistance = -1.0f, fStop = -1.0f;
};

class CameraPath {
public:
    std::vector<CameraKey> keys;   // strictly increasing time
    bool loop = false;
    float Duration() const { return keys.empty() ? 0.0f : keys.back().time; }
    bool Valid() const;
    // Smooth pose at time t (clamped, or wrapped when looping).
    CameraPose Sample(float t) const;
};

struct ShowcaseShot {
    std::string name;
    CameraPath path;
    float hour = 12.0f, hourEnd = -1.0f;   // time of day; hourEnd >= 0 animates over the shot
    float rain = 0.0f;                      // 0..1
    bool trackPlayer = false;
    float duration = 10.0f;
    float fade = 1.0f;                      // seconds fading from / to black at both ends
};

struct ShowcaseState {
    int shot = 0;
    float localTime = 0.0f;
    CameraPose pose;
    float blackAlpha = 0.0f;   // 0 clear .. 1 black (transition overlay)
    float hour = 12.0f, rain = 0.0f;
    bool finished = false;
    bool trackPlayer = false;
};

class ShowcaseSequence {
public:
    std::vector<ShowcaseShot> shots;
    bool loop = true;
    float TotalDuration() const;
    ShowcaseState Evaluate(float t) const;
    // JSON: {"loop":true,"shots":[{"name":"..","hour":12,"hourEnd":14,"rain":0,"duration":12,"fade":1,
    //        "keys":[{"t":0,"pos":[x,y,z],"target":[x,y,z],"fov":60}, ...]}]}
    static bool Parse(const std::string& json, ShowcaseSequence& out, std::string* error = nullptr);
    static bool Load(const std::string& path, ShowcaseSequence& out, std::string* error = nullptr);
    std::string Serialize() const;
};

} // namespace mage::city
