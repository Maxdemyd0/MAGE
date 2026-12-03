// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// MAGE - GLSL for the environment render path (raster). Included once by RendererEnvironment.cpp.
// HDR everywhere until the composite pass, which adds fog / light shafts / underwater and tonemaps.

namespace mage::envglsl {

// Surface field + weather on materials, shared by the PBR and vegetation fragment shaders.
#define MAGE_GLSL_WEATHER                                                                                     \
    "uniform sampler2D uField;\n"      /* wet, puddle mm, snow mm, top height */                              \
    "uniform vec4 uFieldParams;\n"     /* origin xy, cell size, cells across */                               \
    "uniform vec4 uEnvGlobal;\n"       /* global wet, global snow mm, rain 0..1, time s */                    \
    "uniform int uDebugField;\n"                                                                             \
    "vec4 FieldAt(vec3 p) {\n"                                                                               \
    "    vec2 uv = (p.xz - uFieldParams.xy) / (uFieldParams.z * uFieldParams.w);\n"                           \
    "    if (uFieldParams.w < 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))\n"     \
    "        return vec4(uEnvGlobal.x, 0.0, uEnvGlobal.y, -1e9);\n"                                          \
    "    vec4 v = texture(uField, uv);\n"                                                                    \
    "    v.w = texelFetch(uField, clamp(ivec2(uv * uFieldParams.w), ivec2(0), ivec2(uFieldParams.w) - 1), 0).w;\n" \
    "    return v;\n"                                                                                         \
    "}\n"                                                                                                     \
    "float Hash12(vec2 p) { vec3 p3 = fract(vec3(p.xyx) * 0.1031); p3 += dot(p3, p3.yzx + 33.33); return fract((p3.x + p3.y) * p3.z); }\n" \
    "float RippleHeight(vec2 p, float t) {\n"                                                                 \
    "    float h = 0.0;\n"                                                                                    \
    "    for (int layer = 0; layer < 2; ++layer) {\n"                                                         \
    "        vec2 q = p * (layer == 0 ? 2.3 : 3.1) + float(layer) * 17.0;\n"                                   \
    "        vec2 cell = floor(q);\n"                                                                         \
    "        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {\n"                                  \
    "            vec2 c = cell + vec2(x, y);\n"                                                               \
    "            vec2 center = c + vec2(Hash12(c), Hash12(c + 7.1));\n"                                       \
    "            float phase = fract(t * 1.3 + Hash12(c + 3.7));\n"                                           \
    "            float d = length(q - center) - phase * 0.9;\n"                                               \
    "            h += sin(clamp(d * 25.0, -6.2832, 6.2832)) * (1.0 - phase) * exp(-d * d * 40.0);\n"          \
    "        }\n"                                                                                             \
    "    }\n"                                                                                                 \
    "    return h;\n"                                                                                         \
    "}\n"                                                                                                     \
    "vec3 RippleNormal(vec2 p, float t, float strength) {\n"                                                  \
    "    float e = 0.01, h = RippleHeight(p, t);\n"                                                           \
    "    vec2 g = vec2(RippleHeight(p + vec2(e, 0.0), t) - h, RippleHeight(p + vec2(0.0, e), t) - h) / e;\n"   \
    "    return normalize(vec3(-g.x * 0.01 * strength, 1.0, -g.y * 0.01 * strength));\n"                       \
    "}\n"                                                                                                     \
    "void ApplyWeather(vec3 pos, vec3 geoN, inout vec3 albedo, inout float roughness, inout float metallic, inout vec3 N) {\n" \
    "    vec4 f = FieldAt(pos);\n"                                                                            \
    "    float exposed = step(f.w - 0.35, pos.y);\n"                                                          \
    "    if (geoN.y < 0.6) {\n" /* walls take the weather of the cell in front of them */                    \
    "        vec4 g = FieldAt(pos + vec3(geoN.x, 0.0, geoN.z) * uFieldParams.z * 0.8);\n"                       \
    "        exposed = step(g.w - 0.35, pos.y + 0.6);\n"                                                      \
    "        f = vec4(g.x * 0.7 * (0.4 + 0.6 * uEnvGlobal.z + 0.6 * step(0.5, g.x)), 0.0, 0.0, g.w);\n"         \
    "    }\n"                                                                                                 \
    "    float up = clamp(geoN.y, 0.0, 1.0);\n"                                                               \
    "    float wet = clamp(f.x, 0.0, 1.0) * exposed;\n"                                                       \
    "    float puddle = smoothstep(0.4, 2.5, f.y) * exposed * smoothstep(0.85, 0.98, up);\n"                   \
    "    float snow = smoothstep(0.4, 10.0, f.z) * exposed * smoothstep(0.3, 0.75, up);\n"                     \
    "    float porosity = (1.0 - metallic) * clamp(roughness * 1.3, 0.25, 1.0);\n"                             \
    "    albedo *= mix(1.0, 0.42, wet * porosity);\n"                                                         \
    "    roughness = mix(roughness, 0.12, wet * 0.8);\n"                                                      \
    "    albedo *= mix(1.0, 0.7, puddle);\n"                                                                  \
    "    roughness = mix(roughness, 0.02, puddle);\n"                                                         \
    "    if (puddle > 0.01) {\n"                                                                              \
    "        float rippleFade = 1.0 - smoothstep(0.015, 0.06, length(fwidth(pos.xz)));\n" /* before they alias */ \
    "        vec3 rn = uEnvGlobal.z > 0.01 && rippleFade > 0.0 ? RippleNormal(pos.xz, uEnvGlobal.w, uEnvGlobal.z * 3.0 * rippleFade) : vec3(0.0, 1.0, 0.0);\n" \
    "        N = normalize(mix(N, rn, puddle));\n"                                                            \
    "    }\n"                                                                                                 \
    "    albedo = mix(albedo, vec3(0.88, 0.9, 0.94), snow);\n"                                                \
    "    roughness = mix(roughness, 0.75, snow);\n"                                                           \
    "    metallic = mix(metallic, 0.0, max(snow, puddle * 0.6));\n"                                           \
    "    if (uDebugField != 0) albedo = mix(vec3(0.6, 0.45, 0.25), vec3(0.05, 0.25, 1.0), wet) + vec3(snow);\n" \
    "}\n"

// ============================================================================ Sky
inline const char* kSkyFS = R"(#version 410 core
in vec2 vNdc;
out vec4 FragColor;
uniform mat4 uInvViewProj;
uniform vec3 uCameraPos;
uniform vec3 uSunDir, uMoonDir, uSunColor;
uniform float uSunStrength, uMoonStrength, uMoonPhase, uStars, uCloud, uCloudDark, uHaze, uTime, uLightning, uNight;
uniform vec2 uCloudOffset;
uniform vec3 uSkyZenith, uSkyHorizon;
const float PI = 3.14159265;
float Hash(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float Noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = Hash(vec3(i, 1.0)), b = Hash(vec3(i + vec2(1, 0), 1.0)), c = Hash(vec3(i + vec2(0, 1), 1.0)), d = Hash(vec3(i + vec2(1, 1), 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
float Fbm(vec2 p) { float s = 0.0, a = 0.5; for (int i = 0; i < 5; ++i) { s += a * Noise(p); p = p * 2.03 + 11.7; a *= 0.5; } return s; }
// Single scattering (Rayleigh + Mie) through a spherical atmosphere, 10 + 4 samples.
vec3 Scatter(vec3 dir, vec3 L, float intensity) {
    const float Re = 6360e3, Ra = 6420e3, Hr = 8000.0, Hm = 1200.0;
    const vec3 bR = vec3(5.8e-6, 13.5e-6, 33.1e-6);
    float bM = 21e-6 * uHaze;
    vec3 o = vec3(0.0, Re + max(uCameraPos.y, 1.0), 0.0);
    float b = dot(o, dir), c = dot(o, o) - Ra * Ra, t = -b + sqrt(max(b * b - c, 0.0));
    float ds = t / 10.0, mu = dot(dir, L);
    float pR = 3.0 / (16.0 * PI) * (1.0 + mu * mu);
    float g = 0.76, pM = 3.0 / (8.0 * PI) * ((1.0 - g * g) * (1.0 + mu * mu)) / ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
    vec3 sumR = vec3(0.0), sumM = vec3(0.0);
    float odR = 0.0, odM = 0.0;
    for (int i = 0; i < 10; ++i) {
        vec3 p = o + dir * (ds * (float(i) + 0.5));
        float h = length(p) - Re;
        float hr = exp(-h / Hr) * ds, hm = exp(-h / Hm) * ds;
        odR += hr; odM += hm;
        float bl = dot(p, L), cl = dot(p, p) - Ra * Ra, tl = -bl + sqrt(max(bl * bl - cl, 0.0));
        float dl = tl / 4.0, lR = 0.0, lM = 0.0;
        bool blocked = false;
        for (int j = 0; j < 4; ++j) {
            vec3 q = p + L * (dl * (float(j) + 0.5));
            float hl = length(q) - Re;
            if (hl < 0.0) { blocked = true; break; }
            lR += exp(-hl / Hr) * dl; lM += exp(-hl / Hm) * dl;
        }
        if (blocked) continue;
        vec3 att = exp(-(bR * (odR + lR) + bM * 1.1 * (odM + lM)));
        sumR += att * hr; sumM += att * hm;
    }
    return intensity * (sumR * bR * pR + sumM * bM * pM);
}
vec3 Stars(vec3 dir) {
    float a = uTime * 7.2921e-5; // sidereal rotation
    mat2 r = mat2(cos(a), -sin(a), sin(a), cos(a));
    dir.xy = r * dir.xy;
    vec3 p = dir * 300.0, cell = floor(p);
    float h = Hash(cell);
    if (h < 0.985) return vec3(0.0);
    float d = length(fract(p) - 0.5 - (vec3(Hash(cell + 1.3), Hash(cell + 2.7), Hash(cell + 5.1)) - 0.5) * 0.6);
    float twinkle = 0.7 + 0.3 * sin(uTime * 0.0 + h * 900.0 + uTime * 3.0 * h);
    vec3 tint = mix(vec3(1.0, 0.85, 0.7), vec3(0.75, 0.85, 1.0), Hash(cell + 9.1));
    return tint * smoothstep(0.12, 0.0, d) * (h - 0.985) * 70.0 * twinkle;
}
void main() {
    vec4 world = uInvViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(world.xyz / world.w - uCameraPos);
    vec3 d = vec3(dir.x, max(dir.y, 0.002), dir.z);
    d = normalize(d);
    // Atmosphere lit by the sun, and (much weaker) by the moon.
    vec3 sky = Scatter(d, uSunDir, 22.0) * smoothstep(-0.12, 0.02, uSunDir.y);
    sky += Scatter(d, uMoonDir, 22.0 * 2.5e-6 * 400.0) * uMoonStrength;
    sky += vec3(0.0012, 0.0016, 0.003) * uNight;      // airglow / light pollution floor
    sky += Stars(dir) * uStars;
    // Moon disc with its phase (terminator from the phase angle).
    float cm = dot(dir, uMoonDir);
    if (cm > 0.99997) {
        vec3 right = normalize(cross(uMoonDir, vec3(0, 1, 0)) + 1e-5), up = cross(right, uMoonDir);
        vec2 q = vec2(dot(dir, right), dot(dir, up)) / 0.0045;
        float z = sqrt(max(1.0 - dot(q, q), 0.0));
        float lit = smoothstep(-0.05, 0.05, dot(vec3(q, z), vec3(sin(uMoonPhase * 2.0 * PI), 0.0, -cos(uMoonPhase * 2.0 * PI))));
        sky += vec3(0.9, 0.92, 1.0) * lit * 2.5 * (1.0 - 0.9 * uCloud) * smoothstep(-0.02, 0.03, uMoonDir.y);
    }
    // Overcast: the sky becomes the cloud deck's diffuse light.
    vec3 overcast = mix(uSkyHorizon, uSkyZenith, pow(clamp(d.y, 0.0, 1.0), 0.6));
    sky = mix(sky, overcast, pow(uCloud, 1.6));
    // Sun disc (hidden by clouds).
    float cs = dot(dir, uSunDir);
    sky += uSunColor * smoothstep(0.99995, 0.999985, cs) * 120.0 * uSunStrength * (1.0 - pow(uCloud, 0.6));
    // Cloud layer at 1.8 km, drifting with the wind.
    if (dir.y > 0.0) {
        vec3 hit = uCameraPos + dir * ((1800.0 - uCameraPos.y) / dir.y);
        vec2 uv = (hit.xz + uCloudOffset) / 2600.0;
        float n = Fbm(uv * 3.0);
        float cover = smoothstep(1.0 - uCloud * 0.85 - 0.12, 1.0 - uCloud * 0.85 + 0.25, n);
        float fade = smoothstep(0.0, 0.12, dir.y);
        float light = clamp(dot(uSunDir, vec3(0, 1, 0)) * 0.5 + 0.5, 0.0, 1.0);
        float edge = Fbm(uv * 3.0 + uSunDir.xz * 0.03);
        vec3 sunLit = uSunColor * uSunStrength * (0.6 + 0.8 * clamp(n - edge + 0.5, 0.0, 1.0)) * 0.55;
        vec3 base = mix(vec3(0.75, 0.78, 0.82), vec3(0.22, 0.23, 0.26), uCloudDark) * (uSkyZenith + uSkyHorizon) * 0.9;
        vec3 cloud = base + sunLit * (1.0 - uCloudDark * 0.8) * light + vec3(0.003, 0.004, 0.006) * uMoonStrength * 30.0;
        cloud += vec3(2.0, 2.1, 2.5) * uLightning * (0.5 + n);
        sky = mix(sky, cloud, cover * fade * 0.97);
    }
    sky += vec3(0.6, 0.65, 0.8) * uLightning * 0.4;
    if (dir.y < 0.0) sky = mix(sky, uSkyHorizon * 0.6, smoothstep(0.0, -0.2, dir.y)); // below the horizon
    FragColor = vec4(sky, 1.0);
}
)";

// ============================================================================ Vegetation (instanced)
inline const char* kVegetationVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 4) in vec4 iPosScale;   // base position, scale
layout(location = 5) in vec4 iParams;     // rotation, tint, layer, seed
uniform mat4 uViewProj;
uniform mat4 uLightViewProj;
uniform vec3 uCameraPos;
uniform vec3 uWind;
uniform float uTime;
uniform float uMaxDistance;
uniform int uKind;                         // 0 grass, 1 bush, 2 trunk, 3 canopy
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vLightPos;
flat out float vTint;
flat out int vLayer;
void main() {
    float d = distance(uCameraPos.xz, iPosScale.xz);
    float scale = iPosScale.w;
    if (uKind == 0) {
        // Thin out with distance (stable per clump), then shrink at the edge.
        float keep = 1.0 - smoothstep(0.25, 1.0, d / uMaxDistance);
        if (fract(iParams.w * 7.31) > keep * keep + 0.05) scale = 0.0;
        scale *= smoothstep(uMaxDistance, uMaxDistance * 0.8, d);
    }
    float c = cos(iParams.x), s = sin(iParams.x);
    vec3 p = aPosition * scale;
    p = vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
    vec3 n = vec3(c * aNormal.x + s * aNormal.z, aNormal.y, -s * aNormal.x + c * aNormal.z);
    // Wind: bend grows with height; gusts travel across the field.
    float wind = length(uWind);
    vec2 wdir = wind > 0.01 ? uWind.xz / wind : vec2(1.0, 0.0);
    float wave = sin(uTime * 1.7 + dot(iPosScale.xz, wdir) * 0.35 + iParams.w * 6.0) * 0.5 + 0.5;
    float gust = sin(uTime * 0.6 + dot(iPosScale.xz, wdir) * 0.05) * 0.5 + 0.5;
    float h = max(aPosition.y, 0.0);
    float bend = 0.0;
    // Tip displacement in metres (a 0.5 m blade ~0.3 m, a bush ~0.3 m, a 6 m tree ~0.6 m in a 16 m/s wind).
    wind = min(wind, 30.0);
    if (uKind == 0) bend = h * h * (0.15 + 0.06 * wind) * (0.4 + 0.6 * wave) * (0.6 + 0.4 * gust);
    else if (uKind == 1) bend = h * 0.018 * wind * (0.5 + 0.5 * wave);
    else bend = h * h * 0.0012 * wind * (0.6 + 0.4 * wave);
    p.xz += wdir * bend;
    if (uKind == 3) p += n * sin(uTime * 4.0 + aPosition.x * 9.0 + iParams.w * 30.0) * 0.015 * min(wind, 15.0) * 0.1; // leaf flutter
    vec4 world = vec4(iPosScale.xyz + p, 1.0);
    vWorldPos = world.xyz;
    vNormal = n;
    vUV = aUV;
    vLightPos = uLightViewProj * world;
    vTint = iParams.y;
    vLayer = int(iParams.z + 0.5);
    gl_Position = uViewProj * world;
}
)";

inline const char* kVegetationFS = "#version 410 core\n" MAGE_GLSL_WEATHER R"(
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vLightPos;
flat in float vTint;
flat in int vLayer;
out vec4 FragColor;
uniform vec4 uLayerColor[16];
uniform int uKind;
uniform vec3 uSunDir, uSunColor, uSkyZenith, uSkyHorizon, uGroundColor, uCameraPos;
uniform float uSunIntensity, uAmbient;
uniform sampler2DShadow uShadowMap;
uniform float uShadowTexel;
uniform int uShadowsEnabled;
float Shadow() {
    if (uShadowsEnabled == 0) return 1.0;
    vec3 p = vLightPos.xyz / vLightPos.w * 0.5 + 0.5;
    if (p.z > 1.0 || any(lessThan(p.xy, vec2(0.0))) || any(greaterThan(p.xy, vec2(1.0)))) return 1.0;
    float s = 0.0;
    for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) s += texture(uShadowMap, vec3(p.xy + vec2(x, y) * uShadowTexel, p.z - 0.002));
    return s / 9.0;
}
void main() {
    vec3 base = uLayerColor[clamp(vLayer, 0, 15)].rgb * (1.0 + vTint * 0.18);
    vec3 albedo = base;
    if (uKind == 0) albedo *= mix(0.45, 1.15, clamp(vUV.y, 0.0, 1.0));            // darker at the root
    if (uKind == 2) albedo = vec3(0.23, 0.17, 0.12) * (1.0 + vTint * 0.1);       // bark
    vec3 N = normalize(gl_FrontFacing ? vNormal : -vNormal);
    float roughness = 0.75, metallic = 0.0;
    ApplyWeather(vWorldPos, vec3(0.0, 1.0, 0.0), albedo, roughness, metallic, N);
    vec3 L = normalize(uSunDir);
    float wrap = uKind == 2 ? max(dot(N, L), 0.0) : clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);
    vec3 V = normalize(uCameraPos - vWorldPos);
    float translucency = uKind == 2 ? 0.0 : pow(clamp(dot(-V, L), 0.0, 1.0), 4.0) * 0.6;
    float sh = Shadow();
    vec3 direct = albedo * uSunColor * uSunIntensity * (wrap + translucency) * sh / 3.14159;
    vec3 hemi = mix(uGroundColor, mix(uSkyHorizon, uSkyZenith, 0.5), N.y * 0.5 + 0.5) * uAmbient;
    float ao = uKind == 0 ? mix(0.35, 1.0, clamp(vUV.y, 0.0, 1.0)) : uKind == 3 ? 0.75 : 1.0;
    vec3 spec = vec3(0.04) * pow(max(dot(reflect(-L, N), V), 0.0), mix(8.0, 64.0, 1.0 - roughness)) * uSunColor * uSunIntensity * sh * (1.0 - roughness);
    FragColor = vec4(direct + albedo * hemi * ao + spec, 1.0);
}
)";

inline const char* kVegetationShadowVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;
layout(location = 4) in vec4 iPosScale;
layout(location = 5) in vec4 iParams;
uniform mat4 uLightViewProj;
void main() {
    float c = cos(iParams.x), s = sin(iParams.x);
    vec3 p = aPosition * iPosScale.w;
    p = vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
    gl_Position = uLightViewProj * vec4(iPosScale.xyz + p, 1.0);
}
)";
inline const char* kEmptyFS = R"(#version 410 core
void main() {}
)";

// ============================================================================ Water
inline const char* kWaterVS = R"(#version 410 core
layout(location = 0) in vec3 aPosition;   // unit grid: x, z in 0..1
uniform mat4 uViewProj;
uniform vec4 uBounds;                       // min xz, max xz
uniform float uLevel, uTime;
uniform vec4 uWaveA[4];                     // direction xy, amplitude, wavelength
uniform vec4 uWaveB[4];                     // steepness, speed
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vXZ;
void main() {
    vec2 xz = mix(uBounds.xy, uBounds.zw, aPosition.xz);
    vec3 p = vec3(xz.x, uLevel, xz.y);
    vec3 tangentX = vec3(1, 0, 0), tangentZ = vec3(0, 0, 1);
    // Edges stay put so the surface meets the shore.
    float edge = smoothstep(0.0, 0.04, min(min(aPosition.x, 1.0 - aPosition.x), min(aPosition.z, 1.0 - aPosition.z)));
    for (int i = 0; i < 4; ++i) {
        vec2 D = uWaveA[i].xy;
        float A = uWaveA[i].z * edge, k = 6.2831853 / max(uWaveA[i].w, 0.01), Q = uWaveB[i].x / max(k * A * 4.0, 1e-3);
        float f = k * (dot(D, xz) - uWaveB[i].y * uTime);
        p.xz += Q * A * D * cos(f) * min(1.0, 1.0);
        p.y += A * sin(f);
        tangentX += vec3(-Q * A * D.x * D.x * k * sin(f), A * k * D.x * cos(f), -Q * A * D.x * D.y * k * sin(f));
        tangentZ += vec3(-Q * A * D.x * D.y * k * sin(f), A * k * D.y * cos(f), -Q * A * D.y * D.y * k * sin(f));
    }
    vWorldPos = p;
    vNormal = normalize(cross(tangentZ, tangentX));
    vXZ = xz;
    gl_Position = uViewProj * vec4(p, 1.0);
}
)";

inline const char* kWaterFS = "#version 410 core\n" MAGE_GLSL_WEATHER R"(
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vXZ;
out vec4 FragColor;
uniform sampler2D uSceneColor;
uniform sampler2D uSceneDepth;
uniform mat4 uView, uProj, uInvProj, uViewProj, uInvViewProj;
uniform vec2 uScreen;
uniform vec3 uCameraPos, uSunDir, uSunColor, uSkyZenith, uSkyHorizon;
uniform float uSunIntensity, uAmbient, uTime;
uniform vec3 uAbsorption, uScatter;
uniform float uTurbidity, uRain;
uniform vec2 uFlow;
uniform int uSSR;
uniform int uUnderwater;
float Noise2(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash12(i), Hash12(i + vec2(1, 0)), u.x), mix(Hash12(i + vec2(0, 1)), Hash12(i + vec2(1, 1)), u.x), u.y);
}
vec2 DetailSlope(vec2 p) {
    float e = 0.05;
    float h = Noise2(p) + 0.5 * Noise2(p * 2.1 + 3.0);
    float hx = Noise2(p + vec2(e, 0)) + 0.5 * Noise2((p + vec2(e, 0)) * 2.1 + 3.0);
    float hz = Noise2(p + vec2(0, e)) + 0.5 * Noise2((p + vec2(0, e)) * 2.1 + 3.0);
    return vec2(hx - h, hz - h) / e;
}
vec3 SkyColor(vec3 d) {
    vec3 s = mix(uSkyHorizon, uSkyZenith, pow(clamp(d.y, 0.0, 1.0), 0.5));
    return s * 1.6 + uSunColor * pow(max(dot(d, uSunDir), 0.0), 600.0) * uSunIntensity * 6.0;
}
float LinearDepth(float d) {
    vec4 v = uInvProj * vec4(0.0, 0.0, d * 2.0 - 1.0, 1.0);
    return -v.z / v.w;
}
vec3 SSR(vec3 P, vec3 R, out float hit) {
    hit = 0.0;
    vec3 vp = (uView * vec4(P, 1.0)).xyz, vr = normalize((uView * vec4(R, 0.0)).xyz);
    float stepLen = 0.6;
    vec3 q = vp;
    for (int i = 0; i < 40; ++i) {
        q += vr * stepLen;
        stepLen *= 1.08;
        vec4 c = uProj * vec4(q, 1.0);
        if (c.w <= 0.0) break;
        vec2 uv = c.xy / c.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        float sceneZ = LinearDepth(texture(uSceneDepth, uv).r);
        float dz = -q.z - sceneZ;
        if (dz > 0.0 && dz < stepLen * 2.5 + 0.3) {
            vec2 fade = smoothstep(vec2(0.0), vec2(0.08), uv) * smoothstep(vec2(1.0), vec2(0.92), uv);
            hit = fade.x * fade.y * (1.0 - float(i) / 40.0);
            return texture(uSceneColor, uv).rgb;
        }
    }
    return vec3(0.0);
}
void main() {
    vec2 flowUV = vXZ - uFlow * uTime;
    vec2 slope = DetailSlope(flowUV * 1.7 + uTime * 0.08) * 0.35 + DetailSlope(flowUV * 0.6 - uTime * 0.05) * 0.25;
    vec3 N = normalize(vNormal + vec3(-slope.x, 0.0, -slope.y) * 0.25);
    float rippleFade = 1.0 - smoothstep(0.02, 0.08, length(fwidth(vWorldPos.xz)));
    if (uRain > 0.01 && rippleFade > 0.0) N = normalize(N + (RippleNormal(vWorldPos.xz, uTime, 6.0) - vec3(0, 1, 0)) * uRain * rippleFade);
    vec3 V = normalize(uCameraPos - vWorldPos);
    if (uUnderwater != 0) N = -N;
    float NdotV = max(dot(N, V), 0.0);
    float F = 0.02 + 0.98 * pow(1.0 - NdotV, 5.0);
    vec2 screen = gl_FragCoord.xy / uScreen;
    float surfaceZ = LinearDepth(gl_FragCoord.z);
    // Refraction: offset by the normal, but never sample something in front of the water.
    float sceneZ = LinearDepth(texture(uSceneDepth, screen).r);
    float thickness = max(sceneZ - surfaceZ, 0.0);
    vec2 offset = N.xz * 0.04 * clamp(thickness, 0.0, 1.0);
    vec2 ruv = screen + offset;
    float refrZ = LinearDepth(texture(uSceneDepth, ruv).r);
    if (refrZ < surfaceZ) { ruv = screen; refrZ = sceneZ; }
    vec3 refracted = texture(uSceneColor, ruv).rgb;
    float path = uUnderwater != 0 ? 0.0 : max(refrZ - surfaceZ, 0.0) * (0.5 + 0.5 * NdotV) * 0.9;
    vec3 T = exp(-uAbsorption * path * (1.0 + 4.0 * uTurbidity));
    vec3 deep = uScatter * (uSkyZenith + uSkyHorizon) * uAmbient * 2.2;
    vec3 below = refracted * T + deep * (1.0 - T);
    // Reflection: screen space where possible, sky otherwise.
    vec3 R = reflect(-V, N);
    R.y = abs(R.y);
    float ssrHit = 0.0;
    vec3 reflected = uSSR != 0 ? SSR(vWorldPos, R, ssrHit) : vec3(0.0);
    reflected = mix(SkyColor(R), reflected, ssrHit);
    // Sun glint.
    vec3 H = normalize(V + uSunDir);
    float spec = pow(max(dot(N, H), 0.0), 900.0) * 30.0 + pow(max(dot(N, H), 0.0), 120.0) * 0.6;
    vec3 color = mix(below, reflected, uUnderwater != 0 ? 0.0 : F) + uSunColor * uSunIntensity * spec * 0.12 * (uUnderwater != 0 ? 0.0 : 1.0);
    // Foam where it is shallow.
    float foam = (1.0 - smoothstep(0.0, 0.35, thickness)) * smoothstep(0.35, 0.7, Noise2(vXZ * 3.0 + uTime * 0.4));
    color = mix(color, vec3(0.85, 0.9, 0.92) * (uAmbient * 1.4 + uSunIntensity * 0.25), foam * 0.7 * (uUnderwater != 0 ? 0.0 : 1.0));
    if (uUnderwater != 0) color = mix(refracted, deep, 0.3) * (0.4 + 0.6 * (1.0 - F));
    FragColor = vec4(color, 1.0);
}
)";

// ============================================================================ Particles
inline const char* kParticleCS = R"(#version 430 core
layout(local_size_x = 256) in;
struct Particle { vec4 pos; vec4 vel; vec4 color; vec4 prm; vec4 ext; };
// pos.w life left (s, < 0 dead) | vel.w size | prm: kind, max life, gravity, flags (1 collide, 2 emissive) | ext: growth, drag, wind, seed
layout(std430, binding = 0) buffer Particles { Particle p[]; };
layout(std430, binding = 1) readonly buffer Spawns { Particle s[]; };
layout(std430, binding = 2) readonly buffer SpawnIndices { uint idx[]; };
uniform int uMode;            // 0 spawn, 1 simulate
uniform int uCount, uSpawnCount, uPrecipCount, uPrecipActive;
uniform float uDt, uTime, uRain, uSnow;
uniform vec3 uWind, uCamera;
uniform sampler2D uField;
uniform vec4 uFieldParams;
float Hash(uint n) { n = (n << 13u) ^ n; n = n * (n * n * 15731u + 789221u) + 1376312589u; return float(n & 0x7fffffffu) / float(0x7fffffff); }
float Ground(vec3 q) {
    vec2 uv = (q.xz - uFieldParams.xy) / (uFieldParams.z * uFieldParams.w);
    if (uFieldParams.w < 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return uCamera.y - 40.0;
    float h = texelFetch(uField, clamp(ivec2(uv * uFieldParams.w), ivec2(0), ivec2(uFieldParams.w) - 1), 0).w;
    return h < -1000.0 ? uCamera.y - 40.0 : h;
}
const vec3 kBox = vec3(26.0, 18.0, 26.0);
void SpawnPrecip(uint i) {
    uint seed = i * 9781u + uint(uTime * 1000.0) * 6271u;
    bool snow = Hash(seed + 7u) < uSnow / max(uRain + uSnow, 1e-3);
    vec3 off = vec3(Hash(seed) * 2.0 - 1.0, Hash(seed + 1u), Hash(seed + 2u) * 2.0 - 1.0) * kBox;
    off.y = mix(-4.0, kBox.y, Hash(seed + 1u));
    p[i].pos = vec4(uCamera + off, 10.0);
    float fall = snow ? 1.1 + Hash(seed + 3u) * 0.6 : 7.5 + Hash(seed + 3u) * 2.0;
    p[i].vel = vec4(uWind * (snow ? 0.9 : 0.6) + vec3(0.0, -fall, 0.0), snow ? 0.018 + 0.012 * Hash(seed + 4u) : 0.0045);
    p[i].color = snow ? vec4(0.95, 0.96, 1.0, 0.85) : vec4(0.75, 0.8, 0.9, 0.32);
    p[i].prm = vec4(snow ? 1.0 : 0.0, 10.0, 0.0, 1.0);
    p[i].ext = vec4(0.0, 0.0, snow ? 0.9 : 0.6, Hash(seed + 5u));
}
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (uMode == 0) {
        if (i >= uint(uSpawnCount)) return;
        p[idx[i]] = s[i];
        return;
    }
    if (i >= uint(uCount)) return;
    Particle q = p[i];
    int kind = int(q.prm.x + 0.5);
    if (i < uint(uPrecipCount)) {
        if (i >= uint(uPrecipActive)) { p[i].pos.w = -1.0; return; }
        if (q.pos.w < 0.0 || kind > 2) { SpawnPrecip(i); return; }
        if (kind == 2) { // rain splash on the ground
            q.pos.w -= uDt;
            q.vel.w += uDt * 0.25;
            if (q.pos.w <= 0.0) SpawnPrecip(i); else p[i] = q;
            return;
        }
        vec3 wind = uWind * q.ext.z;
        q.vel.xz += (wind.xz - q.vel.xz) * min(uDt * (kind == 1 ? 2.0 : 0.8), 1.0);
        if (kind == 1) q.vel.xz += vec2(sin(uTime * 1.3 + q.ext.w * 30.0), cos(uTime * 1.1 + q.ext.w * 20.0)) * 0.6 * uDt; // flutter
        q.pos.xyz += q.vel.xyz * uDt;
        // Wrap around the camera box so the volume follows the camera.
        vec3 rel = q.pos.xyz - uCamera;
        rel.xz = mod(rel.xz + kBox.xz, 2.0 * kBox.xz) - kBox.xz;
        q.pos.xyz = uCamera + rel;
        float g = Ground(q.pos.xyz);
        if (q.pos.y < g || rel.y < -kBox.y) {
            if (kind == 0 && q.pos.y < g && rel.y > -kBox.y) { // becomes a tiny splash
                q.pos.y = g + 0.02;
                q.pos.w = 0.12;
                q.prm.x = 2.0;
                q.vel = vec4(0.0, 0.0, 0.0, 0.02);
                q.color = vec4(0.8, 0.85, 0.9, 0.5);
                p[i] = q;
            } else SpawnPrecip(i);
            return;
        }
        p[i] = q;
        return;
    }
    if (q.pos.w <= 0.0) return;
    q.pos.w -= uDt;
    float drag = q.ext.y;
    q.vel.xyz += (vec3(0.0, -9.81 * q.prm.z, 0.0) + uWind * q.ext.z * drag) * uDt;
    q.vel.xyz *= exp(-drag * uDt);
    q.pos.xyz += q.vel.xyz * uDt;
    q.vel.w += q.ext.x * uDt;
    if ((int(q.prm.w) & 1) != 0) {
        float g = Ground(q.pos.xyz);
        if (q.pos.y < g) {
            q.pos.y = g;
            if (kind == 6) { q.vel.y = -q.vel.y * 0.35; q.vel.xz *= 0.6; } // sparks bounce
            else q.pos.w = min(q.pos.w, 0.05);
        }
    }
    p[i] = q;
}
)";

inline const char* kParticleVS = R"(#version 430 core
struct Particle { vec4 pos; vec4 vel; vec4 color; vec4 prm; vec4 ext; };
layout(std430, binding = 0) readonly buffer Particles { Particle p[]; };
uniform mat4 uViewProj;
uniform vec3 uCameraPos, uCameraRight, uCameraUp;
out vec2 vUV;
out vec4 vColor;
flat out int vKind;
flat out float vLife;
void main() {
    int id = gl_VertexID / 6, corner = gl_VertexID % 6;
    vec2 c = vec2[6](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1))[corner];
    Particle q = p[id];
    vKind = int(q.prm.x + 0.5);
    vLife = clamp(q.pos.w / max(q.prm.y, 1e-3), 0.0, 1.0);
    if (q.pos.w <= 0.0 || q.vel.w <= 0.0) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }
    vec3 center = q.pos.xyz;
    vec3 right = uCameraRight, up = uCameraUp;
    float size = q.vel.w;
    if (vKind == 0) { // rain: a streak along its velocity (motion blur of 1/40 s)
        vec3 axis = q.vel.xyz;
        float len = length(axis);
        axis /= max(len, 1e-4);
        right = normalize(cross(axis, normalize(uCameraPos - center)));
        up = axis * max(len * 0.025, 0.05) / size;
    }
    vec3 world = center + (right * c.x + up * c.y) * size;
    vUV = c * 0.5 + 0.5;
    vColor = q.color;
    if (vKind > 2) vColor.a *= smoothstep(0.0, 0.15, vLife) * (vKind == 4 || vKind == 8 ? smoothstep(1.0, 0.85, vLife) : 1.0);
    gl_Position = uViewProj * vec4(world, 1.0);
}
)";

inline const char* kParticleFS = R"(#version 430 core
in vec2 vUV;
in vec4 vColor;
flat in int vKind;
flat in float vLife;
out vec4 FragColor;
uniform sampler2D uSceneDepth;
uniform vec2 uScreen;
uniform mat4 uInvProj;
uniform vec3 uSunColor, uSkyZenith;
uniform float uSunIntensity, uAmbient;
float LinearDepth(float d) { vec4 v = uInvProj * vec4(0.0, 0.0, d * 2.0 - 1.0, 1.0); return -v.z / v.w; }
void main() {
    vec2 q = vUV * 2.0 - 1.0;
    float shape;
    if (vKind == 0) shape = exp(-q.x * q.x * 6.0) * smoothstep(1.0, 0.6, abs(q.y));
    else if (vKind == 2) shape = smoothstep(1.0, 0.7, length(q)) * smoothstep(0.3, 0.6, length(q)); // ring
    else shape = smoothstep(1.0, 0.0, length(q));
    if (vKind == 4 || vKind == 5 || vKind == 8) shape *= 0.7 + 0.3 * sin(q.x * 7.0 + q.y * 5.0 + vLife * 10.0);
    float a = vColor.a * shape;
    // Soft particles: fade where they touch geometry.
    float sceneZ = LinearDepth(texture(uSceneDepth, gl_FragCoord.xy / uScreen).r);
    float z = LinearDepth(gl_FragCoord.z);
    a *= clamp((sceneZ - z) * (vKind <= 2 ? 8.0 : 1.5), 0.0, 1.0);
    if (a < 0.002) discard;
    vec3 light = uSkyZenith * uAmbient * 2.0 + uSunColor * uSunIntensity * 0.35;
    vec3 color = vColor.rgb * light;
    if (vKind == 6) color = vColor.rgb * 12.0 * vLife;         // sparks glow
    FragColor = vec4(color * a, a);                             // premultiplied
}
)";

// ============================================================================ Composite (fog, shafts, underwater, tonemap)
inline const char* kCompositeFS = R"(#version 410 core
in vec2 vUV;
out vec4 FragColor;
uniform sampler2D uColor;
uniform sampler2D uDepth;
uniform sampler2DShadow uShadowMap;
uniform mat4 uInvViewProj, uLightViewProj;
uniform vec3 uCameraPos, uSunDir, uSunColor, uFogColor, uSkyZenith, uSkyHorizon;
uniform float uSunIntensity, uAmbient, uExposure;
uniform float uFogDensity, uFogFalloff, uFogBase, uVolumetric, uTime;
uniform int uSteps, uShadowsEnabled, uOverlay;
uniform int uFogCount;
uniform vec4 uFogMin[8], uFogMax[8];   // w: density / edge fade
uniform vec3 uFogVolColor[8];
uniform int uUnderwater;
uniform vec3 uWaterAbsorption, uWaterScatter;
uniform float uMaxDistance;
vec3 ACES(vec3 x) { const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14; return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0); }
float IGN(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
float Density(vec3 p) {
    float d = uFogDensity * exp(-max(p.y - uFogBase, 0.0) * uFogFalloff);
    for (int i = 0; i < uFogCount; ++i) {
        vec3 inside = min(p - uFogMin[i].xyz, uFogMax[i].xyz - p);
        float depth = min(inside.x, min(inside.y, inside.z));
        if (depth > 0.0) d += uFogMin[i].w * clamp(depth / max(uFogMax[i].w, 0.01), 0.0, 1.0);
    }
    return d;
}
float SunVisibility(vec3 p) {
    if (uShadowsEnabled == 0) return 1.0;
    vec4 l = uLightViewProj * vec4(p, 1.0);
    vec3 s = l.xyz / l.w * 0.5 + 0.5;
    if (s.z > 1.0 || any(lessThan(s.xy, vec2(0.0))) || any(greaterThan(s.xy, vec2(1.0)))) return 1.0;
    return texture(uShadowMap, vec3(s.xy, s.z - 0.002));
}
void main() {
    vec4 src = texture(uColor, vUV);
    float depth = texture(uDepth, vUV).r;
    vec4 wp = uInvViewProj * vec4(vUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 P = wp.xyz / wp.w;
    vec3 ray = P - uCameraPos;
    float dist = depth >= 1.0 ? 1e5 : length(ray);
    vec3 dir = ray / max(length(ray), 1e-4);
    if (uOverlay != 0) { // path traced frame underneath: tonemap the premultiplied overlay only
        if (src.a < 1e-4) discard;
        vec3 l = pow(ACES(src.rgb / src.a * uExposure), vec3(1.0 / 2.2));
        FragColor = vec4(l * src.a, src.a);
        return;
    }
    vec3 hdr = src.rgb;
    if (uUnderwater != 0) {
        vec3 T = exp(-uWaterAbsorption * min(dist, 200.0) * 1.6);
        hdr = hdr * T + uWaterScatter * (uSkyZenith + uSkyHorizon) * uAmbient * 2.2 * (1.0 - T);
    } else {
        // Ray-marched in-scattering with sun shadows (light shafts), then the rest analytically.
        float march = min(dist, uMaxDistance);
        float dt = march / float(uSteps);
        float t = dt * IGN(gl_FragCoord.xy + fract(uTime * 7.0) * 64.0);
        float mu = dot(dir, uSunDir);
        float g = 0.6;
        float phase = (1.0 - g * g) / (4.0 * 3.14159 * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
        vec3 sun = uSunColor * uSunIntensity * phase * 3.0 * uVolumetric;
        vec3 amb = uFogColor * (uAmbient * 0.9 + 0.05);
        vec3 inscatter = vec3(0.0);
        float T = 1.0;
        for (int i = 0; i < uSteps; ++i) {
            vec3 p = uCameraPos + dir * t;
            float d = Density(p);
            if (d > 1e-6) {
                vec3 c = amb;
                for (int k = 0; k < uFogCount; ++k) {
                    vec3 inside = min(p - uFogMin[k].xyz, uFogMax[k].xyz - p);
                    if (min(inside.x, min(inside.y, inside.z)) > 0.0) c = uFogVolColor[k] * (uAmbient * 0.9 + 0.05);
                }
                float st = exp(-d * dt);
                inscatter += T * (c + sun * SunVisibility(p)) * (1.0 - st);
                T *= st;
            }
            t += dt;
        }
        if (dist > march) {
            // Beyond the march: exponential height fog along the remaining path (no shadows).
            vec3 p0 = uCameraPos + dir * march;
            float rest = min(dist - march, 20000.0);
            float h0 = max(p0.y - uFogBase, 0.0), k = uFogFalloff * dir.y;
            float od = abs(k) > 1e-4 ? uFogDensity * exp(-h0 * uFogFalloff) * (1.0 - exp(-k * rest)) / k : uFogDensity * exp(-h0 * uFogFalloff) * rest;
            if (depth >= 1.0) od *= 0.35; // the sky already carries the atmosphere
            float st = exp(-od);
            inscatter += T * (amb + sun) * (1.0 - st);
            T *= st;
        }
        hdr = hdr * T + inscatter;
    }
    vec3 ldr = pow(ACES(hdr * uExposure), vec3(1.0 / 2.2));
    ldr += (IGN(gl_FragCoord.xy) - 0.5) / 255.0; // dither
    FragColor = vec4(ldr, 1.0);
}
)";

} // namespace mage::envglsl
