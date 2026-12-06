// Path traced display: the traced frame (display-ready RGBA8, rows bottom-up) plus the raster particle layer
// (premultiplied HDR in set 0 binding 4, alpha = coverage; only valid when pc.u.x == 1).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

void main() {
    vec2 uv = gl_FragCoord.xy * env.screen.zw;
    vec3 col = texture(ptImage, vec2(uv.x, 1.0 - uv.y)).rgb;
    if (pc.u.x == 1u) {
        vec4 layer = texture(hdrImage, uv);
        col = col * (1.0 - clamp(layer.a, 0.0, 1.0)) + Present(layer.rgb);
    }
    outColor = vec4(col, 1.0);
}
