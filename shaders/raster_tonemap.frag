#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
void main() {
    vec3 hdr = texture(hdrImage, vNdc * 0.5 + 0.5).rgb;
    outColor = vec4(Present(hdr), 1.0);
}
