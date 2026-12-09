// Local lights of the Vulkan raster renderer (points and spots) with a clustered grid. Include after raster_common.glsl.
// Set 2, binding 8: header + light list (written by the CPU), binding 9: per cluster {count, indices[CLUSTER_MAX]} (written by
// raster_lightcull.comp). The grid is CLUSTER_X x CLUSTER_Y screen tiles x CLUSTER_Z exponential depth slices (view depth = clip w).
#ifndef RASTER_LIGHTS_GLSL
#define RASTER_LIGHTS_GLSL

const uint CLUSTER_X = 16u, CLUSTER_Y = 9u, CLUSTER_Z = 24u, CLUSTER_MAX = 64u;
const uint CLUSTER_STRIDE = CLUSTER_MAX + 1u;

// Projected material decal: the unit box (-0.5..0.5) of decal space, projected along its Y axis onto surfaces facing it.
struct Decal {
    mat4 worldToDecal;
    vec4 color;       // rgb tint, a opacity (times the texture's alpha)
    vec4 axisRough;   // xyz decal up axis (world), w roughness override (< 0 keeps the surface's)
    uvec4 tex;        // x base colour texture (0 = white)
};

struct LocalLight {
    vec4 posRadius;   // xyz position, w radius (influence range)
    vec4 colorInt;    // rgb colour * intensity
    vec4 dirCos;      // spot: xyz direction the light points to, w cos(outer cone); point: w = -2
    vec4 params;      // x cos(inner cone), y shadow layer (-1 none), z/w unused
};

layout(std430, set = 2, binding = 8) readonly buffer LightData {
    uvec4 lightHead;  // x light count, y sun cascades (layers 4.. of the shadow array), z decals, w bit 0 image based lighting, bit 1 depth only
    vec4 lightScreen; // width, height, near, far
    mat4 taaPrev;     // previous frame view-projection (unjittered, Vulkan clip) for the TAA resolve
    mat4 spotVP[6];   // view-projection (Vulkan clip) of the shadow layers: 4 spots, then the sun cascades
    Decal decals[64];
    LocalLight lights[];
};
layout(set = 2, binding = 10) uniform sampler2DArrayShadow spotShadowMap;
layout(std430, set = 2, binding = 9) buffer ClusterData { uint clusterData[]; };

uint LightClusterOf(vec2 fragCoord, float viewDepth) {
    uint cx = min(uint(max(fragCoord.x / lightScreen.x, 0.0) * float(CLUSTER_X)), CLUSTER_X - 1u);
    uint cy = min(uint(max(fragCoord.y / lightScreen.y, 0.0) * float(CLUSTER_Y)), CLUSTER_Y - 1u);
    float s = log(max(viewDepth, lightScreen.z) / lightScreen.z) / log(lightScreen.w / lightScreen.z) * float(CLUSTER_Z);
    uint cz = min(uint(max(s, 0.0)), CLUSTER_Z - 1u);
    return (cz * CLUSTER_Y + cy) * CLUSTER_X + cx;
}

// Radiance scale of a light at 'toLight' (unnormalised, world space): windowed inverse square, spot cone.
float LightAttenuation(LocalLight l, vec3 toLight) {
    float d2 = dot(toLight, toLight);
    float r2 = l.posRadius.w * l.posRadius.w;
    float x = d2 / r2;
    float window = clamp(1.0 - x * x, 0.0, 1.0);
    window *= window;
    float att = window / (d2 + 0.25);
    if (l.dirCos.w > -1.5) {
        float cd = dot(-toLight * inversesqrt(max(d2, 1e-8)), l.dirCos.xyz);
        att *= smoothstep(l.dirCos.w, max(l.params.x, l.dirCos.w + 1e-3), cd);
    }
    return att;
}

// Shadow of spot layer 'layer' at world position P (already offset along the normal), 3x3 PCF.
float SpotShadow(int layer, vec3 P, float ndl) {
    vec4 lp = spotVP[layer] * vec4(P, 1.0);
    if (lp.w <= 0.0) return 1.0;
    vec3 p = vec3(lp.xy / lp.w * 0.5 + 0.5, lp.z / lp.w);
    if (p.z > 1.0 || p.z < 0.0 || p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) return 1.0;
    float bias = 0.0004 + 0.0015 * (1.0 - ndl);
    float texel = 1.0 / float(textureSize(spotShadowMap, 0).x);
    float sum = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            sum += texture(spotShadowMap, vec4(p.xy + vec2(x, y) * texel, float(layer), p.z - bias));
    return sum / 9.0;
}

// Sun visibility from the sharpest cascade that contains P; returns -1 beyond the cascades (use the large sun map there).
float SunCascadeShadow(vec3 P, vec3 N, float ndl) {
    float texel = 1.0 / float(textureSize(spotShadowMap, 0).x);
    for (uint c = 0u; c < lightHead.y; ++c) {
        int layer = 4 + int(c);
        float worldTexel = (c == 0u ? 28.0 : 80.0) * texel;
        vec4 lp = spotVP[layer] * vec4(P + N * (worldTexel * 1.5), 1.0);
        vec3 p = vec3(lp.xy * 0.5 + 0.5, lp.z);
        if (p.z > 1.0 || p.z < 0.0 || any(lessThan(p.xy, vec2(2.0 * texel))) || any(greaterThan(p.xy, vec2(1.0 - 2.0 * texel)))) continue;
        float bias = (0.02 + 0.06 * (1.0 - ndl) + worldTexel * 0.5) / 500.0; // metres over the 500 m depth range
        float sum = 0.0;
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                sum += texture(spotShadowMap, vec4(p.xy + vec2(x, y) * texel, float(layer), p.z - bias));
        return sum / 9.0;
    }
    return -1.0;
}

#endif
