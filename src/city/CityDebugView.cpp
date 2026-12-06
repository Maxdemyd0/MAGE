#define _CRT_SECURE_NO_WARNINGS
// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "city/CityDebugView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>

namespace mage::city {

namespace {
constexpr float kPi = 3.14159265358979f;
using V3 = glm::vec3;

float Saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
V3 Mix(V3 a, V3 b, float t) { return a + (b - a) * t; }

uint32_t Crc32(const uint8_t* d, size_t n, uint32_t crc = 0xFFFFFFFFu) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ d[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}
void Put32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}
void Chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    Put32(out, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> td(type, type + 4);
    td.insert(td.end(), data.begin(), data.end());
    out.insert(out.end(), td.begin(), td.end());
    Put32(out, Crc32(td.data(), td.size()) ^ 0xFFFFFFFFu);
}

uint8_t ToByte(float x) {
    const float g = std::pow(Saturate(x), 1.0f / 2.2f);
    return static_cast<uint8_t>(std::lround(g * 255.0f));
}

uint32_t HashU(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
float Rand01(uint32_t x) { return static_cast<float>(HashU(x) & 0xFFFFFF) / 16777216.0f; }

} // namespace

void CityImage::Set(int x, int y, glm::vec3 c) {
    if (x < 0 || y < 0 || x >= width || y >= height) return;
    uint8_t* p = &rgb[(static_cast<size_t>(y) * width + x) * 3];
    p[0] = ToByte(c.r);
    p[1] = ToByte(c.g);
    p[2] = ToByte(c.b);
}
glm::vec3 CityImage::Get(int x, int y) const {
    const uint8_t* p = &rgb[(static_cast<size_t>(y) * width + x) * 3];
    return {p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f};
}

bool WritePng(const std::string& path, const CityImage& img) {
    if (img.width <= 0 || img.height <= 0) return false;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(img.height) * (img.width * 3 + 1));
    for (int y = 0; y < img.height; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), img.rgb.begin() + static_cast<size_t>(y) * img.width * 3, img.rgb.begin() + static_cast<size_t>(y + 1) * img.width * 3);
    }
    // zlib stream with stored blocks
    std::vector<uint8_t> z = {0x78, 0x01};
    size_t pos = 0;
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) {
        a = (a + v) % 65521u;
        b = (b + a) % 65521u;
    }
    while (pos < raw.size()) {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n >= raw.size() ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n & 0xFF));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n & 0xFF));
        z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    Put32(z, (b << 16) | a);
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> ihdr;
    Put32(ihdr, static_cast<uint32_t>(img.width));
    Put32(ihdr, static_cast<uint32_t>(img.height));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    Chunk(out, "IHDR", ihdr);
    Chunk(out, "IDAT", z);
    Chunk(out, "IEND", {});
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

SkyState ComputeSky(float hour) {
    SkyState s;
    const float h = std::fmod(std::fmod(hour, 24.0f) + 24.0f, 24.0f);
    const float ang = (h - 6.0f) / 12.0f * kPi; // sunrise 6, noon 12 (elevation peak), sunset 18
    const float elev = std::sin(ang) * 1.15f;    // slightly above the horizon range
    const float az = (h - 12.0f) * 0.2f;
    const float e = std::clamp(elev, -0.6f, 1.0f);
    s.sunDir = glm::normalize(V3(std::sin(az) * std::sqrt(1.0f - e * e), e, -std::cos(az) * std::sqrt(1.0f - e * e)));
    const float day = Saturate((e + 0.08f) / 0.35f);
    s.night = 1.0f - Saturate((e + 0.25f) / 0.35f);
    const float golden = Saturate(1.0f - std::fabs(e - 0.08f) / 0.25f) * (e > -0.2f ? 1.0f : 0.0f);
    s.sunColor = Mix(V3(1.0f, 0.95f, 0.88f) * 2.1f, V3(1.0f, 0.55f, 0.25f) * 1.8f, golden) * day;
    const V3 dayTop(0.18f, 0.42f, 0.85f), dayHor(0.70f, 0.82f, 0.95f);
    const V3 duskTop(0.18f, 0.2f, 0.45f), duskHor(0.98f, 0.55f, 0.32f);
    const V3 nightTop(0.01f, 0.015f, 0.05f), nightHor(0.04f, 0.05f, 0.1f);
    V3 top = Mix(dayTop, duskTop, golden), hor = Mix(dayHor, duskHor, golden);
    s.skyTop = Mix(nightTop, top, 1.0f - s.night);
    s.skyHorizon = Mix(nightHor, hor, 1.0f - s.night);
    return s;
}

// ====================================================================================== rasterizer
namespace {

struct RVert {
    V3 view;       // camera space, z forward
    V3 color;
    float alpha = 1.0f;
};

class Raster {
public:
    int w = 0, h = 0;
    std::vector<float> color;   // rgb per pixel
    std::vector<float> depth;   // view-space z
    float focal = 1.0f;

    void Init(int width, int height, float f) {
        w = width;
        h = height;
        focal = f;
        color.assign(static_cast<size_t>(w) * h * 3, 0.0f);
        depth.assign(static_cast<size_t>(w) * h, 1e30f);
    }
    void Triangle(const RVert& a, const RVert& b, const RVert& c) {
        constexpr float kNear = 0.15f;
        std::array<RVert, 3> in = {a, b, c};
        std::array<RVert, 4> out;
        int n = 0;
        for (int i = 0; i < 3; ++i) {
            const RVert& p = in[i];
            const RVert& q = in[(i + 1) % 3];
            const bool pin = p.view.z > kNear, qin = q.view.z > kNear;
            if (pin) out[n++] = p;
            if (pin != qin) {
                const float t = (kNear - p.view.z) / (q.view.z - p.view.z);
                RVert m;
                m.view = Mix(p.view, q.view, t);
                m.color = Mix(p.color, q.color, t);
                out[n++] = m;
            }
            if (n >= 4) break;
        }
        if (n < 3) return;
        Raw(out[0], out[1], out[2]);
        if (n == 4) Raw(out[0], out[2], out[3]);
    }

private:
    void Raw(const RVert& a, const RVert& b, const RVert& c) {
        const float cx = w * 0.5f, cy = h * 0.5f;
        auto proj = [&](const RVert& v) { return glm::vec2(cx + v.view.x / v.view.z * focal, cy - v.view.y / v.view.z * focal); };
        const glm::vec2 pa = proj(a), pb = proj(b), pc = proj(c);
        const float area = (pb.x - pa.x) * (pc.y - pa.y) - (pb.y - pa.y) * (pc.x - pa.x);
        if (std::fabs(area) < 1e-6f) return;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({pa.x, pb.x, pc.x})))), x1 = std::min(w - 1, static_cast<int>(std::ceil(std::max({pa.x, pb.x, pc.x}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({pa.y, pb.y, pc.y})))), y1 = std::min(h - 1, static_cast<int>(std::ceil(std::max({pa.y, pb.y, pc.y}))));
        if (x0 > x1 || y0 > y1) return;
        const float iza = 1.0f / a.view.z, izb = 1.0f / b.view.z, izc = 1.0f / c.view.z;
        const float inv = 1.0f / area;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                float w0 = ((pb.x - px) * (pc.y - py) - (pb.y - py) * (pc.x - px)) * inv;
                float w1 = ((pc.x - px) * (pa.y - py) - (pc.y - py) * (pa.x - px)) * inv;
                float w2 = 1.0f - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                const float iz = w0 * iza + w1 * izb + w2 * izc;
                const float z = 1.0f / iz;
                const size_t di = static_cast<size_t>(y) * w + x;
                if (z >= depth[di]) continue;
                depth[di] = z;
                const V3 col = (a.color * (w0 * iza) + b.color * (w1 * izb) + c.color * (w2 * izc)) * z;
                float* p = &color[di * 3];
                p[0] = col.r;
                p[1] = col.g;
                p[2] = col.b;
            }
        }
    }
};

struct Camera {
    V3 eye, f, r, u;
    V3 ToView(V3 p) const { const V3 d = p - eye; return {glm::dot(d, r), glm::dot(d, u), glm::dot(d, f)}; }
};

Camera MakeCamera(const CityCamera& c) {
    Camera cam;
    cam.eye = c.position;
    cam.f = glm::normalize(c.target - c.position);
    cam.r = glm::cross(cam.f, V3(0, 1, 0));
    if (glm::length(cam.r) < 1e-5f) cam.r = V3(1, 0, 0);
    cam.r = glm::normalize(cam.r);
    cam.u = glm::cross(cam.r, cam.f);
    return cam;
}

V3 SkyColor(const SkyState& sky, V3 dir) {
    const float t = Saturate(dir.y * 1.6f);
    V3 c = Mix(sky.skyHorizon, sky.skyTop, std::pow(t, 0.7f));
    const float sd = Saturate(glm::dot(dir, sky.sunDir));
    c += sky.sunColor * (std::pow(sd, 600.0f) * 3.0f + std::pow(sd, 12.0f) * 0.15f);
    return c;
}

V3 Shade(MaterialClass mc, V3 albedo, V3 normal, V3 pos, V3 eye, const SkyState& sky, float rain, float fogDensity) {
    V3 n = glm::normalize(normal);
    const V3 toEye = eye - pos;
    const float dist = glm::length(toEye);
    const V3 v = toEye / std::max(dist, 1e-3f);
    if (glm::dot(n, v) < 0.0f) n = -n;
    const float ndl = std::max(0.0f, glm::dot(n, sky.sunDir));
    const V3 ambient = Mix(sky.skyHorizon * 0.55f, sky.skyTop * 0.75f, n.y * 0.5f + 0.5f) * 0.65f + V3(0.05f, 0.045f, 0.04f) * (1.0f - sky.night);
    V3 col;
    albedo = glm::clamp(albedo, V3(0.0f), V3(1.0f));
    const float wetDark = 1.0f - 0.45f * rain;
    switch (mc) {
    case MaterialClass::Emissive: {
        // lit windows / signs / lamps: dim by day, strong by night
        const float k = 0.25f + 2.6f * sky.night;
        col = albedo * k;
        break;
    }
    case MaterialClass::Glass: {
        const float fres = 0.1f + 0.7f * std::pow(1.0f - Saturate(glm::dot(n, v)), 3.0f);
        const V3 refl = SkyColor(sky, glm::reflect(-v, n));
        col = albedo * (ambient * 0.5f + sky.sunColor * ndl * 0.2f) + refl * (fres + 0.3f);
        break;
    }
    case MaterialClass::Water: {
        const float fres = 0.25f + 0.7f * std::pow(1.0f - Saturate(glm::dot(n, v)), 4.0f);
        const V3 refl = SkyColor(sky, glm::reflect(-v, n));
        col = Mix(albedo * (ambient + sky.sunColor * 0.1f), refl, fres);
        break;
    }
    case MaterialClass::Asphalt: {
        col = albedo * (sky.sunColor * ndl * 0.8f + ambient) * wetDark;
        if (rain > 0.0f) col = Mix(col, SkyColor(sky, glm::reflect(-v, n)) * 0.5f, 0.25f * rain);
        break;
    }
    case MaterialClass::Foliage: {
        const float tr = std::fabs(glm::dot(n, sky.sunDir));
        col = albedo * (sky.sunColor * (0.55f * ndl + 0.25f * tr) + ambient * 1.1f);
        break;
    }
    default: {
        const float low = 0.78f + 0.22f * Saturate((pos.y) / 5.0f); // cheap occlusion near the ground
        col = albedo * (sky.sunColor * ndl + ambient * low);
        if (mc == MaterialClass::Marking) col *= 1.1f;
        if (rain > 0.0f) col *= wetDark;
        break;
    }
    }
    // distance fog towards the horizon colour
    const float fog = 1.0f - std::exp(-dist * fogDensity * (1.0f + rain * 3.0f));
    return Mix(col, sky.skyHorizon * (0.9f - 0.2f * rain), Saturate(fog));
}

// Cached procedural models keyed by the visual variant.
struct ModelCache {
    std::map<uint32_t, CityModel> vehicles, peds;
    const CityModel& Vehicle(uint32_t variant) {
        const uint32_t key = variant % 5 + 5 * ((variant / 5) % 8);
        auto it = vehicles.find(key);
        if (it == vehicles.end()) it = vehicles.emplace(key, BuildVehicleModel(key)).first;
        return it->second;
    }
    const CityModel& Ped(uint32_t variant) {
        const uint32_t key = variant % 5 + 5 * ((variant / 5) % 8) + 40 * ((variant / 40) % 5) + 200 * ((variant / 200) % 5);
        auto it = peds.find(key);
        if (it == peds.end()) it = peds.emplace(key, BuildPedestrianModel(key)).first;
        return it->second;
    }
};

glm::mat3 RotY(float a) {
    const float s = std::sin(a), c = std::cos(a);
    return glm::mat3(V3(c, 0, -s), V3(0, 1, 0), V3(s, 0, c));
}
glm::mat3 RotX(float a) {
    const float s = std::sin(a), c = std::cos(a);
    return glm::mat3(V3(1, 0, 0), V3(0, c, s), V3(0, -s, c));
}

} // namespace

// ====================================================================================== scene
CityImage RenderScene(const CityGeometry& geo, const CityWorld* world, const CityCamera& cam, const CitySceneSettings& st) {
    const int ss = std::max(1, st.supersample);
    const int W = st.width * ss, Hh = st.height * ss;
    const Camera camera = MakeCamera(cam);
    SkyState sky = ComputeSky(st.hour);
    if (st.rain > 0.0f) { // overcast: desaturated, dimmer sky and weaker sun
        const float lum = 0.35f + 0.5f * (1.0f - sky.night);
        sky.skyTop = Mix(sky.skyTop, V3(lum * 0.62f), st.rain * 0.85f);
        sky.skyHorizon = Mix(sky.skyHorizon, V3(lum * 0.78f), st.rain * 0.85f);
        sky.sunColor *= 1.0f - 0.8f * st.rain;
    }
    Raster ras;
    ras.Init(W, Hh, 0.5f * Hh / std::tan(cam.fovYDegrees * kPi / 360.0f));
    // sky background
    for (int y = 0; y < Hh; ++y)
        for (int x = 0; x < W; ++x) {
            const float nx = (x - W * 0.5f) / ras.focal, ny = -(y - Hh * 0.5f) / ras.focal;
            const V3 dir = glm::normalize(camera.f + camera.r * nx + camera.u * ny);
            const V3 c = SkyColor(sky, dir);
            float* p = &ras.color[(static_cast<size_t>(y) * W + x) * 3];
            p[0] = c.r;
            p[1] = c.g;
            p[2] = c.b;
        }
    auto emitMesh = [&](const CityMeshData& m, const glm::mat3& R, V3 T, V3 tint, float emissiveScale, bool useTint) {
        std::vector<RVert> rv(m.vertices.size());
        for (size_t i = 0; i < m.vertices.size(); ++i) {
            const CityVertex& v = m.vertices[i];
            const V3 wp = R * v.pos + T;
            const V3 wn = R * v.normal;
            V3 albedo = useTint ? v.color * tint : v.color;
            if (m.material == MaterialClass::Emissive) albedo *= emissiveScale;
            rv[i].view = camera.ToView(wp);
            rv[i].color = Shade(m.material, albedo, wn, wp, camera.eye, sky, st.rain, st.fogDensity);
        }
        for (size_t i = 0; i + 2 < m.indices.size(); i += 3) ras.Triangle(rv[m.indices[i]], rv[m.indices[i + 1]], rv[m.indices[i + 2]]);
    };
    const glm::mat3 I(1.0f);
    for (const CityChunk& c : geo.chunks) {
        // chunk culling by bounding sphere is skipped: the preview draws the whole district
        for (const CityMeshData& m : c.meshes) emitMesh(m, I, V3(0.0f), V3(1.0f), 1.0f, false);
    }
    // agents
    struct Glow { V3 pos; V3 color; float radius; };
    std::vector<Glow> glows;
    if (st.drawAgents && world) {
        ModelCache cache;
        Registry& reg = world->GetRegistry();
        reg.Each<CityAgentComponent, TransformComponent>([&](Entity e, CityAgentComponent& ag, TransformComponent& tf) {
            const float yaw = std::atan2(2.0f * (tf.rotation.w * tf.rotation.y + tf.rotation.x * tf.rotation.z), 1.0f - 2.0f * (tf.rotation.y * tf.rotation.y + tf.rotation.x * tf.rotation.x));
            const glm::mat3 R = RotY(yaw);
            const V3 T = tf.position + V3(0, 0.0f, 0);
            if (ag.kind == AgentKind::Vehicle) {
                const CityModel& mdl = cache.Vehicle(ag.variant);
                const CityVehicleVisual* vis = reg.TryGet<CityVehicleVisual>(e);
                for (const CityModelPart& part : mdl.parts) {
                    if (part.name == "headlights" && vis && !vis->headlights && sky.night > 0.2f) continue;
                    if (part.name == "brakelights") {
                        const bool on = vis && vis->brakeLights;
                        emitMesh(part.mesh, R, T, V3(1.0f), on ? 1.0f : 0.12f, true);
                        if (on) glows.push_back({R * V3(0, mdl.height * 0.45f, -mdl.length * 0.5f) + T, V3(1.0f, 0.1f, 0.05f), 0.9f});
                        continue;
                    }
                    if (part.name.rfind("wheel_", 0) == 0 && vis) {
                        const bool front = part.name[6] == 'F';
                        const float spin = -vis->wheelAngle;
                        // rotate about the axle through the pivot, then steer (front only), then body yaw
                        const glm::mat3 Rs = RotY(front ? vis->steerAngle : 0.0f) * RotX(spin);
                        CityMeshData rotated = part.mesh;
                        for (CityVertex& v : rotated.vertices) {
                            v.pos = Rs * (v.pos - part.pivot) + part.pivot;
                            v.normal = Rs * v.normal;
                        }
                        emitMesh(rotated, R, T, V3(1.0f), 1.0f, false);
                        continue;
                    }
                    emitMesh(part.mesh, R, T, V3(1.0f), 1.0f, false);
                }
                if (vis && vis->headlights) {
                    for (float sx : {-0.6f, 0.6f}) glows.push_back({R * V3(sx, mdl.height * 0.4f, mdl.length * 0.5f + 0.1f) + T, V3(1.0f, 0.93f, 0.75f), 1.6f});
                }
            } else {
                const CityModel& mdl = cache.Ped(ag.variant);
                const CityPedVisual* vis = reg.TryGet<CityPedVisual>(e);
                const PedPose pose = vis ? ComputePedPose(vis->stridePhase, vis->speed) : PedPose{};
                for (const CityModelPart& part : mdl.parts) {
                    CityMeshData rotated = part.mesh;
                    float ang = 0.0f;
                    if (part.name == "legL") ang = pose.legL;
                    else if (part.name == "legR") ang = pose.legR;
                    else if (part.name == "armL") ang = pose.armL;
                    else if (part.name == "armR") ang = pose.armR;
                    const glm::mat3 Rl = RotX(ang);
                    for (CityVertex& v : rotated.vertices) {
                        v.pos = Rl * (v.pos - part.pivot) + part.pivot + V3(0, pose.bob, 0);
                        v.normal = Rl * v.normal;
                    }
                    emitMesh(rotated, R, T, V3(1.0f), 1.0f, false);
                }
                if (vis && vis->umbrella) {
                    CityMeshData canopy;
                    canopy.material = MaterialClass::Paint;
                    const V3 top(0, 2.15f, 0);
                    const V3 col = V3(0.2f, 0.25f, 0.6f);
                    for (int i = 0; i < 10; ++i) {
                        const float a0 = 2.0f * kPi * i / 10, a1 = 2.0f * kPi * (i + 1) / 10;
                        const V3 p0(std::sin(a0) * 0.55f, 1.98f, std::cos(a0) * 0.55f), p1(std::sin(a1) * 0.55f, 1.98f, std::cos(a1) * 0.55f);
                        const uint32_t b = static_cast<uint32_t>(canopy.vertices.size());
                        canopy.vertices.push_back({top, {0, 1, 0}, {0, 0}, (i & 1) ? col : col * 1.5f});
                        canopy.vertices.push_back({p0, glm::normalize(p0 - V3(0, 1.5f, 0)), {0, 0}, (i & 1) ? col : col * 1.5f});
                        canopy.vertices.push_back({p1, glm::normalize(p1 - V3(0, 1.5f, 0)), {0, 0}, (i & 1) ? col : col * 1.5f});
                        canopy.indices.insert(canopy.indices.end(), {b, b + 1, b + 2});
                    }
                    emitMesh(canopy, R, T, V3(1.0f), 1.0f, false);
                }
            }
        });
    }
    if (st.drawLights && sky.night > 0.25f) {
        for (const CityLamp& l : geo.lamps) glows.push_back({l.position + V3(0, 0.3f, 0), V3(1.0f, 0.82f, 0.55f), 4.5f});
    }
    // downsample to the output size and add glow sprites + rain
    CityImage img;
    img.Resize(st.width, st.height);
    std::vector<float> out(static_cast<size_t>(st.width) * st.height * 3, 0.0f);
    for (int y = 0; y < st.height; ++y)
        for (int x = 0; x < st.width; ++x) {
            V3 acc(0.0f);
            for (int sy = 0; sy < ss; ++sy)
                for (int sx = 0; sx < ss; ++sx) {
                    const float* p = &ras.color[(static_cast<size_t>(y * ss + sy) * W + (x * ss + sx)) * 3];
                    acc += V3(p[0], p[1], p[2]);
                }
            acc /= static_cast<float>(ss * ss);
            float* o = &out[(static_cast<size_t>(y) * st.width + x) * 3];
            o[0] = acc.r;
            o[1] = acc.g;
            o[2] = acc.b;
        }
    const float focalOut = ras.focal / ss;
    const float intensityScale = 0.6f + 1.8f * sky.night;
    for (const Glow& g : glows) {
        const V3 vp = camera.ToView(g.pos);
        if (vp.z < 0.5f) continue;
        const float sx = st.width * 0.5f + vp.x / vp.z * focalOut, sy = st.height * 0.5f - vp.y / vp.z * focalOut;
        const float rad = std::max(2.0f, g.radius * focalOut / vp.z * 0.35f);
        if (rad > 220.0f) continue;
        // occlusion test against the depth buffer at the glow centre
        const int cxp = static_cast<int>(sx * ss), cyp = static_cast<int>(sy * ss);
        if (cxp < 0 || cyp < 0 || cxp >= W || cyp >= Hh) continue;
        if (ras.depth[static_cast<size_t>(cyp) * W + cxp] < vp.z - 0.6f) continue;
        const int r = static_cast<int>(std::ceil(rad * 2.5f));
        for (int yy = std::max(0, static_cast<int>(sy) - r); yy <= std::min(st.height - 1, static_cast<int>(sy) + r); ++yy)
            for (int xx = std::max(0, static_cast<int>(sx) - r); xx <= std::min(st.width - 1, static_cast<int>(sx) + r); ++xx) {
                const float d2 = ((xx + 0.5f - sx) * (xx + 0.5f - sx) + (yy + 0.5f - sy) * (yy + 0.5f - sy)) / (rad * rad);
                const float a = std::exp(-d2 * 1.6f) * intensityScale * 0.9f;
                if (a < 0.004f) continue;
                float* o = &out[(static_cast<size_t>(yy) * st.width + xx) * 3];
                o[0] += g.color.r * a;
                o[1] += g.color.g * a;
                o[2] += g.color.b * a;
            }
    }
    if (st.rain > 0.0f) {
        const int streaks = static_cast<int>(st.rain * st.width * st.height / 900.0f);
        for (int i = 0; i < streaks; ++i) {
            const int x = static_cast<int>(Rand01(i * 3 + 1) * st.width), y0 = static_cast<int>(Rand01(i * 3 + 2) * st.height);
            const int len = 8 + static_cast<int>(Rand01(i * 3 + 3) * 22.0f);
            const float a = 0.12f + 0.2f * Rand01(i + 99);
            for (int k = 0; k < len; ++k) {
                const int xx = x + k / 6, yy = y0 + k;
                if (xx < 0 || yy < 0 || xx >= st.width || yy >= st.height) continue;
                float* o = &out[(static_cast<size_t>(yy) * st.width + xx) * 3];
                const V3 rainCol = V3(0.7f, 0.75f, 0.85f) * (0.5f + sky.skyHorizon.r);
                o[0] = o[0] * (1.0f - a) + rainCol.r * a;
                o[1] = o[1] * (1.0f - a) + rainCol.g * a;
                o[2] = o[2] * (1.0f - a) + rainCol.b * a;
            }
        }
    }
    // tone map
    for (int y = 0; y < st.height; ++y)
        for (int x = 0; x < st.width; ++x) {
            const float* o = &out[(static_cast<size_t>(y) * st.width + x) * 3];
            V3 c(o[0], o[1], o[2]);
            c *= 0.9f;
            c = c / (V3(1.0f) + c * 0.28f);
            // vignette
            const float vx = (x / static_cast<float>(st.width) - 0.5f), vy = (y / static_cast<float>(st.height) - 0.5f);
            c *= 1.0f - 0.35f * (vx * vx + vy * vy);
            img.Set(x, y, c);
        }
    return img;
}

// ====================================================================================== top-down
namespace {
void Line(CityImage& img, float x0, float y0, float x1, float y1, V3 c, int thick = 1) {
    const float dx = x1 - x0, dy = y1 - y0;
    const int n = static_cast<int>(std::max(std::fabs(dx), std::fabs(dy))) + 1;
    for (int i = 0; i <= n; ++i) {
        const float t = static_cast<float>(i) / n;
        const int px = static_cast<int>(x0 + dx * t), py = static_cast<int>(y0 + dy * t);
        for (int oy = 0; oy < thick; ++oy)
            for (int ox = 0; ox < thick; ++ox) img.Set(px + ox, py + oy, c);
    }
}
void Disc(CityImage& img, float cx, float cy, float r, V3 c) {
    for (int y = static_cast<int>(cy - r) - 1; y <= static_cast<int>(cy + r) + 1; ++y)
        for (int x = static_cast<int>(cx - r) - 1; x <= static_cast<int>(cx + r) + 1; ++x)
            if ((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy) <= r * r) img.Set(x, y, c);
}
void FillQuad(CityImage& img, glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 d, V3 col) {
    const float minx = std::min({a.x, b.x, c.x, d.x}), maxx = std::max({a.x, b.x, c.x, d.x}), miny = std::min({a.y, b.y, c.y, d.y}), maxy = std::max({a.y, b.y, c.y, d.y});
    auto side = [](glm::vec2 p, glm::vec2 q, glm::vec2 r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
    for (int y = static_cast<int>(miny); y <= static_cast<int>(maxy) + 1; ++y)
        for (int x = static_cast<int>(minx); x <= static_cast<int>(maxx) + 1; ++x) {
            const glm::vec2 p(x + 0.5f, y + 0.5f);
            const float s0 = side(a, b, p), s1 = side(b, c, p), s2 = side(c, d, p), s3 = side(d, a, p);
            if ((s0 >= 0 && s1 >= 0 && s2 >= 0 && s3 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0 && s3 <= 0)) img.Set(x, y, col);
        }
}
} // namespace

CityImage RenderTopDown(const CityWorld& world, const CityGeometry* geo, Vec2 mn, Vec2 mx, int width, const CityDebugOptions& opt) {
    const float ppm = width / std::max(1.0f, mx.x - mn.x);
    const int height = static_cast<int>((mx.y - mn.y) * ppm);
    CityImage img;
    img.Resize(width, std::max(1, height));
    for (size_t i = 0; i < img.rgb.size(); i += 3) {
        img.rgb[i] = 70;
        img.rgb[i + 1] = 90;
        img.rgb[i + 2] = 70;
    }
    auto tp = [&](float x, float z) { return glm::vec2((x - mn.x) * ppm, (z - mn.y) * ppm); };
    auto tp2 = [&](Vec2 p) { return tp(p.x, p.y); };
    // static geometry (flat colours, height-sorted by painter ordering via a per-pixel height buffer)
    if (geo) {
        std::vector<float> hbuf(static_cast<size_t>(img.width) * img.height, -1e9f);
        for (const CityChunk& c : geo->chunks)
            for (const CityMeshData& m : c.meshes) {
                if (m.material == MaterialClass::Marking && ppm < 1.0f) continue;
                if (m.material == MaterialClass::Glass || m.material == MaterialClass::Emissive || m.material == MaterialClass::Foliage) continue;
                for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
                    const CityVertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &cc = m.vertices[m.indices[i + 2]];
                    const float hgt = std::max({a.pos.y, b.pos.y, cc.pos.y});
                    if (std::fabs(a.normal.y) < 0.5f) continue; // walls are invisible from above
                    const glm::vec2 pa = tp(a.pos.x, a.pos.z), pb = tp(b.pos.x, b.pos.z), pc = tp(cc.pos.x, cc.pos.z);
                    const int x0 = std::max(0, static_cast<int>(std::min({pa.x, pb.x, pc.x}))), x1 = std::min(img.width - 1, static_cast<int>(std::max({pa.x, pb.x, pc.x})) + 1);
                    const int y0 = std::max(0, static_cast<int>(std::min({pa.y, pb.y, pc.y}))), y1 = std::min(img.height - 1, static_cast<int>(std::max({pa.y, pb.y, pc.y})) + 1);
                    const float area = (pb.x - pa.x) * (pc.y - pa.y) - (pb.y - pa.y) * (pc.x - pa.x);
                    if (std::fabs(area) < 1e-6f) continue;
                    V3 col = (a.color + b.color + cc.color) / 3.0f;
                    if (m.material == MaterialClass::Paint && hgt > 3.0f) col = col * (0.85f + 0.15f * std::min(1.0f, hgt / 40.0f));
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x) {
                            const glm::vec2 p(x + 0.5f, y + 0.5f);
                            const float w0 = ((pb.x - p.x) * (pc.y - p.y) - (pb.y - p.y) * (pc.x - p.x)) / area;
                            const float w1 = ((pc.x - p.x) * (pa.y - p.y) - (pc.y - p.y) * (pa.x - p.x)) / area;
                            const float w2 = 1.0f - w0 - w1;
                            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                            float& hb = hbuf[static_cast<size_t>(y) * img.width + x];
                            if (hgt < hb) continue;
                            hb = hgt;
                            img.Set(x, y, col * 0.9f);
                        }
                }
            }
    }
    const CitySim& sim = world.Sim();
    const RoadNetwork& net = sim.Network();
    if (opt.lanes) {
        for (const Lane& l : net.Lanes()) {
            if (l.connector && !opt.connectors) continue;
            const V3 col = l.connector ? V3(0.85f, 0.35f, 0.7f) : V3(0.25f, 0.45f, 0.8f);
            for (size_t i = 1; i < l.pts.size(); ++i) {
                const glm::vec2 a = tp2(l.pts[i - 1]), b = tp2(l.pts[i]);
                Line(img, a.x, a.y, b.x, b.y, col);
            }
        }
    }
    if (opt.crossings) {
        for (const Crossing& c : net.Crossings()) {
            const Road& r = net.Roads()[c.road];
            const Vec2 right = RightOf(r.dir);
            const glm::vec2 a = tp2(c.center + right * r.halfWidth), b = tp2(c.center - right * r.halfWidth);
            Line(img, a.x, a.y, b.x, b.y, V3(1.0f, 1.0f, 1.0f), 2);
            const CrossingRuntime& rt = sim.CrossingState(c.id);
            if (rt.pedsWaiting > 0) Disc(img, (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, 3.0f, V3(1.0f, 0.9f, 0.1f));
        }
    }
    if (opt.signals) {
        for (NodeId ni = 0; ni < net.Nodes().size(); ++ni) {
            const Node& n = net.Nodes()[ni];
            if (!n.signalized) continue;
            for (size_t k = 0; k < n.roads.size(); ++k) {
                const Road& r = net.Roads()[n.roads[k]];
                const Vec2 out = n.roadEnd[k] == 0 ? r.dir : -r.dir;
                const SignalState s = sim.Signals().State(ni, n.roadPhase[k]);
                const V3 col = s == SignalState::Green ? V3(0.1f, 1.0f, 0.2f) : (s == SignalState::Yellow ? V3(1.0f, 0.85f, 0.1f) : V3(1.0f, 0.1f, 0.1f));
                const Vec2 p = n.d.pos + out * (r.setback[n.roadEnd[k]] + 0.4f) - RightOf(out) * (r.halfWidth * 0.5f);
                const glm::vec2 q = tp2(p);
                Disc(img, q.x, q.y, std::max(2.5f, ppm * 0.9f), col);
            }
        }
    }
    // routes + destinations
    const auto& vs = sim.Traffic().Vehicles();
    auto drawRoute = [&](const Vehicle& v, V3 col) {
        for (size_t i = v.ri; i < v.route.size(); ++i) {
            const RoadStep s = v.route[i];
            const Road& r = net.Roads()[s.road];
            const Vec2 a = s.dir == 0 ? r.a : r.b, b = s.dir == 0 ? r.b : r.a;
            const glm::vec2 pa = tp2(a), pb = tp2(b);
            Line(img, pa.x, pa.y, pb.x, pb.y, col, 2);
        }
    };
    if (opt.routes) {
        if (opt.highlightVehicle >= 0 && opt.highlightVehicle < static_cast<int>(vs.size())) drawRoute(vs[opt.highlightVehicle], V3(1.0f, 0.55f, 0.05f));
        else
            for (size_t i = 0; i < vs.size() && i < 4; ++i)
                if (vs[i].state == Vehicle::State::Driving) drawRoute(vs[i], V3(1.0f, 0.55f, 0.05f));
    }
    if (opt.destinations) {
        for (const Poi& p : net.Pois()) {
            const glm::vec2 q = tp2(p.pos);
            const V3 col = p.kind == PoiKind::Home ? V3(0.4f, 0.8f, 1.0f) : p.kind == PoiKind::Work ? V3(0.9f, 0.9f, 0.4f) : p.kind == PoiKind::Shop ? V3(1.0f, 0.5f, 0.8f) : p.kind == PoiKind::Park ? V3(0.4f, 1.0f, 0.4f) : V3(0.9f, 0.9f, 0.9f);
            Disc(img, q.x, q.y, 3.0f, col);
        }
    }
    // agents
    if (opt.vehicleStates) {
        for (const Vehicle& v : vs) {
            V3 col = V3(0.2f, 0.9f, 0.3f);
            if (v.state == Vehicle::State::Parked) col = V3(0.5f, 0.55f, 0.6f);
            else if (v.speed < 0.2f) col = v.waitTime > 0.5f ? V3(1.0f, 0.5f, 0.1f) : V3(1.0f, 0.15f, 0.15f);
            else if (v.speed < 4.0f) col = V3(0.95f, 0.9f, 0.2f);
            const Vec2 right = RightOf(v.heading);
            const float hl = v.length * 0.5f, hw = 0.9f;
            const Vec2 c = v.pos;
            FillQuad(img, tp2(c + v.heading * hl + right * hw), tp2(c + v.heading * hl - right * hw), tp2(c - v.heading * hl - right * hw), tp2(c - v.heading * hl + right * hw), col);
        }
    }
    if (opt.pedStates) {
        for (const Pedestrian& p : sim.Peds().Pedestrians()) {
            if (p.state == Pedestrian::State::Inside) continue;
            V3 col = V3(1.0f, 1.0f, 1.0f);
            if (p.state == Pedestrian::State::WaitCross) col = V3(1.0f, 0.9f, 0.1f);
            else if (p.state == Pedestrian::State::Crossing) col = V3(1.0f, 0.5f, 0.0f);
            else if (p.sheltering) col = V3(0.2f, 1.0f, 1.0f);
            else if (p.umbrella) col = V3(0.6f, 0.6f, 1.0f);
            const glm::vec2 q = tp2(p.pos);
            Disc(img, q.x, q.y, std::max(1.5f, ppm * 0.45f), col);
        }
    }
    if (world.Player().present) {
        const glm::vec2 q = tp2(world.Player().pos);
        Disc(img, q.x, q.y, std::max(3.0f, ppm * 0.9f), V3(1.0f, 0.0f, 1.0f));
    }
    return img;
}

} // namespace mage::city
