// Billboard quads for the GPU particles (6 vertices per particle, no vertex buffer).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
struct Particle { vec4 pos; vec4 vel; vec4 color; vec4 prm; vec4 ext; };
layout(std430, set = 2, binding = 4) readonly buffer Particles { Particle p[]; };
layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) flat out int vKind;
layout(location = 3) flat out float vLife;
void main() {
    int id = gl_VertexIndex / 6, corner = gl_VertexIndex % 6;
    const vec2 corners[6] = vec2[6](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    vec2 c = corners[corner];
    Particle q = p[id];
    vKind = int(q.prm.x + 0.5);
    vLife = clamp(q.pos.w / max(q.prm.y, 1e-3), 0.0, 1.0);
    if (q.pos.w <= 0.0 || q.vel.w <= 0.0) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); vUV = vec2(0.0); vColor = vec4(0.0); return; }
    vec3 center = q.pos.xyz;
    vec3 right = env.cameraRight.xyz, up = env.cameraUp.xyz;
    float size = q.vel.w;
    if (vKind == 0) { // rain: a streak along its velocity (motion blur of 1/40 s)
        vec3 axis = q.vel.xyz;
        float len = length(axis);
        axis /= max(len, 1e-4);
        right = normalize(cross(axis, normalize(frame.cameraFog.xyz - center)));
        up = axis * max(len * 0.025, 0.05) / size;
    }
    vec3 world = center + (right * c.x + up * c.y) * size;
    vUV = c * 0.5 + 0.5;
    vColor = q.color;
    if (vKind > 2) vColor.a *= smoothstep(0.0, 0.15, vLife) * (vKind == 4 || vKind == 8 ? smoothstep(1.0, 0.85, vLife) : 1.0);
    gl_Position = frame.viewProj * vec4(world, 1.0);
}
