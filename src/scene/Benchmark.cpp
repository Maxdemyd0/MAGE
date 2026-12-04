// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "scene/Benchmark.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <numeric>

namespace mage {

namespace {
double Percentile(std::vector<double> sorted, double p) { // sorted ascending
    if (sorted.empty()) return 0.0;
    const double pos = p * static_cast<double>(sorted.size() - 1);
    const size_t i = static_cast<size_t>(pos);
    const double f = pos - static_cast<double>(i);
    return i + 1 < sorted.size() ? sorted[i] * (1.0 - f) + sorted[i + 1] * f : sorted[i];
}
// 1 / mean of the slowest 'fraction' of frames, as FPS.
double LowFps(const std::vector<double>& sortedMs, double fraction) {
    if (sortedMs.empty()) return 0.0;
    const size_t n = std::max<size_t>(1, static_cast<size_t>(static_cast<double>(sortedMs.size()) * fraction));
    const double mean = std::accumulate(sortedMs.end() - static_cast<std::ptrdiff_t>(n), sortedMs.end(), 0.0) / static_cast<double>(n);
    return mean > 0.0 ? 1000.0 / mean : 0.0;
}
} // namespace

BenchmarkSummary Benchmark::Summarize() const {
    BenchmarkSummary s = extra;
    s.frames = m_frame.size();
    if (m_frame.empty()) return s;
    std::vector<double> ms = m_frame;
    std::sort(ms.begin(), ms.end());
    const double total = std::accumulate(ms.begin(), ms.end(), 0.0);
    s.seconds = total / 1000.0;
    s.avgFps = total > 0.0 ? 1000.0 * static_cast<double>(ms.size()) / total : 0.0;
    s.p50Ms = Percentile(ms, 0.50);
    s.p95Ms = Percentile(ms, 0.95);
    s.p99Ms = Percentile(ms, 0.99);
    s.maxMs = ms.back();
    s.low1PercentFps = LowFps(ms, 0.01);
    s.low01PercentFps = LowFps(ms, 0.001);
    std::vector<double> gpu;
    for (double g : m_gpu) if (g > 0.0) gpu.push_back(g);
    if (!gpu.empty()) {
        std::sort(gpu.begin(), gpu.end());
        s.avgGpuMs = std::accumulate(gpu.begin(), gpu.end(), 0.0) / static_cast<double>(gpu.size());
        s.p99GpuMs = Percentile(gpu, 0.99);
    }
    return s;
}

std::string Benchmark::Format(const BenchmarkSummary& s, const std::string& label) {
    return std::format("[Benchmark {}] {} frames in {:.1f} s: avg {:.1f} FPS | frame ms p50 {:.2f} p95 {:.2f} p99 {:.2f} max {:.2f} | 1% low {:.1f} FPS, 0.1% low {:.1f} FPS | "
                       "GPU (path tracer) avg {:.2f} ms p99 {:.2f} ms, traced {:.0f} FPS | private {} -> {} MB | late audio callbacks {}",
                       label, s.frames, s.seconds, s.avgFps, s.p50Ms, s.p95Ms, s.p99Ms, s.maxMs, s.low1PercentFps, s.low01PercentFps, s.avgGpuMs, s.p99GpuMs,
                       s.tracedFps, s.privateStartMB, s.privateMB, s.lateAudioCallbacks);
}

bool Benchmark::WriteCsv(const std::string& path, const std::string& label, const BenchmarkSummary& s) const {
    const bool fresh = !std::filesystem::exists(path);
    std::FILE* f = std::fopen(path.c_str(), "ab");
    if (!f) return false;
    if (fresh)
        std::fputs("label,frames,seconds,avg_fps,p50_ms,p95_ms,p99_ms,max_ms,low1_fps,low01_fps,avg_gpu_ms,p99_gpu_ms,traced_fps,private_start_mb,private_end_mb,late_audio\n", f);
    std::fputs(std::format("{},{},{:.2f},{:.2f},{:.3f},{:.3f},{:.3f},{:.3f},{:.2f},{:.2f},{:.3f},{:.3f},{:.1f},{},{},{}\n", label, s.frames, s.seconds, s.avgFps, s.p50Ms,
                           s.p95Ms, s.p99Ms, s.maxMs, s.low1PercentFps, s.low01PercentFps, s.avgGpuMs, s.p99GpuMs, s.tracedFps, s.privateStartMB, s.privateMB,
                           s.lateAudioCallbacks).c_str(), f);
    std::fclose(f);
    return true;
}

} // namespace mage
