#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vUV;
layout(location = 3) flat out uint vInstance;

void main() {
    uint id = visible[gl_InstanceIndex];
    Instance inst = instances[id];
    vec4 world = inst.model * vec4(aPosition, 1.0);
    vWorldPos = world.xyz;
    vNormal = mat3(inst.normalCol0.xyz, inst.normalCol1.xyz, inst.normalCol2.xyz) * aNormal;
    vUV = aUV;
    vInstance = id;
    gl_Position = frame.viewProj * world;
}
