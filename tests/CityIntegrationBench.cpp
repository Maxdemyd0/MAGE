// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// Integrated headless benchmark: Project Metropolis with 100 vehicles + 200 pedestrians driven through
// the ECS integration layer. Measures, separately and per frame: simulation, ECS sync (stream +
// interpolation + visual state), animation pose evaluation, (CPU preview) rendering and streaming.
//   MAGE_CityIntegrationBench [--seconds S] [--vehicles N] [--peds N] [--csv FILE] [--smoke]
// Physics is NOT part of this city integration yet (see docs/M3_INTEGRATION_REPORT.md) and is reported as n/a.
#define _CRT_SECURE_NO_WARNINGS
#include "city/CityDebugView.h"
#include "city/CityGeometry.h"
#include "city/CityWorld.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>

using namespace mage;
using namespace mage::city;
using Clock = std::chrono::steady_clock;

static double Us(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::micro>(b - a).count(); }

struct Stat { double mean = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
static Stat Summarize(std::vector<double> v) {
    Stat s;
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    s.mean = std::accumulate(v.begin(), v.end(), 0.0) / v.size();
    auto pct = [&](double p) { return v[std::min(v.size() - 1, static_cast<size_t>(p * v.size()))]; };
    s.p50 = pct(0.5); s.p95 = pct(0.95); s.p99 = pct(0.99); s.max = v.back();
    return s;
}
static void Row(const char* name, const Stat& s) { std::printf("%-34s %9.1f %9.1f %9.1f %9.1f %9.1f\n", name, s.mean, s.p50, s.p95, s.p99, s.max); }

int main(int argc, char** argv) {
    float seconds = 60.0f;
    int vehicles = 100, peds = 200;
    std::string csvPath = "city_integration_bench.csv", cityPath = std::string(MAGE_CITY_ASSET_DIR) + "/metropolis.json";
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--seconds")) seconds = static_cast<float>(std::atof(next()));
        else if (!std::strcmp(argv[i], "--vehicles")) vehicles = std::atoi(next());
        else if (!std::strcmp(argv[i], "--peds")) peds = std::atoi(next());
        else if (!std::strcmp(argv[i], "--csv")) csvPath = next();
        else if (!std::strcmp(argv[i], "--city")) cityPath = next();
        else if (!std::strcmp(argv[i], "--smoke")) smoke = true;
        else { std::printf("unknown option %s\n", argv[i]); return 2; }
    }
    if (smoke) seconds = 8.0f;
    std::string err;
    CityDesc desc;
    DistrictDesc dd;
    if (!LoadCityDescFile(cityPath, desc, &err) || !LoadDistrictDescFile(cityPath, dd, &err)) { std::printf("load failed: %s\n", err.c_str()); return 2; }
    CitySim sim;
    CitySimConfig cfg;
    cfg.seed = 2026;
    if (!sim.Load(desc, cfg, &err)) { std::printf("network failed: %s\n", err.c_str()); return 2; }
    const auto g0 = Clock::now();
    const CityGeometry geo = BuildCityGeometry(sim.Network(), dd);
    const double genMs = Us(g0, Clock::now()) / 1000.0;
    sim.Populate(vehicles, peds);
    Registry reg;
    CityWorld world(sim, reg);
    world.SetFocus({Vec2{200, 190}});
    for (int i = 0; i < 5 * 60; ++i) world.Update(1.0f / 60.0f); // warm-up

    const int frames = static_cast<int>(seconds * 60.0f);
    std::vector<double> simUs, syncUs, animUs, frameUs, previewUs;
    FILE* csv = smoke ? nullptr : std::fopen(csvPath.c_str(), "w");
    if (csv) std::fprintf(csv, "frame,sim_us,sync_us,anim_us,total_us\n");
    double poseSink = 0.0;
    CitySceneSettings st;
    st.width = 640; st.height = 360; st.supersample = 1;
    const CityCamera cam{{40, 6.5f, 196}, {260, 3.0f, 190}, 62};
    for (int f = 0; f < frames; ++f) {
        const auto t0 = Clock::now();
        world.Update(1.0f / 60.0f);
        const double sim_ = sim.LastStep().totalUs;
        const double all = world.Stats().syncUs;
        // animation: evaluate every visible pedestrian's pose + build limb matrices, and vehicle wheel transforms
        const auto a0 = Clock::now();
        reg.Each<CityPedVisual, TransformComponent>([&](Entity, CityPedVisual& v, TransformComponent& t) {
            const PedPose p = ComputePedPose(v.stridePhase, v.speed);
            const glm::mat4 base = t.Matrix();
            glm::mat4 acc(1.0f);
            for (float a : {p.legL, p.legR, p.armL, p.armR}) acc = acc * glm::rotate(glm::mat4(1.0f), a, glm::vec3(1, 0, 0));
            poseSink += (base * acc)[3][0] + p.bob;
        });
        reg.Each<CityVehicleVisual, TransformComponent>([&](Entity, CityVehicleVisual& v, TransformComponent& t) {
            glm::mat4 w = glm::rotate(glm::mat4(1.0f), v.wheelAngle, glm::vec3(1, 0, 0));
            w = glm::rotate(w, v.steerAngle, glm::vec3(0, 1, 0));
            poseSink += (t.Matrix() * w)[3][2];
        });
        const double anim = Us(a0, Clock::now());
        const double total = Us(t0, Clock::now());
        simUs.push_back(sim_);
        syncUs.push_back(std::max(0.0, all - sim_));
        animUs.push_back(anim);
        frameUs.push_back(total);
        if (csv) std::fprintf(csv, "%d,%.1f,%.1f,%.1f,%.1f\n", f, sim_, std::max(0.0, all - sim_), anim, total);
    }
    // CPU preview rendering (software rasterizer; NOT the GPU renderer): a handful of frames
    for (int i = 0; i < (smoke ? 1 : 5); ++i) {
        const auto r0 = Clock::now();
        RenderScene(geo, &world, cam, st);
        previewUs.push_back(Us(r0, Clock::now()));
    }
    const int entVeh = world.Stats().vehicleEntities, entPed = world.Stats().pedEntities;
    // streaming: fly the focus across the district and measure entity churn
    std::vector<double> streamUs;
    uint64_t sp0 = world.Stats().spawned, dp0 = world.Stats().despawned;
    for (int i = 0; i < (smoke ? 120 : 60 * 40); ++i) {
        const float t = i / 60.0f;
        world.SetFocus({Vec2{-100.0f + t * 25.0f, 190.0f + 60.0f * std::sin(t * 0.3f)}});
        const auto s0 = Clock::now();
        world.Update(1.0f / 60.0f);
        streamUs.push_back(std::max(0.0, world.Stats().syncUs - sim.LastStep().totalUs));
        (void)s0;
    }
    if (csv) std::fclose(csv);

    std::printf("Project Metropolis, %d vehicles + %d pedestrians, %.0f s at 60 Hz (Release=%s)\n", vehicles, peds, seconds,
#ifdef NDEBUG
                "yes"
#else
                "no"
#endif
    );
    std::printf("geometry generation: %.1f ms for %zu triangles (one-time)\n", genMs, geo.stats.triangles);
    std::printf("entities: %d vehicles, %d pedestrians   peds outdoors %d/%d\n", entVeh, entPed, sim.Peds().Stats().walking + sim.Peds().Stats().waiting + sim.Peds().Stats().crossing, peds);
    std::printf("%-34s %9s %9s %9s %9s %9s   (microseconds per 60 Hz frame)\n", "stage", "mean", "p50", "p95", "p99", "max");
    Row("simulation (traffic+peds+signals)", Summarize(simUs));
    Row("ECS sync (stream+interp+visual)", Summarize(syncUs));
    Row("animation pose / wheel matrices", Summarize(animUs));
    Row("city frame total (sim+sync+anim)", Summarize(frameUs));
    Row("streaming while flying (sync only)", Summarize(streamUs));
    Row("CPU preview render 640x360 (SW)", Summarize(previewUs));
    std::printf("physics: n/a (not integrated yet)   GPU rendering: n/a (renderer owned by another session)\n");
    std::printf("streaming churn during fly-over: %llu spawned, %llu despawned\n", static_cast<unsigned long long>(world.Stats().spawned - sp0), static_cast<unsigned long long>(world.Stats().despawned - dp0));
    std::printf("(pose sink %.3f)\n", poseSink);
    const Stat total = Summarize(frameUs);
#ifdef NDEBUG
    const double budget = 3000.0;
#else
    const double budget = 30000.0;
#endif
    if (smoke && total.mean > budget) { std::printf("FAILED: mean city frame %.1f us over budget %.0f us\n", total.mean, budget); return 1; }
    if (sim.Traffic().CountOverlaps() != 0) { std::printf("FAILED: vehicle overlaps\n"); return 1; }
    std::printf("bench ok\n");
    return 0;
}
