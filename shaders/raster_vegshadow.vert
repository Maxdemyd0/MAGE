// Shadow caster pass for instanced vegetation (bushes, trunks, low-detail canopies).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
layout(location = 0) in vec3 aPosition;
layout(location = 4) in vec4 iPosScale;
layout(location = 5) in vec4 iParams;
void main() {
    float c = cos(iParams.x), s = sin(iParams.x);
    vec3 p = aPosition * iPosScale.w;
    p = vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
    gl_Position = frame.lightViewProj * vec4(iPosScale.xyz + p, 1.0);
}
