// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// State shared between the traffic and pedestrian simulations. Mutated only from serial code.

#include "city/RoadNetwork.h"
#include "city/TrafficSignals.h"

namespace mage::city {

struct CrossingRuntime {
    int pedsOn = 0;          // pedestrians currently on the carriageway
    int vehClaims = 0;       // vehicles holding a connector that passes over this crossing
    int pedsWaiting = 0;
    float pedPatience = 0.0f; // longest wait (s) among pedestrians waiting to cross
};

struct CityShared {
    const RoadNetwork* net = nullptr;
    const TrafficSignals* signals = nullptr;
    std::vector<CrossingRuntime> crossings;
    Weather weather;
    double clockHours = 9.0;          // absolute simulated hours since day 0
    std::vector<Vec2> focus;          // sim LOD focus points (camera / player); empty: everything full rate
    ParallelForFn parallel;           // empty: serial
    size_t parallelThreshold = 512;   // minimum agents before a stage is dispatched to the pool (see M3 benchmark)
    size_t parallelGrain = 16;
    float lodNear = 150.0f, lodFar = 400.0f;

    template <typename Fn>
    void For(size_t count, Fn&& fn) const {
        if (parallel && count >= parallelThreshold) {
            parallel(count, parallelGrain, [&](size_t b, size_t e) {
                for (size_t i = b; i < e; ++i) fn(i);
            });
        } else {
            for (size_t i = 0; i < count; ++i) fn(i);
        }
    }
    int LodFor(Vec2 p) const {
        if (focus.empty()) return 0;
        float best = 1e30f;
        for (const Vec2& f : focus) best = std::min(best, Len2(p - f));
        if (best < lodNear * lodNear) return 0;
        return best < lodFar * lodFar ? 1 : 2;
    }
};

} // namespace mage::city
