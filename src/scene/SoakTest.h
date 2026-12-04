// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - long-running stability test (--stream-test). Exercises, over and over:
//   * sector streaming: jumps 1 km away and back every 3 s (every loaded sector unloads and reloads,
//     with its water, vegetation, sounds, zones and particles in the environment demo)
//   * weather: a new preset every 2 s, the clock at 600x
//   * audio: 40 one-shot emitters created per second, plus a looping emitter created and destroyed
//   * renderer: path tracing switched on and off every 30 s (when available)
// and logs every 10 s: process private memory, live heap bytes and heap commit (leak vs. cache /
// fragmentation), entity / body / sector / chunk / vegetation / emitter / sound counts.
// A CSV with the same columns is written next to the log when a path is given.

#include <cstdio>
#include <string>

namespace mage {

class Engine;

struct MemorySnapshot {
    size_t privateBytes = 0;      // process private commit
    size_t heapAllocated = 0;     // live bytes in the process heap (CRT malloc / new)
    size_t heapCommitted = 0;     // committed by the heap (live + free blocks kept by the allocator)
    size_t heapBlocks = 0;        // live allocations
};
MAGE_API MemorySnapshot TakeMemorySnapshot();

class MAGE_API SoakTest {
public:
    std::string csvPath;
    bool toggleRenderer = true;  ///< switch raster / path tracing every 30 s (off: --soak-no-toggle)
    void Update(Engine& engine, double elapsed);
    ~SoakTest();

private:
    double m_nextJump = 3.0, m_nextWeather = 2.0, m_nextLog = 10.0, m_nextToggle = 30.0, m_spawnAccum = 0.0, m_last = 0.0;
    int m_jumps = 0;
    unsigned m_rng = 7u;
    unsigned m_loop = 0;
    unsigned long long m_oneShots = 0;
    std::FILE* m_csv = nullptr;
};

} // namespace mage
