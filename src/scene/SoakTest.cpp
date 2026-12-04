// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/SoakTest.h"
#include "audio/AudioEngine.h"
#include "audio/SoundBank.h"
#include "core/Engine.h"
#include "core/Log.h"
#include "navigation/NavWorld.h"
#include "physics/PhysicsWorld.h"
#include "renderer/Renderer.h"
#include "streaming/SectorStreamer.h"

#include <format>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <malloc.h>
#include <fstream>
#endif

namespace mage {

MemorySnapshot TakeMemorySnapshot() {
    MemorySnapshot s;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) s.privateBytes = pmc.PrivateUsage;
    // The UCRT allocates from the process heap; walk every heap for live / committed bytes.
    HANDLE heaps[64];
    const DWORD n = GetProcessHeaps(64, heaps);
    for (DWORD i = 0; i < n && i < 64; ++i) {
        HEAP_SUMMARY summary{};
        summary.cb = sizeof(summary);
        if (HeapSummary(heaps[i], 0, &summary)) {
            s.heapAllocated += summary.cbAllocated;
            s.heapCommitted += summary.cbCommitted;
        }
    }
    // Live block count of the default heap (CRT): walk it (a few ms; called every 10 s).
    HANDLE heap = GetProcessHeap();
    if (HeapLock(heap)) {
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(heap, &e))
            if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) ++s.heapBlocks;
        HeapUnlock(heap);
    }
#else
    struct mallinfo2 mi = mallinfo2();
    s.heapAllocated = mi.uordblks + mi.hblkhd;
    s.heapCommitted = mi.arena + mi.hblkhd;
    std::ifstream status("/proc/self/statm");
    size_t pages = 0, resident = 0;
    status >> pages >> resident;
    s.privateBytes = resident * 4096;
#endif
    return s;
}

SoakTest::~SoakTest() {
    if (m_csv) std::fclose(m_csv);
}

void SoakTest::Update(Engine& engine, double elapsed) {
    const double dt = elapsed - m_last;
    m_last = elapsed;
    if (elapsed >= m_nextJump) {
        m_nextJump += 3.0;
        const glm::vec3 where = (++m_jumps % 2) ? glm::vec3(700.0f, 1.5f, 700.0f) : glm::vec3(0.0f, 1.5f, -20.0f);
        engine.SetEntityTransform(engine.GetCameraTarget(), where, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    }
    if (engine.EnvironmentEnabled() && elapsed >= m_nextWeather) {
        m_nextWeather += 2.0;
        m_rng = m_rng * 1664525u + 1013904223u;
        engine.GetEnvironment().SetWeather(static_cast<WeatherType>((m_rng >> 16) % static_cast<unsigned>(WeatherType::Count)), 120.0f);
        engine.GetEnvironment().SetTimeScale(600.0f);
    }
    // Audio churn: one-shots (destroy themselves) and a looping emitter replaced every second.
    AudioEngine& audio = engine.GetAudio();
    if (audio.Ready()) {
        m_spawnAccum += dt * 40.0;
        while (m_spawnAccum >= 1.0) {
            m_spawnAccum -= 1.0;
            m_rng = m_rng * 1664525u + 1013904223u;
            EmitterDesc d;
            d.file = std::format("mage://footstep/{}/{}", FootstepSurfaces()[(m_rng >> 8) % FootstepSurfaces().size()], (m_rng >> 20) % 4);
            d.position = engine.GetCamera().position + glm::vec3(static_cast<float>((m_rng >> 4) % 20) - 10.0f, 0.0f, 5.0f);
            d.volume = 0.2f;
            d.destroyWhenDone = true;
            d.priority = 10;
            if (audio.CreateEmitter(d)) ++m_oneShots;
        }
        if (static_cast<int>(elapsed) != static_cast<int>(elapsed - dt)) {
            if (m_loop) audio.DestroyEmitter(m_loop);
            EmitterDesc d;
            d.file = "mage://radio_loop";
            d.loop = true;
            d.volume = 0.1f;
            d.position = engine.GetCamera().position + glm::vec3(0, 0, 8);
            m_loop = audio.CreateEmitter(d);
        }
    }
    if (toggleRenderer && elapsed >= m_nextToggle) {
        m_nextToggle += 30.0;
        Renderer& r = engine.GetRenderer();
        if (r.PathTracingAvailable()) r.pathTracing = !r.pathTracing;
    }
    if (elapsed < m_nextLog) return;
    m_nextLog += 10.0;
    const MemorySnapshot mem = TakeMemorySnapshot();
    const auto& ss = engine.GetStreamer().Stats();
    const AudioStats as = audio.Stats();
    size_t chunks = 0, vegetation = 0;
    if (engine.EnvironmentEnabled()) {
        const EnvironmentStats es = engine.GetEnvironment().Stats();
        chunks = es.chunks;
        vegetation = es.vegetationInstances;
    }
    const size_t entities = engine.GetRegistry().AliveCount();
    const uint32_t bodies = engine.GetPhysics().GetStats().numBodies;
    const NavStats nav = engine.GetNavigation().Stats();
    Log::Info("[Soak {:6.0f} s] private {:.1f} MB, heap live {:.1f} MB in {} blocks, heap committed {:.1f} MB | jumps {}, sector loads {}/{} unloads, "
              "{} entities, {} bodies, {} chunks, {} vegetation, {} trunk bodies, {} nav tiles | audio {} emitters ({} real), {} one-shots so far | {}",
              elapsed, mem.privateBytes / 1048576.0, mem.heapAllocated / 1048576.0, mem.heapBlocks, mem.heapCommitted / 1048576.0, m_jumps,
              ss.totalLoaded, ss.totalUnloaded, entities, bodies, chunks, vegetation, engine.VegetationBodies(), nav.tiles, as.emitters, as.realVoices,
              m_oneShots, engine.GetRenderer().pathTracing && engine.GetRenderer().PathTracingAvailable() ? "path traced" : "raster");
    if (!csvPath.empty() && !m_csv) {
        m_csv = std::fopen(csvPath.c_str(), "w");
        if (m_csv) std::fprintf(m_csv, "seconds,private_mb,heap_live_mb,heap_blocks,heap_committed_mb,sector_loads,entities,bodies,chunks,vegetation,trunks,nav_tiles,emitters,one_shots,renderer\n");
    }
    if (m_csv) {
        std::fprintf(m_csv, "%.0f,%.2f,%.2f,%zu,%.2f,%llu,%zu,%u,%zu,%zu,%zu,%d,%u,%llu,%s\n", elapsed, mem.privateBytes / 1048576.0,
                     mem.heapAllocated / 1048576.0, mem.heapBlocks, mem.heapCommitted / 1048576.0, static_cast<unsigned long long>(ss.totalLoaded),
                     entities, bodies, chunks, vegetation, engine.VegetationBodies(), nav.tiles, as.emitters, m_oneShots,
                     engine.GetRenderer().pathTracing && engine.GetRenderer().PathTracingAvailable() ? "pt" : "raster");
        std::fflush(m_csv);
    }
}

} // namespace mage
