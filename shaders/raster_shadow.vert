#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"

layout(location = 0) in vec3 aPosition;
layout(location = 2) in vec2 aUV;
layout(location = 0) out vec2 vUV;
layout(location = 1) flat out uint vInstance;

void main() {
    uint id = visible[gl_InstanceIndex];
    vUV = aUV;
    vInstance = id;
    gl_Position = frame.lightViewProj * (instances[id].model * vec4(aPosition, 1.0));
}
