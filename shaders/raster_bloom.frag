// Bloom chain. pc.u.x = 0: first downsample (13 tap, Karis average against fireflies), 1: downsample, 2: upsample (tent) that is
// ADDED to the destination (additive blend, alpha 0). The source is set 0 binding 4.
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec3 Karis(vec3 c) { return c / (1.0 + Luma(c)); }

void main() {
    vec2 uv = gl_FragCoord.xy / pc.f.yz; // destination size in pc.f.yz
    vec2 t = 1.0 / vec2(textureSize(hdrImage, 0));
    if (pc.u.x == 2u) {
        vec3 s = texture(hdrImage, uv + t * vec2(-1, -1)).rgb + 2.0 * texture(hdrImage, uv + t * vec2(0, -1)).rgb + texture(hdrImage, uv + t * vec2(1, -1)).rgb
               + 2.0 * texture(hdrImage, uv + t * vec2(-1, 0)).rgb + 4.0 * texture(hdrImage, uv).rgb + 2.0 * texture(hdrImage, uv + t * vec2(1, 0)).rgb
               + texture(hdrImage, uv + t * vec2(-1, 1)).rgb + 2.0 * texture(hdrImage, uv + t * vec2(0, 1)).rgb + texture(hdrImage, uv + t * vec2(1, 1)).rgb;
        outColor = vec4(s / 16.0 * pc.f.x, 0.0);
        return;
    }
    vec3 a = texture(hdrImage, uv + t * vec2(-2, -2)).rgb, b = texture(hdrImage, uv + t * vec2(0, -2)).rgb, c = texture(hdrImage, uv + t * vec2(2, -2)).rgb;
    vec3 d = texture(hdrImage, uv + t * vec2(-1, -1)).rgb, e = texture(hdrImage, uv + t * vec2(1, -1)).rgb;
    vec3 f = texture(hdrImage, uv + t * vec2(-2, 0)).rgb, g = texture(hdrImage, uv).rgb, h = texture(hdrImage, uv + t * vec2(2, 0)).rgb;
    vec3 i = texture(hdrImage, uv + t * vec2(-1, 1)).rgb, j = texture(hdrImage, uv + t * vec2(1, 1)).rgb;
    vec3 k = texture(hdrImage, uv + t * vec2(-2, 2)).rgb, l = texture(hdrImage, uv + t * vec2(0, 2)).rgb, m = texture(hdrImage, uv + t * vec2(2, 2)).rgb;
    vec3 r;
    if (pc.u.x == 0u) {
        vec3 g0 = (Karis(d) + Karis(e) + Karis(i) + Karis(j)) * 0.25 * 0.5;
        vec3 g1 = (Karis(a) + Karis(b) + Karis(f) + Karis(g)) * 0.25 * 0.125;
        vec3 g2 = (Karis(b) + Karis(c) + Karis(g) + Karis(h)) * 0.25 * 0.125;
        vec3 g3 = (Karis(f) + Karis(g) + Karis(k) + Karis(l)) * 0.25 * 0.125;
        vec3 g4 = (Karis(g) + Karis(h) + Karis(l) + Karis(m)) * 0.25 * 0.125;
        vec3 w = g0 + g1 + g2 + g3 + g4;
        r = w / max(1.0 - Luma(w), 0.05); // undo the Karis weight
    } else {
        r = (d + e + i + j) * 0.25 * 0.5 + (a + b + f + g) * 0.25 * 0.125 + (b + c + g + h) * 0.25 * 0.125 + (f + g + k + l) * 0.25 * 0.125 + (g + h + l + m) * 0.25 * 0.125;
    }
    outColor = vec4(r, 1.0);
}
