// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// Serialized city description (JSON, version 1). The runtime never hardcodes a city: everything the
// network builder needs comes from a CityDesc loaded from text or a file.
//
//   {"version":1,
//    "signalTiming":{"green":20,"yellow":3,"allRed":2},
//    "nodes":[{"pos":[x,z],"signal":"auto|on|off","offset":0}],
//    "roads":[{"a":0,"b":1,"lanes":1,"laneWidth":3.4,"speed":13.9,"sidewalk":2.5,"oneWay":false}],
//    "parking":[{"road":0,"side":1,"t":0.3,"length":6}],
//    "crossings":[{"road":0,"t":0.5}],
//    "pois":[{"pos":[x,z],"kind":"home|work|shop|park|transit","shelter":false}]}

#include "city/CityTypes.h"

namespace mage::city {

enum class SignalMode : uint8_t { Auto, On, Off };

struct NodeDesc {
    Vec2 pos{0, 0};
    SignalMode signal = SignalMode::Auto; // Auto: signalized when 3+ roads meet
    float signalOffset = 0.0f;            // seconds
};

struct RoadDesc {
    NodeId a = 0, b = 0;
    int lanesPerDir = 1;       // 1..4
    float laneWidth = 3.4f;
    float speedLimit = 13.9f;  // m/s
    float sidewalk = 2.5f;     // width on each side
    bool oneWay = false;       // only a -> b lanes
};

struct ParkingDesc {
    RoadId road = 0;
    int side = 1;      // +1: kerb of the a->b direction, -1: kerb of the b->a direction
    float t = 0.5f;    // 0..1 along the road
    float length = 6.0f;
};

struct CrossingDesc {
    RoadId road = 0;
    float t = 0.5f;
};

struct PoiDesc {
    Vec2 pos{0, 0};
    PoiKind kind = PoiKind::Shop;
    bool shelter = false; // pedestrians may wait here out of the rain
};

struct SignalTimingDesc {
    float green = 20.0f, yellow = 3.0f, allRed = 2.0f;
};

struct CityDesc {
    std::vector<NodeDesc> nodes;
    std::vector<RoadDesc> roads;
    std::vector<ParkingDesc> parking;
    std::vector<CrossingDesc> crossings;
    std::vector<PoiDesc> pois;
    SignalTimingDesc timing;
};

// Parse/validate. Returns false and fills *error (when non-null) with a human readable reason.
bool ParseCityDesc(const std::string& json, CityDesc& out, std::string* error = nullptr);
bool LoadCityDescFile(const std::string& path, CityDesc& out, std::string* error = nullptr);
std::string SerializeCityDesc(const CityDesc& desc);
bool SaveCityDescFile(const std::string& path, const CityDesc& desc, std::string* error = nullptr);
// Semantic checks shared by parser and builder (indices in range, sane widths, road length).
bool ValidateCityDesc(const CityDesc& desc, std::string* error);

} // namespace mage::city
