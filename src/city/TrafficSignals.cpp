// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/TrafficSignals.h"

#include <cmath>

namespace mage::city {

void TrafficSignals::Init(const RoadNetwork& net) {
    m_net = &net;
    m_green = net.Desc().timing.green;
    m_yellow = net.Desc().timing.yellow;
    m_allRed = net.Desc().timing.allRed;
    m_time = 0.0;
}

float TrafficSignals::CycleLength(NodeId n) const {
    return PhaseLen() * static_cast<float>(m_net->Nodes()[n].phaseCount);
}

// Position inside the cycle relative to the start of 'phase' (0 .. cycle).
static float LocalTime(double time, float offset, float cycle, float phaseLen, int phase) {
    float t = static_cast<float>(std::fmod(time + offset, static_cast<double>(cycle)));
    if (t < 0.0f) t += cycle;
    float local = t - phaseLen * static_cast<float>(phase);
    if (local < 0.0f) local += cycle;
    return local;
}

SignalState TrafficSignals::State(NodeId n, int phase) const {
    const Node& node = m_net->Nodes()[n];
    if (!node.signalized || phase < 0 || node.phaseCount == 0) return SignalState::None;
    const float local = LocalTime(m_time, node.d.signalOffset, CycleLength(n), PhaseLen(), phase);
    if (local < m_green) return SignalState::Green;
    if (local < m_green + m_yellow) return SignalState::Yellow;
    return SignalState::Red;
}

float TrafficSignals::TimeToGreen(NodeId n, int phase) const {
    const Node& node = m_net->Nodes()[n];
    if (!node.signalized || phase < 0 || node.phaseCount == 0) return 0.0f;
    const float cycle = CycleLength(n);
    const float local = LocalTime(m_time, node.d.signalOffset, cycle, PhaseLen(), phase);
    if (local < m_green + m_yellow) return 0.0f;
    return cycle - local;
}

int TrafficSignals::ActivePhase(NodeId n) const {
    const Node& node = m_net->Nodes()[n];
    for (int p = 0; p < node.phaseCount; ++p) {
        const SignalState s = State(n, p);
        if (s == SignalState::Green || s == SignalState::Yellow) return p;
    }
    return -1;
}

} // namespace mage::city
