// Temporal anti-aliasing resolve (camera-motion reprojection, 3x3 neighbourhood clamp). The scene was rendered with a
// sub-pixel projection jitter; history is the previous resolved HDR frame. Objects that move on their own are handled by
// the clamp only (no per-object motion vectors).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
#include "raster_lights.glsl"

layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(set = 2, binding = 11) uniform sampler2D historyImage;
layout(set = 2, binding = 12) uniform sampler2D taaDepthImage;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(hdrImage, 0);
    vec3 cur = texelFetch(hdrImage, px, 0).rgb;
    float reset = float(pc.u.x);
    if (reset > 0.5) { outColor = vec4(cur, 1.0); return; }

    vec3 lo = cur, hi = cur;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec3 c = texelFetch(hdrImage, clamp(px + ivec2(x, y), ivec2(0), size - 1), 0).rgb;
            lo = min(lo, c);
            hi = max(hi, c);
        }

    vec2 uv = (vec2(px) + 0.5) / vec2(size);
    float z = texelFetch(taaDepthImage, px, 0).r;
    vec3 history = cur;
    float blend = 0.0;
    if (z < 1.0) {
        vec4 w = frame.invViewProj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, z * 2.0 - 1.0, 1.0);
        vec4 pc4 = taaPrev * vec4(w.xyz / w.w, 1.0);
        if (pc4.w > 0.0) {
            vec2 puv = vec2(pc4.x / pc4.w * 0.5 + 0.5, 0.5 - pc4.y / pc4.w * 0.5);
            if (puv.x >= 0.0 && puv.x <= 1.0 && puv.y >= 0.0 && puv.y <= 1.0) {
                history = clamp(textureLod(historyImage, puv, 0.0).rgb, lo, hi);
                blend = pc.f.x;
            }
        }
    } else {
        // Sky: only the camera rotation moves it; reproject with the pixel's ray at infinity.
        vec4 w = frame.invViewProj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0, 1.0);
        vec3 dir = normalize(w.xyz / w.w - frame.cameraFog.xyz);
        vec4 pc4 = taaPrev * vec4(frame.cameraFog.xyz + dir * 1000.0, 1.0);
        if (pc4.w > 0.0) {
            vec2 puv = vec2(pc4.x / pc4.w * 0.5 + 0.5, 0.5 - pc4.y / pc4.w * 0.5);
            if (puv.x >= 0.0 && puv.x <= 1.0 && puv.y >= 0.0 && puv.y <= 1.0) {
                history = clamp(textureLod(historyImage, puv, 0.0).rgb, lo, hi);
                blend = pc.f.x;
            }
        }
    }
    outColor = vec4(mix(cur, history, blend), 1.0);
}
