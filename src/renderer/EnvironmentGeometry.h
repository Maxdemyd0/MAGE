// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// MAGE - geometry and CPU-side data shared by the OpenGL and Vulkan environment render paths:
// procedural vegetation meshes (grass clump, bush, tree) and the 32 m instance clusters.

#include "renderer/EnvironmentRender.h"
#include "renderer/Mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mage::envgeo {

constexpr int kInstanceFloats = 8;  // position + scale, rotation, tint, layer, seed
constexpr int kParticleFloats = 20; // 5 x vec4 (see the particle compute shaders)
constexpr int kWaterGrid = 128;

inline uint32_t HashU(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
inline float Rand01(uint32_t& s) { s = HashU(s + 0x9E3779B9u); return static_cast<float>(s & 0xFFFFFF) / 16777216.0f; }

inline MeshData GrassClump() {
    MeshData m;
    uint32_t seed = 7;
    for (int b = 0; b < 9; ++b) {
        const float angle = Rand01(seed) * 6.2832f, r = Rand01(seed) * 0.14f;
        const float h = 0.28f + Rand01(seed) * 0.3f, w = 0.025f + Rand01(seed) * 0.02f;
        const glm::vec3 base(std::cos(angle) * r, 0.0f, std::sin(angle) * r);
        const float face = Rand01(seed) * 6.2832f;
        const glm::vec3 side(std::cos(face) * w, 0.0f, std::sin(face) * w);
        const glm::vec3 lean(std::cos(angle) * h * 0.25f * Rand01(seed), 0.0f, std::sin(angle) * h * 0.25f * Rand01(seed));
        const glm::vec3 n = glm::normalize(glm::vec3(-side.z, 0.0f, side.x) + glm::vec3(0, 1.5f, 0));
        const uint32_t i0 = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({base - side, n, {0.0f, 0.0f}});
        m.vertices.push_back({base + side, n, {1.0f, 0.0f}});
        m.vertices.push_back({base + side * 0.5f + lean * 0.6f + glm::vec3(0, h * 0.6f, 0), n, {1.0f, 0.6f}});
        m.vertices.push_back({base - side * 0.5f + lean * 0.6f + glm::vec3(0, h * 0.6f, 0), n, {0.0f, 0.6f}});
        m.vertices.push_back({base + lean + glm::vec3(0, h, 0), n, {0.5f, 1.0f}});
        for (uint32_t t : {0u, 1u, 2u, 0u, 2u, 3u, 3u, 2u, 4u}) m.indices.push_back(i0 + t);
    }
    return m;
}

inline MeshData Blob(int stacks, int slices, const glm::vec3& center, const glm::vec3& radius, uint32_t seed) {
    MeshData s = Primitives::Sphere(stacks, slices);
    for (Vertex& v : s.vertices) {
        const glm::vec3 d = glm::normalize(v.position + glm::vec3(1e-5f));
        const float n = 0.85f + 0.3f * static_cast<float>(HashU(seed ^ HashU(static_cast<uint32_t>((d.x * 7 + 11) * 13) ^ HashU(static_cast<uint32_t>((d.y * 7 + 11) * 17)) ^ static_cast<uint32_t>((d.z * 7 + 11) * 19))) & 255) / 255.0f;
        v.position = center + d * radius * n;
        v.normal = glm::normalize(d / radius);
    }
    return s;
}

inline void Append(MeshData& to, const MeshData& from) {
    const uint32_t base = static_cast<uint32_t>(to.vertices.size());
    to.vertices.insert(to.vertices.end(), from.vertices.begin(), from.vertices.end());
    for (uint32_t i : from.indices) to.indices.push_back(base + i);
}

// The five meshes every vegetation instance is drawn with (registered in a MeshLibrary once).
struct VegetationMeshes {
    MeshHandle grass = InvalidMesh, bush = InvalidMesh, trunk = InvalidMesh, canopy = InvalidMesh, canopyLow = InvalidMesh;
    bool Valid() const { return grass != InvalidMesh && bush != InvalidMesh && trunk != InvalidMesh && canopy != InvalidMesh && canopyLow != InvalidMesh; }
};

inline VegetationMeshes CreateVegetationMeshes(MeshLibrary& meshes) {
    VegetationMeshes v;
    v.grass = meshes.Add("veg_grass", GrassClump());
    v.bush = meshes.Add("veg_bush", Blob(7, 10, {0.0f, 0.55f, 0.0f}, {0.75f, 0.6f, 0.75f}, 11));
    MeshData trunk = Primitives::Cylinder(8);
    for (Vertex& p : trunk.vertices) {
        const float taper = 0.32f * (1.0f - 0.35f * (p.position.y + 0.5f));
        p.position = glm::vec3(p.position.x * taper, (p.position.y + 0.5f) * 3.6f, p.position.z * taper);
    }
    v.trunk = meshes.Add("veg_trunk", trunk);
    MeshData canopy = Blob(8, 12, {0.0f, 4.3f, 0.0f}, {1.7f, 1.4f, 1.7f}, 21);
    Append(canopy, Blob(6, 9, {0.8f, 3.6f, 0.4f}, {1.1f, 0.95f, 1.1f}, 22));
    Append(canopy, Blob(6, 9, {-0.7f, 3.8f, -0.5f}, {1.1f, 1.0f, 1.1f}, 23));
    Append(canopy, Blob(6, 9, {0.1f, 5.3f, 0.2f}, {1.0f, 0.8f, 1.0f}, 24));
    v.canopy = meshes.Add("veg_canopy", canopy);
    v.canopyLow = meshes.Add("veg_canopy_low", Blob(5, 7, {0.0f, 4.2f, 0.0f}, {1.9f, 1.6f, 1.9f}, 25));
    return v;
}

// A run of instances of one kind inside one 32 m cell (culled and drawn as an instanced range).
struct VegetationCluster { uint32_t first, count; int kind; glm::vec3 min, max; };

// Sorts the instances into clusters and packs them (kInstanceFloats floats each, same layout as the GL vertex buffer).
inline void BuildVegetationClusters(const EnvRenderSettings& e, std::vector<float>& instData, std::vector<VegetationCluster>& clusters) {
    struct Item { uint64_t key; const VegetationInstance* v; int kind; };
    std::vector<Item> items;
    clusters.clear();
    instData.clear();
    if (!e.vegetation) return;
    items.reserve(e.vegetation->size());
    for (const VegetationInstance& v : *e.vegetation) {
        const int kind = v.layer < e.vegetationLayers.size() ? static_cast<int>(e.vegetationLayers[v.layer].kind) : 0;
        const int64_t cx = static_cast<int64_t>(std::floor(v.position.x / 32.0f)), cz = static_cast<int64_t>(std::floor(v.position.z / 32.0f));
        items.push_back({(static_cast<uint64_t>(kind) << 60) ^ (static_cast<uint64_t>(cx & 0x3FFFFFFF) << 30) ^ static_cast<uint64_t>(cz & 0x3FFFFFFF), &v, kind});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.key < b.key; });
    instData.resize(items.size() * kInstanceFloats);
    for (size_t i = 0; i < items.size(); ++i) {
        const VegetationInstance& v = *items[i].v;
        float* d = &instData[i * kInstanceFloats];
        d[0] = v.position.x; d[1] = v.position.y; d[2] = v.position.z; d[3] = v.scale;
        d[4] = v.rotation; d[5] = v.tint; d[6] = static_cast<float>(v.layer);
        d[7] = static_cast<float>(HashU(static_cast<uint32_t>(i) * 2654435761u + static_cast<uint32_t>(v.position.x * 97.0f)) & 0xFFFF) / 65535.0f;
        const float reach = items[i].kind == 2 ? 7.0f * v.scale : items[i].kind == 1 ? 1.5f * v.scale : 0.8f;
        if (clusters.empty() || items[i].key != items[i - 1].key) clusters.push_back({static_cast<uint32_t>(i), 0, items[i].kind, v.position, v.position});
        VegetationCluster& c = clusters.back();
        ++c.count;
        c.min = glm::min(c.min, v.position - glm::vec3(reach, 0.0f, reach));
        c.max = glm::max(c.max, v.position + glm::vec3(reach, reach * (items[i].kind == 2 ? 1.0f : 1.2f), reach));
    }
}

} // namespace mage::envgeo
