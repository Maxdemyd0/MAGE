// Cook-Torrance GGX sun + hemispheric ambient + distance fog: the same maths as the OpenGL PBR shader
// (shadows, textures, weather and skinning are ported separately; see docs/M3_TRACKER.md).
#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "raster_common.glsl"
#include "raster_env.glsl"
#include "raster_lights.glsl"

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
layout(location = 3) flat in uint vInstance;
layout(location = 0) out vec4 outColor;

layout(set = 1, binding = 0) uniform sampler2D textures[];
layout(set = 0, binding = 5) uniform sampler2DShadow shadowMap;
layout(set = 2, binding = 15) uniform sampler2D iblMap; // see raster_ibl.comp

const float PI = 3.14159265359;

// Tangent frame from screen-space derivatives. The viewport is flipped (negative height) so the window-space
// y derivatives are the negative of the OpenGL ones; undo that here.
vec3 PerturbNormal(vec3 N, vec3 sampleN) {
    vec3 dp1 = dFdx(vWorldPos), dp2 = -dFdy(vWorldPos);
    vec2 duv1 = dFdx(vUV), duv2 = -dFdy(vUV);
    vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-20) return N;
    float inv = inversesqrt(m);
    return normalize(T * inv * sampleN.x - B * inv * sampleN.y + N * sampleN.z);
}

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

float ShadowFactor(vec3 N, vec3 L) {
    if (frame.shadowParams.x < 0.5) return 1.0;
    float cascade = SunCascadeShadow(vWorldPos, N, max(dot(N, L), 0.0));
    if (cascade >= 0.0) return cascade;
    vec4 lp = frame.lightViewProj * vec4(vWorldPos, 1.0);
    vec3 p = vec3(lp.xy / lp.w * 0.5 + 0.5, lp.z / lp.w); // z already in Vulkan 0..1
    if (p.z > 1.0 || p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) return 1.0;
    float bias = max(0.0025 * (1.0 - dot(N, L)), 0.0007);
    float sum = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            sum += texture(shadowMap, vec3(p.xy + vec2(x, y) * frame.shadowParams.y, p.z - bias));
    return sum / 9.0;
}

vec2 SkyUv(vec3 d) { return vec2(atan(d.z, d.x) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI); }

void ApplyDecals(vec3 N, inout vec3 albedo, inout float roughness) {
    vec3 dx = dFdx(vWorldPos), dy = dFdy(vWorldPos); // gradients taken outside the loop's non-uniform control flow
    for (uint i = 0u; i < lightHead.z; ++i) {
        vec3 p = (decals[i].worldToDecal * vec4(vWorldPos, 1.0)).xyz;
        if (any(greaterThan(abs(p), vec3(0.5))) || dot(N, decals[i].axisRough.xyz) < 0.35) continue;
        mat3 m = mat3(decals[i].worldToDecal);
        vec4 t = textureGrad(textures[nonuniformEXT(decals[i].tex.x)], p.xz + 0.5, (m * dx).xz, (m * dy).xz);
        float cover = clamp(t.a * decals[i].color.a, 0.0, 1.0);
        albedo = mix(albedo, t.rgb * decals[i].color.rgb, cover);
        if (decals[i].axisRough.w >= 0.0) roughness = mix(roughness, clamp(decals[i].axisRough.w, 0.04, 1.0), cover);
    }
}

void main() {
    Instance inst = instances[vInstance];
    vec4 base = texture(textures[nonuniformEXT(inst.tex.x)], vUV);
    if (inst.params.w > 0.0 && base.a * inst.params.y < inst.params.w) discard;
    if ((lightHead.w & 2u) != 0u) { outColor = vec4(0.0); return; } // path traced frame: only depth is used
    vec4 mr = texture(textures[nonuniformEXT(inst.tex.y)], vUV);
    vec3 albedo = inst.albedoMetal.rgb * base.rgb;
    float metallic = inst.albedoMetal.a * mr.b;
    float checkerScale = inst.params.x;
    if (checkerScale > 0.0) {
        vec2 cell = floor(vWorldPos.xz / checkerScale);
        float checker = mod(cell.x + cell.y, 2.0);
        vec2 f = fract(vWorldPos.xz / (checkerScale * 8.0));
        float line = step(0.995, max(f.x, f.y)) + step(max(f.x, f.y), 0.005);
        albedo *= mix(0.55, 1.0, checker) * (1.0 - 0.35 * clamp(line, 0.0, 1.0));
    }
    vec3 N = normalize(gl_FrontFacing ? vNormal : -vNormal);
    vec3 geoN = N;
    if (inst.tex.z != 0u) {
        vec3 nm = texture(textures[nonuniformEXT(inst.tex.z)], vUV).xyz * 2.0 - 1.0;
        N = PerturbNormal(N, vec3(nm.xy * inst.params.z, nm.z));
    }
    float roughness = clamp(inst.emissiveRough.a * mr.g, 0.04, 1.0);
    if (lightHead.z > 0u) ApplyDecals(geoN, albedo, roughness);
    if (env.flags.x > 0.5) ApplyWeather(vWorldPos, geoN, albedo, roughness, metallic, N);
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
    vec3 direct = (kD * albedo / PI + specular) * frame.sunColorExp.rgb * frame.sunDirInt.w * NdotL * ShadowFactor(N, L);

    if (lightHead.x > 0u) { // clustered local lights
        float viewDepth = (frame.viewProj * vec4(vWorldPos, 1.0)).w;
        uint cluster = LightClusterOf(gl_FragCoord.xy, viewDepth);
        uint n = clusterData[cluster * CLUSTER_STRIDE];
        for (uint i = 0u; i < n; ++i) {
            LocalLight l = lights[clusterData[cluster * CLUSTER_STRIDE + 1u + i]];
            vec3 toLight = l.posRadius.xyz - vWorldPos;
            float att = LightAttenuation(l, toLight);
            if (att <= 0.0) continue;
            vec3 Ll = normalize(toLight);
            vec3 Hl = normalize(V + Ll);
            float nl = max(dot(N, Ll), 0.0);
            float nh = max(dot(N, Hl), 0.0);
            vec3 Fl = FresnelSchlick(max(dot(Hl, V), 0.0), F0);
            float Gl = GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(nl, roughness);
            vec3 specL = (DistributionGGX(nh, roughness) * Gl * Fl) / max(4.0 * NdotV * nl, 1e-4);
            vec3 kDl = (vec3(1.0) - Fl) * (1.0 - metallic);
            int layer = int(l.params.y);
            float lightShadow = layer >= 0 ? SpotShadow(layer, vWorldPos + geoN * 0.04, nl) : 1.0;
            direct += (kDl * albedo / PI + specL) * l.colorInt.rgb * att * nl * lightShadow;
        }
    }

    float ambientK = frame.groundAmb.w;
    vec3 hemi = mix(frame.groundAmb.rgb, mix(frame.skyHorizon.rgb, frame.skyZenith.rgb, 0.5), N.y * 0.5 + 0.5) * ambientK;
    vec3 Fa = FresnelSchlick(NdotV, F0);
    vec3 R = reflect(-V, N);
    vec3 ambient = (1.0 - Fa) * (1.0 - metallic) * albedo * hemi + Fa * SkyColor(R) * ambientK * (1.0 - roughness * 0.85);
    if ((lightHead.w & 1u) != 0u) { // image based lighting: prefiltered sky and irradiance, analytic split-sum BRDF (Karis)
        vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
        float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
        vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
        vec3 spec = F0 * ab.x + ab.y;
        ambient = ((1.0 - spec) * (1.0 - metallic) * albedo * textureLod(iblMap, SkyUv(N), 3.0).rgb +
                   spec * textureLod(iblMap, SkyUv(R), roughness * 3.0).rgb) * ambientK;
    }

    vec3 color = direct + ambient + inst.emissiveRough.rgb * texture(textures[nonuniformEXT(inst.tex.w)], vUV).rgb;
    if (env.flags.x > 0.5) { outColor = vec4(color, 1.0); return; } // environment path: fog and tonemapping happen in the composite pass
    float dist = length(frame.cameraFog.xyz - vWorldPos);
    float fog = 1.0 - exp(-pow(dist * frame.cameraFog.w, 1.6));
    color = mix(color, SkyColor(-V), clamp(fog, 0.0, 1.0));
    outColor = vec4(color, 1.0); // HDR; the tonemap pass applies exposure + ACES + gamma
}
