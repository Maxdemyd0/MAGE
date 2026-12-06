#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 world = frame.invViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(world.xyz / world.w - frame.cameraFog.xyz);
    vec3 color = SkyColor(dir);
    float sun = max(dot(dir, normalize(frame.sunDirInt.xyz)), 0.0);
    color += frame.sunColorExp.rgb * (pow(sun, 2000.0) * 30.0 + pow(sun, 12.0) * 0.25) * (frame.sunDirInt.w / 3.0);
    outColor = vec4(color, 1.0);
}
