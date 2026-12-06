// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CitySim.h"

#include <chrono>

namespace mage::city {

bool CitySim::Load(const CityDesc& desc, const CitySimConfig& cfg, std::string* error) {
    m_cfg = cfg;
    if (!m_net.Build(desc, error)) return false;
    m_signals.Init(m_net);
    ParallelForFn keepParallel = std::move(m_shared.parallel);
    const size_t thr = m_shared.parallelThreshold;
    m_shared = CityShared();
    m_shared.parallel = std::move(keepParallel);
    m_shared.parallelThreshold = thr;
    m_shared.net = &m_net;
    m_shared.signals = &m_signals;
    m_shared.crossings.assign(m_net.Crossings().size(), {});
    m_shared.clockHours = cfg.startHour;
    m_traffic.Init(m_shared, cfg.seed);
    m_peds.Init(m_shared, &m_traffic, cfg.seed);
    m_last = {};
    return true;
}

bool CitySim::LoadFile(const std::string& path, const CitySimConfig& cfg, std::string* error) {
    CityDesc d;
    if (!LoadCityDescFile(path, d, error)) return false;
    return Load(d, cfg, error);
}

void CitySim::Populate(int vehicles, int pedestrians) {
    m_traffic.Populate(vehicles);
    m_peds.Populate(pedestrians);
}

void CitySim::Update(float dt) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    m_signals.Update(dt);
    m_shared.clockHours += static_cast<double>(dt) * m_cfg.timeScale / 3600.0;
    const auto t1 = Clock::now();
    m_peds.Update(dt);     // crossing decisions first: vehicles then see who is on the road
    const auto t2 = Clock::now();
    m_traffic.Update(dt);
    const auto t3 = Clock::now();
    auto us = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
    m_last.signalsUs = us(t0, t1);
    m_last.pedsUs = us(t1, t2);
    m_last.trafficUs = us(t2, t3);
    m_last.totalUs = us(t0, t3);
}

} // namespace mage::city
