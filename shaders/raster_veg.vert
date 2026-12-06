// Instanced vegetation (grass, bush, trunk, canopy) with wind bend (same maths as the OpenGL path).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 4) in vec4 iPosScale; // base position, scale
layout(location = 5) in vec4 iParams;   // rotation, tint, layer, seed
layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vUV;
layout(location = 3) flat out float vTint;
layout(location = 4) flat out int vLayer;

void main() {
    int uKind = int(pc.u.x);
    float uMaxDistance = pc.f.x, uTime = env.envGlobal.w;
    vec3 uWind = env.wind.xyz;
    float d = distance(frame.cameraFog.xz, iPosScale.xz);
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
    float wind = length(uWind);
    vec2 wdir = wind > 0.01 ? uWind.xz / wind : vec2(1.0, 0.0);
    float wave = sin(uTime * 1.7 + dot(iPosScale.xz, wdir) * 0.35 + iParams.w * 6.0) * 0.5 + 0.5;
    float gust = sin(uTime * 0.6 + dot(iPosScale.xz, wdir) * 0.05) * 0.5 + 0.5;
    float h = max(aPosition.y, 0.0);
    float bend = 0.0;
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
    vTint = iParams.y;
    vLayer = int(iParams.z + 0.5);
    gl_Position = frame.viewProj * world;
}
