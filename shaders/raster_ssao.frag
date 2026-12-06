// Screen-space ambient occlusion (Alchemy-style) applied to the HDR scene: 16 samples on a spiral around the pixel, depth copy in
// set 2 binding 12. The occlusion multiplies the whole HDR colour (there is no separate ambient buffer), so it also darkens lit
// surfaces a little. pc.f.x = radius (m), pc.f.y = intensity.
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(set = 2, binding = 12) uniform sampler2D aoDepthImage;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

vec3 WorldAt(ivec2 px, ivec2 size, float z) {
    vec2 uv = (vec2(px) + 0.5) / vec2(size);
    vec4 w = frame.invViewProj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, z * 2.0 - 1.0, 1.0);
    return w.xyz / w.w;
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(aoDepthImage, 0);
    vec3 col = texelFetch(hdrImage, px, 0).rgb;
    float z = texelFetch(aoDepthImage, px, 0).r;
    if (z >= 1.0) { outColor = vec4(col, 1.0); return; }
    vec3 P = WorldAt(px, size, z);
    vec3 cam = frame.cameraFog.xyz;
    float dist = length(cam - P);
    // Normal from the smaller depth difference on each axis.
    ivec2 mx = clamp(px + ivec2(1, 0), ivec2(0), size - 1), nx = clamp(px - ivec2(1, 0), ivec2(0), size - 1);
    ivec2 my = clamp(px + ivec2(0, 1), ivec2(0), size - 1), ny = clamp(px - ivec2(0, 1), ivec2(0), size - 1);
    vec3 Px1 = WorldAt(mx, size, texelFetch(aoDepthImage, mx, 0).r), Px0 = WorldAt(nx, size, texelFetch(aoDepthImage, nx, 0).r);
    vec3 Py1 = WorldAt(my, size, texelFetch(aoDepthImage, my, 0).r), Py0 = WorldAt(ny, size, texelFetch(aoDepthImage, ny, 0).r);
    vec3 dx = abs(length(cam - Px1) - dist) < abs(length(cam - Px0) - dist) ? Px1 - P : P - Px0;
    vec3 dy = abs(length(cam - Py1) - dist) < abs(length(cam - Py0) - dist) ? Py1 - P : P - Py0;
    vec3 N = normalize(cross(dx, dy));
    if (dot(N, cam - P) < 0.0) N = -N;

    float radius = pc.f.x;
    float radPx = clamp(radius * 0.5 * float(size.y) * abs(frame.viewProj[1][1]) / max(dist, 0.1), 2.0, 96.0);
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    const int SAMPLES = 16;
    float occ = 0.0;
    for (int i = 0; i < SAMPLES; ++i) {
        float a = (float(i) + ign) * 2.39996323;
        float r = sqrt((float(i) + 0.5) / float(SAMPLES)) * radPx;
        ivec2 sp = clamp(px + ivec2(round(vec2(cos(a), sin(a)) * r)), ivec2(0), size - 1);
        float sz = texelFetch(aoDepthImage, sp, 0).r;
        if (sz >= 1.0) continue;
        vec3 v = WorldAt(sp, size, sz) - P;
        float d2 = dot(v, v);
        if (d2 > radius * radius * 1.5) continue;
        occ += max(dot(N, v) - 0.02 * dist * 0.1, 0.0) / (d2 + 0.0025);
    }
    float ao = clamp(1.0 - pc.f.y * 2.0 * radius * occ / float(SAMPLES), 0.0, 1.0);
    outColor = vec4(col * ao, 1.0);
}
