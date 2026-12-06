// Shared declarations of the Vulkan raster renderer (set 0 of every raster pipeline).
#ifndef RASTER_COMMON_GLSL
#define RASTER_COMMON_GLSL

layout(std140, set = 0, binding = 0) uniform FrameData {
    mat4 viewProj;      // Vulkan clip space (z in 0..1)
    mat4 invViewProj;   // inverse of the OpenGL-convention view-projection (sky rays)
    vec4 cameraFog;     // xyz camera position, w fog density
    vec4 sunDirInt;     // xyz towards the sun, w sun intensity
    vec4 sunColorExp;   // rgb sun colour, w exposure
    vec4 skyZenith;
    vec4 skyHorizon;
    vec4 groundAmb;     // rgb ground colour, w ambient intensity
    vec4 planes[6];     // frustum planes (world space, inside = positive)
    uvec4 counts;       // x = instance count
    mat4 lightViewProj; // Vulkan clip space of the sun shadow camera
    vec4 shadowParams;  // x enabled, y texel size
} frame;

struct Instance {
    mat4 model;
    vec4 normalCol0, normalCol1, normalCol2;
    vec4 albedoMetal;   // rgb albedo, a metallic
    vec4 emissiveRough; // rgb emissive, a roughness
    vec4 params;        // x checker scale, y alpha, z normal scale, w alpha cutoff
    vec4 boundsCenter;  // world AABB centre
    vec4 boundsExtent;  // world AABB half extent
    uvec4 info;         // x draw index
    uvec4 tex;          // base colour, metal-rough, normal, emissive texture indices
};

layout(std430, set = 0, binding = 1) readonly buffer Instances { Instance instances[]; };
layout(std430, set = 0, binding = 2) buffer Visible { uint visible[]; };
layout(std430, set = 0, binding = 3) buffer Commands { uint cmds[]; }; // 5 uints per draw (VkDrawIndexedIndirectCommand)

vec3 SkyColor(vec3 dir) {
    float y = dir.y;
    vec3 sky = mix(frame.skyHorizon.rgb, frame.skyZenith.rgb, pow(clamp(y, 0.0, 1.0), 0.55));
    vec3 ground = mix(frame.skyHorizon.rgb * 0.85, frame.groundAmb.rgb, clamp(-y * 3.0, 0.0, 1.0));
    return y >= 0.0 ? sky : ground;
}

vec3 ACES(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}
vec3 Present(vec3 hdr) { return pow(ACES(hdr * frame.sunColorExp.w), vec3(1.0 / 2.2)); }

#endif
