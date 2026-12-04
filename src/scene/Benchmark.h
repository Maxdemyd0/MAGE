// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - frame-time benchmark. Records one sample per frame (CPU frame time, path tracer GPU time, traced
// frames, audio late callbacks, process memory) and summarises: average FPS, percentiles, 1 % / 0.1 % lows.
// Used by `MAGE_Runtime --benchmark <seconds> [--bench-csv file] [--bench-label text]`.

#include <cstdint>
#include <string>
#include <vector>

namespace mage {

struct BenchmarkSummary {
    size_t frames = 0;
    double seconds = 0.0;
    double avgFps = 0.0;
    double p50Ms = 0.0, p95Ms = 0.0, p99Ms = 0.0, maxMs = 0.0;
    double low1PercentFps = 0.0, low01PercentFps = 0.0;   // 1 / mean of the slowest 1 % (0.1 %) of frames
    double avgGpuMs = 0.0, p99GpuMs = 0.0;                // path tracer only (0 when raster)
    double tracedFps = 0.0;                               // path tracer completed frames per second at the end
    size_t privateMB = 0, privateStartMB = 0;
    uint64_t lateAudioCallbacks = 0;
};

class MAGE_API Benchmark {
public:
    void Add(double frameMs, double gpuMs) { m_frame.push_back(frameMs); m_gpu.push_back(gpuMs); }
    size_t Frames() const { return m_frame.size(); }
    BenchmarkSummary Summarize() const;
    static std::string Format(const BenchmarkSummary& s, const std::string& label);
    bool WriteCsv(const std::string& path, const std::string& label, const BenchmarkSummary& s) const; // appends one row (header if new)
    BenchmarkSummary extra;   // memory / audio fields filled in by the caller

private:
    std::vector<double> m_frame, m_gpu;
};

} // namespace mage
