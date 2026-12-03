// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - minimal fork/join worker pool for data-parallel engine updates (environment cells,
// vegetation chunks). ParallelFor blocks the caller, which also does work, until every index ran.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace mage {

class MAGE_API JobSystem {
public:
    explicit JobSystem(int workers = -1); // -1: hardware threads - 2 (at least 1)
    ~JobSystem();
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    // fn(begin, end) over [0, count) in batches of at least 'grain' items.
    void ParallelFor(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn);
    int Workers() const { return static_cast<int>(m_threads.size()); }

private:
    void WorkerMain();
    bool RunOne();

    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_wake, m_done;
    const std::function<void(size_t, size_t)>* m_fn = nullptr;
    size_t m_count = 0, m_grain = 1;
    std::atomic<size_t> m_next{0};
    std::atomic<size_t> m_finished{0};
    uint64_t m_generation = 0;
    bool m_quit = false;
};

} // namespace mage
