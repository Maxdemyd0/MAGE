// Environment sky: single-scattering atmosphere, stars, moon with phase, clouds, sun disc (HDR, same maths as the OpenGL path).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
#include "raster_sky.glsl"
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

void main() {
    vec4 world = frame.invViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(world.xyz / world.w - frame.cameraFog.xyz);
    outColor = vec4(EnvSkyRadiance(dir, true), 1.0);
}
