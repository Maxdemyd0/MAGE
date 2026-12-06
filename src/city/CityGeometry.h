// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Procedural urban construction. Everything is generated from the serialized city description
// (road network + optional "district" section); nothing is hardcoded. Output is plain CPU mesh
// data (positions / normals / uvs / vertex colours) grouped by material class and streaming
// chunk, plus collision boxes and dynamic-prop descriptors, so any renderer backend (OpenGL,
// Vulkan, software) can upload it. World axes: sim (x, y) -> world (x, height, y); +Y is up.
//
// Generated: road surfaces, intersections with corner fillets, kerbs and sidewalks, lane
// markings (centre, edge, lane dividers, stop lines), zebra crosswalks, parking stalls, traffic
// signal poles/heads, modular buildings (apartments, glass towers, storefront shophouses,
// houses) with windows / awnings / signs / roofs, street furniture (benches, bins, hydrants,
// bus shelters), streetlights, street trees and palms, parks, beach/sand and water.

#include "city/CityDesc.h"
#include "city/RoadNetwork.h"

#include <cstdint>
#include <string>

namespace mage::city {

struct CityVertex {
    glm::vec3 pos{0.0f};
    glm::vec3 normal{0, 1, 0};
    glm::vec2 uv{0.0f};
    glm::vec3 color{1.0f};
};

// Material classes (the renderer maps these to its own shaders; per-vertex colour is the albedo).
enum class MaterialClass : uint8_t {
    Asphalt,    // rough dark road surface
    Concrete,   // sidewalks, kerbs, plazas
    Marking,    // painted lines (drawn with a depth bias / decal)
    Paint,      // building walls, props (rough, coloured)
    Glass,      // window panes (smooth, reflective; tinted)
    Emissive,   // lit windows, lamps, signs, signal lenses: colour is radiance scale
    Foliage,    // leaves / grass (double sided)
    Wood,       // trunks, benches
    Water,      // water surface
    Sand,
    Metal,      // poles, car bodies' trim
    Count
};

struct CityMeshData {
    MaterialClass material = MaterialClass::Paint;
    std::vector<CityVertex> vertices;
    std::vector<uint32_t> indices;
    glm::vec3 boundsMin{1e30f}, boundsMax{-1e30f};
    size_t TriangleCount() const { return indices.size() / 3; }
};

struct CityCollider {
    enum class Kind : uint8_t { Building, Prop, Tree, Water } kind = Kind::Building;
    glm::vec3 center{0.0f};
    glm::vec3 halfExtents{0.5f};
    float yaw = 0.0f;
};

struct CityChunk {
    int cx = 0, cz = 0;
    std::vector<CityMeshData> meshes;   // one per material class that has geometry
    std::vector<CityCollider> colliders;
    size_t Triangles() const;
};

// Props whose look changes at runtime (the app spawns entities for them).
struct CitySignalHead {
    NodeId node = kNone;
    RoadId road = kNone;
    int roadEnd = 0;            // which end of the road meets the node
    int phase = -1;
    glm::vec3 position{0.0f};   // centre of the head
    float yaw = 0.0f;           // faces the approaching traffic
};
struct CityLamp {
    glm::vec3 position{0.0f};
    float intensity = 1.0f;
};

struct CityBuildingInfo {
    glm::vec3 center{0.0f};
    glm::vec2 size{10.0f, 10.0f};
    float height = 10.0f, yaw = 0.0f;
    int floors = 3;
    int style = 0;              // 0 apartment, 1 glass tower, 2 shophouse, 3 house, 4 beach hotel
    bool storefront = false;
    std::string name;
};

struct DistrictDesc {
    uint64_t seed = 1;
    Vec2 downtownCenter{0, 0};
    float downtownRadius = 150.0f;
    float groundSize = 1200.0f;              // half extent of the ground plane
    struct Rect { Vec2 min, max; };
    std::vector<Rect> water, sand, parks, plazas;
    bool palms = true;                        // palms along boulevards / waterfront, otherwise broadleaf street trees
    float lampSpacing = 32.0f;
    float treeSpacing = 17.0f;
    float chunkSize = 160.0f;
    bool storefronts = true;
};

bool ParseDistrictDesc(const std::string& jsonText, DistrictDesc& out, std::string* error = nullptr);
bool LoadDistrictDescFile(const std::string& path, DistrictDesc& out, std::string* error = nullptr);

struct CityGeometry {
    std::vector<CityChunk> chunks;
    std::vector<CitySignalHead> signalHeads;
    std::vector<CityLamp> lamps;
    std::vector<CityBuildingInfo> buildings;
    struct Stats {
        size_t triangles = 0, vertices = 0, colliders = 0, buildings = 0, lamps = 0, trees = 0, props = 0, crosswalks = 0, signalHeads = 0;
    } stats;
    // Rejected placements (kept for diagnostics / tests).
    size_t rejectedBuildings = 0;

    const CityChunk* FindChunk(int cx, int cz) const;
    size_t TriangleCount() const { return stats.triangles; }
};

// Builds the whole district. Deterministic for (network, district desc).
CityGeometry BuildCityGeometry(const RoadNetwork& net, const DistrictDesc& district);

// ---- vehicle / pedestrian prototypes (procedural, original) ---------------------------------------------
struct CityModelPart {
    std::string name;
    CityMeshData mesh;
    glm::vec3 pivot{0.0f};      // local rotation pivot (wheel axle / joint)
};
struct CityModel {
    std::vector<CityModelPart> parts;
    float length = 4.5f, width = 1.8f, height = 1.5f;
    float wheelBase = 2.7f, wheelRadius = 0.33f;
};
// variant selects body style and colour (hash of the persistent id).
CityModel BuildVehicleModel(uint32_t variant);
CityModel BuildPedestrianModel(uint32_t variant);
// Limb angles (radians) for a walking pose from the visual state.
struct PedPose {
    float legL = 0, legR = 0, armL = 0, armR = 0, bob = 0, lean = 0;
};
PedPose ComputePedPose(float stridePhase, float speed);

} // namespace mage::city
