// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Facade over the whole living-city simulation: road network + signals + traffic + pedestrians.
// Renderer independent. Typical use:
//     CitySim city;
//     city.LoadFile("city.json");              // or Load(CityDesc)
//     city.SetParallelFor([&](size_t n, size_t g, const auto& fn) { jobs.ParallelFor(n, g, fn); });
//     city.Populate(100, 200);
//     city.Update(dt);                         // every frame (or fixed step)
//     for (auto& v : city.Traffic().Vehicles()) draw(v.pos, v.heading);

#include "city/CityShared.h"
#include "city/PedestrianSim.h"
#include "city/TrafficSim.h"

#include <memory>

namespace mage::city {

struct CitySimConfig {
    uint64_t seed = 1;
    double startHour = 9.0;
    float timeScale = 60.0f;   // simulated seconds of clock per real second (60: 1 s = 1 min)
};

struct CityStepStats {
    double totalUs = 0.0, signalsUs = 0.0, pedsUs = 0.0, trafficUs = 0.0;
};

class CitySim {
public:
    bool Load(const CityDesc& desc, const CitySimConfig& cfg = {}, std::string* error = nullptr);
    bool LoadFile(const std::string& path, const CitySimConfig& cfg = {}, std::string* error = nullptr);

    void SetParallelFor(ParallelForFn fn) { m_shared.parallel = std::move(fn); }
    void SetParallelThreshold(size_t agents) { m_shared.parallelThreshold = agents; }
    void SetFocus(std::vector<Vec2> points) { m_shared.focus = std::move(points); }
    void SetLodRanges(float nearDist, float farDist) { m_shared.lodNear = nearDist; m_shared.lodFar = farDist; }
    void SetWeather(const Weather& w) { m_shared.weather = w; }
    const Weather& GetWeather() const { return m_shared.weather; }

    void Populate(int vehicles, int pedestrians);
    void Update(float dt);

    double ClockHours() const { return m_shared.clockHours; }
    void SetClockHours(double h) { m_shared.clockHours = h; }
    const RoadNetwork& Network() const { return m_net; }
    const TrafficSignals& Signals() const { return m_signals; }
    TrafficSim& Traffic() { return m_traffic; }
    const TrafficSim& Traffic() const { return m_traffic; }
    PedestrianSim& Peds() { return m_peds; }
    const PedestrianSim& Peds() const { return m_peds; }
    const CityStepStats& LastStep() const { return m_last; }
    uint64_t StateHash() const { return m_traffic.StateHash() * 1099511628211ull ^ m_peds.StateHash(); }
    // Per-crossing runtime state for tests / debug drawing.
    const CrossingRuntime& CrossingState(CrossingId c) const { return m_shared.crossings[c]; }

private:
    CitySimConfig m_cfg;
    RoadNetwork m_net;
    TrafficSignals m_signals;
    CityShared m_shared;
    TrafficSim m_traffic;
    PedestrianSim m_peds;
    CityStepStats m_last;
};

} // namespace mage::city
