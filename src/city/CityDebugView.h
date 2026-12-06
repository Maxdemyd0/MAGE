// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Renderer-independent debug views of the living city, drawn on the CPU:
//  * RenderTopDown: orthographic map with lanes, routes, signal states, agent states, destinations.
//  * RenderScene:   a small software rasterizer (z-buffer, 2x SSAA, per-vertex lighting, sky, fog,
//                   night lights, rain) that draws the generated city geometry and the agents'
//                   procedural models. It is a *preview* of the data the real renderer consumes -
//                   not a replacement for it - and exists so the district can be inspected and
//                   screenshotted without any GPU backend.
// Images are written as PNG (stored deflate; no external dependency).

#include "city/CityGeometry.h"
#include "city/CityWorld.h"

#include <string>

namespace mage::city {

struct CityImage {
    int width = 0, height = 0;
    std::vector<uint8_t> rgb;   // width * height * 3
    void Resize(int w, int h) { width = w; height = h; rgb.assign(static_cast<size_t>(w) * h * 3, 0); }
    void Set(int x, int y, glm::vec3 c);
    glm::vec3 Get(int x, int y) const;
};

bool WritePng(const std::string& path, const CityImage& img);

struct CityCamera {
    glm::vec3 position{0, 30, 0};
    glm::vec3 target{0, 0, 0};
    float fovYDegrees = 55.0f;
};

struct CitySceneSettings {
    float hour = 12.0f;          // time of day, 0..24
    float rain = 0.0f;           // 0..1
    int width = 1280, height = 720;
    int supersample = 2;
    bool drawAgents = true;
    bool drawSignals = true;
    bool drawLights = true;      // glow sprites for lamps / headlights at night
    float fogDensity = 0.0007f;
};

struct CityDebugOptions {
    bool lanes = true;
    bool connectors = true;
    bool routes = true;          // route of the focus vehicle(s)
    bool signals = true;
    bool pedStates = true;       // colour pedestrians by state
    bool vehicleStates = true;   // colour vehicles by state (moving / stopped / waiting / parked)
    bool destinations = true;
    bool crossings = true;
    bool buildings = true;
    int highlightVehicle = -1;
};

// Top-down map: world rectangle [min,max] mapped to the image (pixels per metre chosen by 'width').
CityImage RenderTopDown(const CityWorld& world, const CityGeometry* geometry, Vec2 min, Vec2 max, int width, const CityDebugOptions& opts = {});

CityImage RenderScene(const CityGeometry& geometry, const CityWorld* world, const CityCamera& camera, const CitySceneSettings& settings);

// Sun elevation (radians) and the sun/sky colours used by RenderScene for a time of day.
struct SkyState {
    glm::vec3 sunDir{0, 1, 0};   // direction towards the sun
    glm::vec3 sunColor{1.0f};
    glm::vec3 skyTop{0.3f, 0.5f, 0.9f}, skyHorizon{0.7f, 0.8f, 0.95f};
    float night = 0.0f;          // 0 day .. 1 night
};
SkyState ComputeSky(float hour);

} // namespace mage::city
