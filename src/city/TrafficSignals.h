// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Fixed-time traffic signals. Each signalized node cycles through its phases (one per approach axis):
// green, yellow, then an all-red clearance before the next phase.

#include "city/RoadNetwork.h"

namespace mage::city {

class TrafficSignals {
public:
    void Init(const RoadNetwork& net);
    void Update(float dt) { m_time += dt; }
    double Time() const { return m_time; }
    void SetTime(double t) { m_time = t; }

    // State of approach phase 'phase' at node n. SignalState::None when n is unsignalized or phase < 0.
    SignalState State(NodeId n, int phase) const;
    // Seconds until the phase turns green again (0 while green/yellow). Infinity-free: < cycle length.
    float TimeToGreen(NodeId n, int phase) const;
    float CycleLength(NodeId n) const;
    int ActivePhase(NodeId n) const; // phase currently green or yellow, -1 during all-red

private:
    const RoadNetwork* m_net = nullptr;
    double m_time = 0.0;
    float m_green = 20, m_yellow = 3, m_allRed = 2;
    float PhaseLen() const { return m_green + m_yellow + m_allRed; }
};

} // namespace mage::city
