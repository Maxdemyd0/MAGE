// Environment data of the Vulkan raster renderer (set 2 of every raster pipeline): weather field, water bodies, sky, fog,
// particles. Include after raster_common.glsl. The block mirrors struct EnvUbo in VulkanRaster.cpp (std140, vec4/mat4 only).
#ifndef RASTER_ENV_GLSL
#define RASTER_ENV_GLSL

struct WaterBody {
    vec4 bounds;      // min xz, max xz
    vec4 levelTurb;   // level, turbidity, flow xy
    vec4 absorption;  // rgb
    vec4 scatter;     // rgb
    vec4 waveA[4];    // direction xy, amplitude, wavelength
    vec4 waveB[4];    // steepness, speed
};

layout(std140, set = 2, binding = 0) uniform EnvData {
    mat4 view;        // OpenGL-convention view / projection (screen-space reflections, depth linearisation)
    mat4 proj;
    mat4 invProj;
    vec4 fieldParams; // origin xy, cell size, cells across (0 = no surface field)
    vec4 envGlobal;   // global wetness, global snow mm, rain 0..1, real time s
    vec4 flags;       // x environment path on, y debug field, z screen space reflections, w underwater
    vec4 wind;        // xyz wind m/s
    vec4 screen;      // width, height, 1/width, 1/height
    vec4 layerColor[16];
    vec4 sunDirStrength;   // sky: towards the sun, sun strength
    vec4 moonDirStrength;  // towards the moon, moon strength
    vec4 sunColorPhase;    // sun colour, moon phase
    vec4 skyA;             // stars, cloud cover, cloud darkness, haze
    vec4 skyB;             // game time, lightning, night brightness
    vec4 cloudOffset;      // xy
    vec4 fogColorDensity;  // rgb fog colour, density
    vec4 fogParams;        // height falloff, base height, volumetric strength, march steps
    vec4 compParams;       // march distance, shadows enabled, fog volume count
    vec4 fogMin[8];        // xyz min, w density
    vec4 fogMax[8];        // xyz max, w edge fade
    vec4 fogVolColor[8];
    vec4 waterAbsorption;  // underwater composite: rgb absorption, w 1 when underwater
    vec4 waterScatter;
    vec4 partA;            // dt, sim time, rain, snow
    vec4 partB;            // capacity, precip count, precip active, spawn count
    vec4 cameraRight;
    vec4 cameraUp;
    WaterBody water[16];
} env;

layout(set = 2, binding = 1) uniform sampler2D fieldTex;   // wetness, puddle mm, snow mm, top height
layout(set = 2, binding = 2) uniform sampler2D sceneColor; // opaque scene copy (water, refraction)
layout(set = 2, binding = 3) uniform sampler2D sceneDepth; // scene depth copy (water, particles, composite)
layout(set = 2, binding = 7) uniform sampler2D ptImage;    // path traced frame (Vulkan display, rows bottom-up)

layout(push_constant) uniform PushConstants {
    uvec4 u; // x kind / body index / mode
    vec4 f;  // x max distance
} pc;

vec4 FieldAt(vec3 p) {
    vec2 uv = (p.xz - env.fieldParams.xy) / (env.fieldParams.z * env.fieldParams.w);
    if (env.fieldParams.w < 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return vec4(env.envGlobal.x, 0.0, env.envGlobal.y, -1e9);
    vec4 v = texture(fieldTex, uv);
    v.w = texelFetch(fieldTex, clamp(ivec2(uv * env.fieldParams.w), ivec2(0), ivec2(env.fieldParams.w) - 1), 0).w;
    return v;
}
float Hash12(vec2 p) { vec3 p3 = fract(vec3(p.xyx) * 0.1031); p3 += dot(p3, p3.yzx + 33.33); return fract((p3.x + p3.y) * p3.z); }
float RippleHeight(vec2 p, float t) {
    float h = 0.0;
    for (int layer = 0; layer < 2; ++layer) {
        vec2 q = p * (layer == 0 ? 2.3 : 3.1) + float(layer) * 17.0;
        vec2 cell = floor(q);
        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
            vec2 c = cell + vec2(x, y);
            vec2 center = c + vec2(Hash12(c), Hash12(c + 7.1));
            float phase = fract(t * 1.3 + Hash12(c + 3.7));
            float d = length(q - center) - phase * 0.9;
            h += sin(clamp(d * 25.0, -6.2832, 6.2832)) * (1.0 - phase) * exp(-d * d * 40.0);
        }
    }
    return h;
}
vec3 RippleNormal(vec2 p, float t, float strength) {
    float e = 0.01, h = RippleHeight(p, t);
    vec2 g = vec2(RippleHeight(p + vec2(e, 0.0), t) - h, RippleHeight(p + vec2(0.0, e), t) - h) / e;
    return normalize(vec3(-g.x * 0.01 * strength, 1.0, -g.y * 0.01 * strength));
}
#ifdef GL_FRAGMENT_SHADER // uses screen-space derivatives
// Wetness, puddles and snow on a surface (the same maths as the OpenGL path).
void ApplyWeather(vec3 pos, vec3 geoN, inout vec3 albedo, inout float roughness, inout float metallic, inout vec3 N) {
    vec4 f = FieldAt(pos);
    float exposed = step(f.w - 0.35, pos.y);
    if (geoN.y < 0.6) { // walls take the weather of the cell in front of them
        vec4 g = FieldAt(pos + vec3(geoN.x, 0.0, geoN.z) * env.fieldParams.z * 0.8);
        exposed = step(g.w - 0.35, pos.y + 0.6);
        f = vec4(g.x * 0.7 * (0.4 + 0.6 * env.envGlobal.z + 0.6 * step(0.5, g.x)), 0.0, 0.0, g.w);
    }
    float up = clamp(geoN.y, 0.0, 1.0);
    float wet = clamp(f.x, 0.0, 1.0) * exposed;
    float puddle = smoothstep(0.4, 2.5, f.y) * exposed * smoothstep(0.85, 0.98, up);
    float snow = smoothstep(0.4, 10.0, f.z) * exposed * smoothstep(0.3, 0.75, up);
    float porosity = (1.0 - metallic) * clamp(roughness * 1.3, 0.25, 1.0);
    albedo *= mix(1.0, 0.42, wet * porosity);
    roughness = mix(roughness, 0.12, wet * 0.8);
    albedo *= mix(1.0, 0.7, puddle);
    roughness = mix(roughness, 0.02, puddle);
    if (puddle > 0.01) {
        float rippleFade = 1.0 - smoothstep(0.015, 0.06, length(fwidth(pos.xz))); // before they alias
        vec3 rn = env.envGlobal.z > 0.01 && rippleFade > 0.0 ? RippleNormal(pos.xz, env.envGlobal.w, env.envGlobal.z * 3.0 * rippleFade) : vec3(0.0, 1.0, 0.0);
        N = normalize(mix(N, rn, puddle));
    }
    albedo = mix(albedo, vec3(0.88, 0.9, 0.94), snow);
    roughness = mix(roughness, 0.75, snow);
    metallic = mix(metallic, 0.0, max(snow, puddle * 0.6));
    if (env.flags.y > 0.5) albedo = mix(vec3(0.6, 0.45, 0.25), vec3(0.05, 0.25, 1.0), wet) + vec3(snow);
}
#endif

#endif
