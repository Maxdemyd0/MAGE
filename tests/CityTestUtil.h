// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Test/benchmark helper: generates a grid city *description* (JSON text/file). The runtime itself never
// contains a city; tests write this description out and load it back like any shipped city file.
#include "city/CityDesc.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace mage::city::testutil {

struct GridParams {
    int nx = 3, ny = 3;
    float spacing = 110.0f;
    int lanes = 1;
    bool parking = true, crossings = true, pois = true;
    float speed = 13.9f;
};

inline CityDesc MakeGrid(const GridParams& g) {
    CityDesc d;
    for (int j = 0; j < g.ny; ++j)
        for (int i = 0; i < g.nx; ++i) {
            NodeDesc n;
            n.pos = {i * g.spacing, j * g.spacing};
            n.signalOffset = static_cast<float>((i * 7 + j * 11) % 17);
            d.nodes.push_back(n);
        }
    auto id = [&](int i, int j) { return static_cast<NodeId>(j * g.nx + i); };
    auto addRoad = [&](NodeId a, NodeId b) {
        RoadDesc r;
        r.a = a;
        r.b = b;
        r.lanesPerDir = g.lanes;
        r.speedLimit = g.speed;
        d.roads.push_back(r);
        const RoadId rid = static_cast<RoadId>(d.roads.size() - 1);
        if (g.parking) {
            d.parking.push_back({rid, 1, 0.3f, 6.0f});
            d.parking.push_back({rid, 1, 0.7f, 6.0f});
            d.parking.push_back({rid, -1, 0.3f, 6.0f});
            d.parking.push_back({rid, -1, 0.7f, 6.0f});
        }
        if (g.crossings) d.crossings.push_back({rid, 0.5f});
        if (g.pois) {
            const Vec2 pa = d.nodes[a].pos, pb = d.nodes[b].pos;
            const Vec2 dir = SafeNormalize(pb - pa), right = RightOf(dir);
            static const PoiKind kinds[5] = {PoiKind::Home, PoiKind::Work, PoiKind::Shop, PoiKind::Park, PoiKind::Home};
            for (int k = 0; k < 2; ++k) {
                PoiDesc p;
                p.pos = pa + (pb - pa) * (0.35f + 0.3f * k) + right * (k ? 14.0f : -14.0f);
                p.kind = kinds[(rid * 2 + k) % 5];
                p.shelter = p.kind != PoiKind::Park;
                d.pois.push_back(p);
            }
        }
    };
    for (int j = 0; j < g.ny; ++j)
        for (int i = 0; i + 1 < g.nx; ++i) addRoad(id(i, j), id(i + 1, j));
    for (int j = 0; j + 1 < g.ny; ++j)
        for (int i = 0; i < g.nx; ++i) addRoad(id(i, j), id(i, j + 1));
    return d;
}

// Writes the description to a file (as a deployed city file would be) and returns the path.
inline std::string WriteGridFile(const GridParams& g, const std::string& name) {
    const std::string path = name + ".json";
    std::string err;
    if (!SaveCityDescFile(path, MakeGrid(g), &err)) std::printf("WriteGridFile failed: %s\n", err.c_str());
    return path;
}

} // namespace mage::city::testutil
