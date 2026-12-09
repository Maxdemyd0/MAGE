// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
//
// MAGE path tracer - shared bindings and helpers.
// !!! Binding layout and the Frame/Instance/Light structs mirror src/raytracing/PathTracer.cpp !!!

#extension GL_EXT_ray_query : require
#extension GL_EXT_nonuniform_qualifier : require

const float PI = 3.14159265359;

// ---------------------------------------------------------------------------- scene
layout(set = 0, binding = 0) uniform accelerationStructureEXT uTLAS;
layout(std430, set = 0, binding = 1) readonly buffer Vertices { float vertices[]; };  // 8 floats: pos, normal, uv
layout(std430, set = 0, binding = 2) readonly buffer Indices { uint indices[]; };
layout(std430, set = 0, binding = 3) readonly buffer Meshes { uvec4 meshes[]; };      // firstIndex, vertexOffset, indexCount, -

struct Instance {
    vec4 albedoMetallic;    // rgb base color, a metallic
    vec4 emissionRoughness; // rgb emitted radiance, a roughness
    vec4 layer;             // x checker scale (m), y clearcoat, z clearcoat roughness, w transmission
    vec4 misc;              // x ior, y light selection probability (0 = not a light), z first vertex of last frame's pose (uint bits, skinned), w moving
    uvec4 ids;              // x mesh index, y triangle count, z flags (INSTANCE_*), w first vertex
    vec4 row0, row1, row2;  // object -> world (rows of the 3x4 matrix)
    uvec4 textures;         // base color, metallic-roughness, normal, emissive (0 = none)
    vec4 surface;           // x normal scale, y alpha, z alpha cutoff
    vec4 motion0, motion1, motion2; // this frame's world point -> last frame's (identity when unmoved)
};
layout(std430, set = 0, binding = 4) readonly buffer Instances { Instance instances[]; };

const uint INSTANCE_TRANSMISSIVE = 1u;
const uint INSTANCE_EMISSIVE = 2u;
const uint INSTANCE_MASKED = 4u;
const uint INSTANCE_SKINNED = 8u;   // vertices live in skinnedVertices
const uint INSTANCE_WATER = 16u;    // water surface: emissionRoughness.rgb = absorption (1/m), layer.xyz = scattering (1/m), misc.x = ior

layout(std140, set = 0, binding = 5) uniform Frame {
    mat4 invViewProj;
    mat4 prevViewProj;
    vec4 cameraPos;      // xyz world (m), w delta time (s)
    vec4 cameraBasis;    // xyz camera forward, w focus distance (m)
    vec4 sunDir;         // xyz towards the sun, w = cos(angular radius)
    vec4 solarIrradiance;// rgb top-of-atmosphere irradiance, w sun angular radius (rad)
    vec4 rayleigh;       // rgb scattering (1/km), w scale height (km)
    vec4 mie;            // x scattering, y extinction (1/km), z phase g, w scale height (km)
    vec4 ozone;          // rgb absorption (1/km), w ground albedo
    vec4 planet;         // x bottom radius, y top radius (km), z camera altitude (km), w haze multiplier
    vec4 camera;         // x EV compensation, y manual EV100, z bloom intensity, w lens aperture radius (m)
    vec4 night;          // rgb night sky radiance, w firefly clamp
    uvec4 params0;       // x frame index, y max bounces, z samples per pixel, w flags
    vec4 params1;        // x luminance scale, y max history, z color sigma, w moving min alpha
    uvec4 size;          // x width, y height, z instance count, w atrous iterations
    uvec4 counts;        // x light count, y bloom levels, z camera flags, w pixel spread angle (float bits)
    vec4 weather;        // x cloud cover, y cloud darkness, z lightning flash, w surface field present
    vec4 envField;       // xy origin (m), z cell size (m), w cells across (0 = none)
    vec4 water;          // xyz absorption (1/m) of the water the camera is in, w 1 = camera underwater
    vec4 waterScatter;   // xyz scattering (1/m) of that water, w index of refraction
} ubo;

const uint FLAG_STATIC = 1u;
const uint FLAG_RESET = 2u;
const uint FLAG_ACCUMULATE = 4u;
const uint FLAG_CAMERA_STILL = 16u;  // the camera did not move: pixels on unmoved surfaces reuse the same history texel
const uint FLAG_SPATIAL_LIGHTS = 65536u; // params0.w bit 16: pick emitters by distance / orientation; bits 8..15: light samples per shading point
const uint CAMERA_AUTO_EXPOSURE = 1u;
const uint CAMERA_LIGHT_SAMPLING = 2u;
const uint CAMERA_AERIAL = 4u;

// ---------------------------------------------------------------------------- images
layout(set = 0, binding = 6, rgba16f) uniform image2D noisyIllum;
layout(set = 0, binding = 7, rgba16f) uniform image2D gAlbedo;
layout(set = 0, binding = 8, rgba16f) uniform image2D gEmission;
layout(set = 0, binding = 9, rgba16f) uniform image2D gNormal[2];      // xyz normal, a roughness
layout(set = 0, binding = 10, rgba32f) uniform image2D gPos[2];        // xyz world position, a = 1 hit / 0 sky
layout(set = 0, binding = 11, rgba16f) uniform image2D historyColor[2];
layout(set = 0, binding = 12, rgba32f) uniform image2D historyMoments[2]; // x m1, y m2, z history length
layout(set = 0, binding = 13, rgba16f) uniform image2D filterTemp[2];  // rgb illumination, a variance
layout(set = 0, binding = 14, rgba8) uniform writeonly image2D outColor;
layout(set = 0, binding = 15, rgba32f) uniform image2D gGuide;      // xyz normal, w view distance (-1 = sky)

struct Light { uint instance; float cdf; float pdf; float power; vec4 posRadius; }; // posRadius: world bounding sphere of the emitter
layout(std430, set = 0, binding = 16) readonly buffer Lights { Light lights[]; };

layout(std430, set = 0, binding = 17) buffer Exposure {
    uint histogram[256];
    float exposure;      // linear multiplier applied before tonemapping
    float ev100;         // current exposure value (for the UI)
    float averageLum;    // scene luminance (cd/m2)
    float pad;
} exposureData;

layout(set = 0, binding = 18, rgba16f) uniform image2D hdrColor;
layout(set = 0, binding = 19) uniform sampler2D hdrTex;
layout(set = 0, binding = 20, rgba16f) uniform image2D lutImage[3];   // 0 transmittance, 1 multiple scattering, 2 sky view
layout(set = 0, binding = 21) uniform sampler2D lutTex[3];
layout(set = 0, binding = 22, rgba16f) uniform image2D bloomImage[6];
layout(set = 0, binding = 23) uniform sampler2D bloomTex[6];

layout(set = 0, binding = 24) uniform sampler2D materialTex[1024];

layout(std430, set = 0, binding = 25) readonly buffer SkinnedVertices { float skinnedVertices[]; };
layout(set = 0, binding = 27, rgba16f) uniform image2D gMotion;      // xyz: where this frame's surface point was last frame, minus where it is (moving surfaces only)
layout(std430, set = 0, binding = 26) readonly buffer EnvField { vec4 envField[]; }; // wet, puddle mm, snow mm, top height

// Surface field (rain, puddles, snow) at a world position; w = top surface height (-1e9 outside).
vec4 EnvFieldAt(vec3 p) {
    if (ubo.envField.w < 1.0) return vec4(0.0, 0.0, 0.0, -1e9);
    vec2 g = (p.xz - ubo.envField.xy) / ubo.envField.z - 0.5;
    int n = int(ubo.envField.w);
    ivec2 i0 = ivec2(floor(g));
    vec2 f = g - vec2(i0);
    if (any(lessThan(i0, ivec2(0))) || any(greaterThanEqual(i0 + 1, ivec2(n)))) return vec4(0.0, 0.0, 0.0, -1e9);
    vec4 a = envField[i0.y * n + i0.x], b = envField[i0.y * n + i0.x + 1];
    vec4 c = envField[(i0.y + 1) * n + i0.x], d = envField[(i0.y + 1) * n + i0.x + 1];
    vec4 v = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    ivec2 nearest = clamp(ivec2(floor(g + 0.5)), ivec2(0), ivec2(n - 1));
    v.w = envField[nearest.y * n + nearest.x].w;
    return v;
}

layout(push_constant) uniform Push { ivec4 pass; } pc;

ivec2 ImageSize() { return ivec2(ubo.size.xy); }
uint CurrentIndex() { return ubo.params0.x & 1u; }
uint PreviousIndex() { return (ubo.params0.x & 1u) ^ 1u; }

// ---------------------------------------------------------------------------- random
uint PcgHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
uint InitRng(ivec2 px, uint frame) { return PcgHash(uint(px.x) + PcgHash(uint(px.y) + PcgHash(frame))); }
float Rand(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float((word >> 22u) ^ word) * (1.0 / 4294967296.0);
}

float Luminance(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
