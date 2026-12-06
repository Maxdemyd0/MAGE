// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Headless city benchmark: records the per-update cost of the living-city simulation.
//
//   MAGE_CityBench                      the M3 scene (100 vehicles + 200 pedestrians), serial vs JobSystem
//   MAGE_CityBench --scale              also 1000 vehicles + 2000 pedestrians on a larger grid
//   MAGE_CityBench --smoke              short run + budget/determinism checks (what ctest runs)
//   options: --vehicles N --peds N --grid N --seconds S --threads T --csv FILE
#define _CRT_SECURE_NO_WARNINGS
#include "CityTestUtil.h"
#include "city/CitySim.h"
#include "core/JobSystem.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace mage;
using namespace mage::city;
using namespace mage::city::testutil;

struct Stat {
    double mean = 0, p50 = 0, p95 = 0, p99 = 0, max = 0;
};

static Stat Summarize(std::vector<double> v) {
    Stat s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / static_cast<double>(v.size());
    auto pct = [&](double p) { return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))]; };
    s.p50 = pct(0.50);
    s.p95 = pct(0.95);
    s.p99 = pct(0.99);
    s.max = v.back();
    return s;
}

struct RunResult {
    std::string name;
    int vehicles = 0, peds = 0, threads = 0;
    Stat total, traffic, peds_, signals;
    uint64_t hash = 0;
    int overlaps = 0;
    unsigned long long collisions = 0, trips = 0, crossings = 0;
};

struct Options {
    int vehicles = 100, peds = 200, grid = 5, threads = -1;
    float seconds = 60.0f;
    std::string csv = "city_bench.csv";
    bool smoke = false, scale = false;
};

static RunResult RunConfig(const std::string& name, const Options& o, int vehicles, int peds, int grid, bool parallel, size_t threshold,
                           FILE* csv, float seconds) {
    GridParams gp;
    gp.nx = grid;
    gp.ny = grid;
    const std::string file = WriteGridFile(gp, "city_bench_grid");
    CitySim city;
    CitySimConfig cfg;
    cfg.seed = 2026;
    std::string err;
    if (!city.LoadFile(file, cfg, &err)) {
        std::printf("load failed: %s\n", err.c_str());
        std::exit(2);
    }
    std::unique_ptr<JobSystem> jobs;
    int threads = 0;
    if (parallel) {
        jobs = std::make_unique<JobSystem>(o.threads);
        threads = jobs->Workers() + 1; // the caller works too
        JobSystem* j = jobs.get();
        city.SetParallelFor([j](size_t n, size_t g, const std::function<void(size_t, size_t)>& fn) { j->ParallelFor(n, g, fn); });
        city.SetParallelThreshold(threshold);
    }
    city.Populate(vehicles, peds);
    constexpr float kDt = 1.0f / 60.0f;
    const int warm = 5 * 60, frames = static_cast<int>(seconds * 60.0f);
    std::vector<double> total, traffic, pedsU, signals;
    for (int i = 0; i < warm + frames; ++i) {
        city.Update(kDt);
        if (i < warm) continue;
        const CityStepStats& s = city.LastStep();
        total.push_back(s.totalUs);
        traffic.push_back(s.trafficUs);
        pedsU.push_back(s.pedsUs);
        signals.push_back(s.signalsUs);
        if (csv) std::fprintf(csv, "%s,%d,%.1f,%.1f,%.1f,%.1f\n", name.c_str(), i - warm, s.totalUs, s.trafficUs, s.pedsUs, s.signalsUs);
    }
    RunResult r;
    r.name = name;
    r.vehicles = vehicles;
    r.peds = peds;
    r.threads = threads;
    r.total = Summarize(total);
    r.traffic = Summarize(traffic);
    r.peds_ = Summarize(pedsU);
    r.signals = Summarize(signals);
    r.hash = city.StateHash();
    r.overlaps = city.Traffic().CountOverlaps();
    r.collisions = city.Peds().Stats().vehicleCollisions;
    r.trips = city.Traffic().Stats().tripsCompleted;
    r.crossings = city.Peds().Stats().crossingsDone;
    return r;
}

static void PrintHeader() {
    std::printf("%-26s %5s %5s %3s | %8s %8s %8s %8s %8s | %8s %8s\n", "config", "veh", "peds", "thr", "mean us", "p50", "p95", "p99", "max", "traf us", "ped us");
}
static void Print(const RunResult& r) {
    std::printf("%-26s %5d %5d %3d | %8.1f %8.1f %8.1f %8.1f %8.1f | %8.1f %8.1f\n", r.name.c_str(), r.vehicles, r.peds, r.threads, r.total.mean, r.total.p50,
                r.total.p95, r.total.p99, r.total.max, r.traffic.mean, r.peds_.mean);
}

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        auto next = [&](const char* what) -> const char* {
            if (i + 1 >= argc) { std::printf("missing value for %s\n", what); std::exit(2); }
            return argv[++i];
        };
        if (!std::strcmp(argv[i], "--smoke")) o.smoke = true;
        else if (!std::strcmp(argv[i], "--scale")) o.scale = true;
        else if (!std::strcmp(argv[i], "--vehicles")) o.vehicles = std::atoi(next("--vehicles"));
        else if (!std::strcmp(argv[i], "--peds")) o.peds = std::atoi(next("--peds"));
        else if (!std::strcmp(argv[i], "--grid")) o.grid = std::atoi(next("--grid"));
        else if (!std::strcmp(argv[i], "--threads")) o.threads = std::atoi(next("--threads"));
        else if (!std::strcmp(argv[i], "--seconds")) o.seconds = static_cast<float>(std::atof(next("--seconds")));
        else if (!std::strcmp(argv[i], "--csv")) o.csv = next("--csv");
        else { std::printf("unknown option %s\n", argv[i]); return 2; }
    }
    if (o.smoke) o.seconds = 10.0f;

    FILE* csv = o.smoke ? nullptr : std::fopen(o.csv.c_str(), "w");
    if (csv) std::fprintf(csv, "config,frame,total_us,traffic_us,peds_us,signals_us\n");
    PrintHeader();
    int failed = 0;
    auto check = [&](bool ok, const char* msg) {
        if (!ok) { ++failed; std::printf("FAILED: %s\n", msg); }
    };

    const RunResult serial = RunConfig("serial", o, o.vehicles, o.peds, o.grid, false, 0, csv, o.seconds);
    Print(serial);
    const RunResult par = RunConfig("jobsystem (threshold 1)", o, o.vehicles, o.peds, o.grid, true, 1, csv, o.seconds);
    Print(par);
    const RunResult parDefault = RunConfig("jobsystem (threshold 512)", o, o.vehicles, o.peds, o.grid, true, 512, csv, o.seconds);
    Print(parDefault);
    std::printf("overlaps %d, ped/vehicle collisions %llu, trips %llu, crossings %llu\n", serial.overlaps, serial.collisions, serial.trips, serial.crossings);

    check(serial.hash == par.hash && serial.hash == parDefault.hash, "serial and parallel runs diverged (not deterministic)");
    check(serial.overlaps == 0 && serial.collisions == 0, "vehicle overlap or pedestrian collision");
#ifdef NDEBUG
    const double budgetUs = 4000.0; // generous: 1/4 of a 60 fps frame for the whole city on one thread
#else
    const double budgetUs = 40000.0;
#endif
    check(serial.total.mean < budgetUs, "mean update cost over budget");

    if (o.scale && !o.smoke) {
        std::printf("-- scale: 10x agents --\n");
        PrintHeader();
        const int g = 12;
        Print(RunConfig("serial x10", o, o.vehicles * 10, o.peds * 10, g, false, 0, csv, o.seconds));
        Print(RunConfig("jobsystem x10 (thr 512)", o, o.vehicles * 10, o.peds * 10, g, true, 512, csv, o.seconds));
    }
    if (csv) {
        std::fclose(csv);
        std::printf("per-update samples written to %s\n", o.csv.c_str());
    }
    std::printf("%s\n", failed ? "BENCH FAILED" : "bench ok");
    return failed ? 1 : 0;
}
