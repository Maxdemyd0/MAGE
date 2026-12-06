// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
// MAGE_CityShowcase: loads a city description, generates the district, runs the living-city
// simulation and renders PNG shots with the CPU preview rasterizer (no GPU backend needed).
//
//   MAGE_CityShowcase --city assets/city/metropolis.json --out shots [--vehicles 100 --peds 200]
//                     [--width 1280 --height 720] [--only day|sunset|night|rain|topdown]
#define _CRT_SECURE_NO_WARNINGS
#include "city/CityDebugView.h"
#include "core/JobSystem.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>

using namespace mage;
using namespace mage::city;

struct Shot {
    const char* name;
    float hour, rain;
    CityCamera cam;
    double warmup;   // seconds of simulation before the shot
};

int main(int argc, char** argv) {
    std::string cityPath = "assets/city/metropolis.json", outDir = "city_shots", only;
    int vehicles = 100, peds = 200, width = 1280, height = 720;
    for (int i = 1; i < argc; ++i) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--city")) cityPath = next();
        else if (!std::strcmp(argv[i], "--out")) outDir = next();
        else if (!std::strcmp(argv[i], "--vehicles")) vehicles = std::atoi(next());
        else if (!std::strcmp(argv[i], "--peds")) peds = std::atoi(next());
        else if (!std::strcmp(argv[i], "--width")) width = std::atoi(next());
        else if (!std::strcmp(argv[i], "--height")) height = std::atoi(next());
        else if (!std::strcmp(argv[i], "--only")) only = next();
        else { std::printf("unknown option %s\n", argv[i]); return 2; }
    }
    std::filesystem::create_directories(outDir);
    std::string err;
    CityDesc desc;
    if (!LoadCityDescFile(cityPath, desc, &err)) { std::printf("city load failed: %s\n", err.c_str()); return 2; }
    DistrictDesc dd;
    if (!LoadDistrictDescFile(cityPath, dd, &err)) { std::printf("district load failed: %s\n", err.c_str()); return 2; }
    CitySim sim;
    CitySimConfig cfg;
    cfg.seed = 2026;
    cfg.startHour = 11.0;
    cfg.timeScale = 0.0f; // the showcase sets the clock explicitly per shot
    if (!sim.Load(desc, cfg, &err)) { std::printf("network build failed: %s\n", err.c_str()); return 2; }
    const auto t0 = std::chrono::steady_clock::now();
    const CityGeometry geo = BuildCityGeometry(sim.Network(), dd);
    const double genMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("geometry: %zu chunks, %zu triangles, %zu vertices, %zu buildings (%zu rejected), %zu colliders, %zu lamps, %zu trees, %zu props, %zu crosswalks, %zu signal heads (%.0f ms)\n",
                geo.chunks.size(), geo.stats.triangles, geo.stats.vertices, geo.stats.buildings, geo.rejectedBuildings, geo.stats.colliders, geo.stats.lamps, geo.stats.trees,
                geo.stats.props, geo.stats.crosswalks, geo.stats.signalHeads, genMs);

    sim.Populate(vehicles, peds);
    Registry reg;
    CityWorld world(sim, reg);
    const Vec2 bmin = sim.Network().BoundsMin(), bmax = sim.Network().BoundsMax();

    const CityCamera mainStreet{{40, 6.5f, 196}, {260, 3.0f, 190}, 62};
    const CityCamera oceanAve{{424, 8.0f, 430}, {420, 3.0f, 220}, 60};
    const CityCamera aerial{{330, 150, 520}, {250, 0, 210}, 52};
    const CityCamera corner{{201.5f, 3.4f, 128}, {203, 4.5f, 215}, 66};
    const Shot shots[] = {
        {"day_main_street", 11.5f, 0.0f, mainStreet, 90},
        {"day_aerial", 13.0f, 0.0f, aerial, 20},
        {"sunset_ocean_ave", 18.4f, 0.0f, oceanAve, 20},
        {"night_downtown_corner", 21.5f, 0.0f, corner, 30},
        {"rain_main_street", 15.0f, 0.85f, mainStreet, 60},
    };
    int made = 0;
    for (const Shot& s : shots) {
        if (!only.empty() && only != "topdown" && std::strstr(s.name, only.c_str()) == nullptr) continue;
        if (only == "topdown") break;
        Weather w;
        w.rain = s.rain;
        sim.SetWeather(w);
        sim.SetClockHours(s.hour);
        world.SetFocus({Vec2{s.cam.target.x, s.cam.target.z}});
        const int frames = static_cast<int>(s.warmup * 60.0);
        for (int i = 0; i < frames; ++i) world.Update(1.0f / 60.0f);
        world.StreamNow();
        world.ApplyInterpolation(0.5f);
        CitySceneSettings st;
        st.hour = s.hour;
        st.rain = s.rain;
        st.width = width;
        st.height = height;
        const auto r0 = std::chrono::steady_clock::now();
        const CityImage img = RenderScene(geo, &world, s.cam, st);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
        const std::string path = outDir + "/" + s.name + ".png";
        if (!WritePng(path, img)) { std::printf("cannot write %s\n", path.c_str()); return 2; }
        std::printf("%s  (%.0f ms, %d vehicles / %d pedestrians as entities)\n", path.c_str(), ms, world.Stats().vehicleEntities, world.Stats().pedEntities);
        ++made;
    }
    if (only.empty() || only == "topdown") {
        sim.SetWeather({});
        sim.SetClockHours(12.0);
        world.SetFocus({});
        for (int i = 0; i < 60 * 40; ++i) world.Update(1.0f / 60.0f);
        const CityImage td = RenderTopDown(world, &geo, {bmin.x - 40, bmin.y - 40}, {bmax.x + 120, bmax.y + 40}, 1400);
        const std::string path = outDir + "/debug_topdown.png";
        WritePng(path, td);
        std::printf("%s  (debug: lanes, routes, signal states, agent states, destinations)\n", path.c_str());
        ++made;
    }
    return made > 0 ? 0 : 1;
}
