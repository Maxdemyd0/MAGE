// Gerstner water surface on a unit grid (same maths as the OpenGL path). pc.u.x selects the water body.
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec3 aPosition; // x, z in 0..1
layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vXZ;
void main() {
    WaterBody w = env.water[pc.u.x];
    float uTime = env.envGlobal.w;
    vec2 xz = mix(w.bounds.xy, w.bounds.zw, aPosition.xz);
    vec3 p = vec3(xz.x, w.levelTurb.x, xz.y);
    vec3 tangentX = vec3(1, 0, 0), tangentZ = vec3(0, 0, 1);
    // Edges stay put so the surface meets the shore.
    float edge = smoothstep(0.0, 0.04, min(min(aPosition.x, 1.0 - aPosition.x), min(aPosition.z, 1.0 - aPosition.z)));
    for (int i = 0; i < 4; ++i) {
        vec2 D = w.waveA[i].xy;
        float A = w.waveA[i].z * edge, k = 6.2831853 / max(w.waveA[i].w, 0.01), Q = w.waveB[i].x / max(k * A * 4.0, 1e-3);
        float f = k * (dot(D, xz) - w.waveB[i].y * uTime);
        p.xz += Q * A * D * cos(f);
        p.y += A * sin(f);
        tangentX += vec3(-Q * A * D.x * D.x * k * sin(f), A * k * D.x * cos(f), -Q * A * D.x * D.y * k * sin(f));
        tangentZ += vec3(-Q * A * D.x * D.y * k * sin(f), A * k * D.y * cos(f), -Q * A * D.y * D.y * k * sin(f));
    }
    vWorldPos = p;
    vNormal = normalize(cross(tangentZ, tangentX));
    vXZ = xz;
    gl_Position = frame.viewProj * vec4(p, 1.0);
}
