// Cook-Torrance GGX sun + hemispheric ambient + distance fog: the same maths as the OpenGL PBR shader
// (shadows, textures, weather and skinning are ported separately; see docs/M3_TRACKER.md).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
layout(location = 3) flat in uint vInstance;
layout(location = 0) out vec4 outColor;

const float PI = 3.14159265359;

float DistributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}
float GeometrySchlickGGX(float NdotX, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / (NdotX * (1.0 - k) + k);
}
vec3 FresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

void main() {
    Instance inst = instances[vInstance];
    vec3 albedo = inst.albedoMetal.rgb;
    float metallic = inst.albedoMetal.a;
    float checkerScale = inst.params.x;
    if (checkerScale > 0.0) {
        vec2 cell = floor(vWorldPos.xz / checkerScale);
        float checker = mod(cell.x + cell.y, 2.0);
        vec2 f = fract(vWorldPos.xz / (checkerScale * 8.0));
        float line = step(0.995, max(f.x, f.y)) + step(max(f.x, f.y), 0.005);
        albedo *= mix(0.55, 1.0, checker) * (1.0 - 0.35 * clamp(line, 0.0, 1.0));
    }
    vec3 N = normalize(gl_FrontFacing ? vNormal : -vNormal);
    float roughness = clamp(inst.emissiveRough.a, 0.04, 1.0);
    vec3 V = normalize(frame.cameraFog.xyz - vWorldPos);
    vec3 L = normalize(frame.sunDirInt.xyz);
    vec3 H = normalize(V + L);
    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotH = max(dot(N, H), 0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);
    float D = DistributionGGX(NdotH, roughness);
    float G = GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
    vec3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 direct = (kD * albedo / PI + specular) * frame.sunColorExp.rgb * frame.sunDirInt.w * NdotL;

    float ambientK = frame.groundAmb.w;
    vec3 hemi = mix(frame.groundAmb.rgb, mix(frame.skyHorizon.rgb, frame.skyZenith.rgb, 0.5), N.y * 0.5 + 0.5) * ambientK;
    vec3 Fa = FresnelSchlick(NdotV, F0);
    vec3 R = reflect(-V, N);
    vec3 ambient = (1.0 - Fa) * (1.0 - metallic) * albedo * hemi + Fa * SkyColor(R) * ambientK * (1.0 - roughness * 0.85);

    vec3 color = direct + ambient + inst.emissiveRough.rgb;
    float dist = length(frame.cameraFog.xyz - vWorldPos);
    float fog = 1.0 - exp(-pow(dist * frame.cameraFog.w, 1.6));
    color = mix(color, SkyColor(-V), clamp(fog, 0.0, 1.0));
    outColor = vec4(color, 1.0); // HDR; the tonemap pass applies exposure + ACES + gamma
}
