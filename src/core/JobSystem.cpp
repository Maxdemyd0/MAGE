// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "core/JobSystem.h"

#include <algorithm>

namespace mage {

JobSystem::JobSystem(int workers) {
    if (workers < 0) workers = std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 2);
    for (int i = 0; i < workers; ++i) m_threads.emplace_back([this] { WorkerMain(); });
}

JobSystem::~JobSystem() {
    {
        std::lock_guard lock(m_mutex);
        m_quit = true;
    }
    m_wake.notify_all();
    for (auto& t : m_threads) t.join();
}

bool JobSystem::RunOne() {
    const size_t begin = m_next.fetch_add(m_grain);
    if (begin >= m_count) return false;
    const size_t end = std::min(m_count, begin + m_grain);
    (*m_fn)(begin, end);
    if (m_finished.fetch_add(end - begin) + (end - begin) == m_count) {
        std::lock_guard lock(m_mutex);
        m_done.notify_all();
    }
    return true;
}

void JobSystem::WorkerMain() {
    uint64_t seen = 0;
    for (;;) {
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [&] { return m_quit || m_generation != seen; });
            if (m_quit) return;
            seen = m_generation;
        }
        while (RunOne()) {}
    }
}

void JobSystem::ParallelFor(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn) {
    if (count == 0) return;
    grain = std::max<size_t>(grain, 1);
    if (m_threads.empty() || count <= grain) {
        fn(0, count);
        return;
    }
    {
        std::lock_guard lock(m_mutex);
        m_fn = &fn;
        m_count = count;
        m_grain = grain;
        m_next = 0;
        m_finished = 0;
        ++m_generation;
    }
    m_wake.notify_all();
    while (RunOne()) {}
    std::unique_lock lock(m_mutex);
    m_done.wait(lock, [&] { return m_finished.load() >= m_count; });
    m_fn = nullptr;
}

} // namespace mage
