#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
layout(location = 3) flat in float vTint;
layout(location = 4) flat in int vLayer;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 5) uniform sampler2DShadow shadowMap;

float Shadow() {
    if (frame.shadowParams.x < 0.5) return 1.0;
    vec4 lp = frame.lightViewProj * vec4(vWorldPos, 1.0);
    vec3 p = vec3(lp.xy / lp.w * 0.5 + 0.5, lp.z / lp.w); // z already in Vulkan 0..1
    if (p.z > 1.0 || any(lessThan(p.xy, vec2(0.0))) || any(greaterThan(p.xy, vec2(1.0)))) return 1.0;
    float s = 0.0;
    for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) s += texture(shadowMap, vec3(p.xy + vec2(x, y) * frame.shadowParams.y, p.z - 0.002));
    return s / 9.0;
}
void main() {
    int uKind = int(pc.u.x);
    vec3 base = env.layerColor[clamp(vLayer, 0, 15)].rgb * (1.0 + vTint * 0.18);
    vec3 albedo = base;
    if (uKind == 0) albedo *= mix(0.45, 1.15, clamp(vUV.y, 0.0, 1.0));      // darker at the root
    if (uKind == 2) albedo = vec3(0.23, 0.17, 0.12) * (1.0 + vTint * 0.1);  // bark
    vec3 N = normalize(gl_FrontFacing ? vNormal : -vNormal);
    float roughness = 0.75, metallic = 0.0;
    ApplyWeather(vWorldPos, vec3(0.0, 1.0, 0.0), albedo, roughness, metallic, N);
    vec3 L = normalize(frame.sunDirInt.xyz);
    float wrap = uKind == 2 ? max(dot(N, L), 0.0) : clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);
    vec3 V = normalize(frame.cameraFog.xyz - vWorldPos);
    float translucency = uKind == 2 ? 0.0 : pow(clamp(dot(-V, L), 0.0, 1.0), 4.0) * 0.6;
    float sh = Shadow();
    vec3 sunColor = frame.sunColorExp.rgb;
    float sunIntensity = frame.sunDirInt.w;
    vec3 direct = albedo * sunColor * sunIntensity * (wrap + translucency) * sh / 3.14159;
    vec3 hemi = mix(frame.groundAmb.rgb, mix(frame.skyHorizon.rgb, frame.skyZenith.rgb, 0.5), N.y * 0.5 + 0.5) * frame.groundAmb.w;
    float ao = uKind == 0 ? mix(0.35, 1.0, clamp(vUV.y, 0.0, 1.0)) : uKind == 3 ? 0.75 : 1.0;
    vec3 spec = vec3(0.04) * pow(max(dot(reflect(-L, N), V), 0.0), mix(8.0, 64.0, 1.0 - roughness)) * sunColor * sunIntensity * sh * (1.0 - roughness);
    outColor = vec4(direct + albedo * hemi * ao + spec, 1.0);
}
