#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "raster_common.glsl"

layout(set = 1, binding = 0) uniform sampler2D textures[];
layout(location = 0) in vec2 vUV;
layout(location = 1) flat in uint vInstance;

void main() {
    Instance inst = instances[vInstance];
    if (inst.params.w > 0.0 && texture(textures[nonuniformEXT(inst.tex.x)], vUV).a * inst.params.y < inst.params.w) discard;
}
