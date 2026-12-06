// Environment composite: ray-marched fog with sun shafts and fog volumes, underwater tint, exposure + ACES + gamma.
// Reads the HDR scene (set 0 binding 4) and the scene depth copy; image rows run from the top.
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
#include "raster_post.glsl"
layout(set = 0, binding = 4) uniform sampler2D hdrImage;
layout(set = 0, binding = 5) uniform sampler2DShadow shadowMap;
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

float IGN(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
float Density(vec3 p) {
    int count = int(env.compParams.z);
    float d = env.fogColorDensity.w * exp(-max(p.y - env.fogParams.y, 0.0) * env.fogParams.x);
    for (int i = 0; i < count; ++i) {
        vec3 inside = min(p - env.fogMin[i].xyz, env.fogMax[i].xyz - p);
        float depth = min(inside.x, min(inside.y, inside.z));
        if (depth > 0.0) d += env.fogMin[i].w * clamp(depth / max(env.fogMax[i].w, 0.01), 0.0, 1.0);
    }
    return d;
}
float SunVisibility(vec3 p) {
    if (env.compParams.y < 0.5) return 1.0;
    vec4 l = frame.lightViewProj * vec4(p, 1.0);
    vec3 s = vec3(l.xy / l.w * 0.5 + 0.5, l.z / l.w);
    if (s.z > 1.0 || any(lessThan(s.xy, vec2(0.0))) || any(greaterThan(s.xy, vec2(1.0)))) return 1.0;
    return texture(shadowMap, vec3(s.xy, s.z - 0.002));
}
void main() {
    vec2 uv = gl_FragCoord.xy * env.screen.zw;
    vec3 hdr = texture(hdrImage, uv).rgb;
    float depth = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
    vec4 wp = frame.invViewProj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth * 2.0 - 1.0, 1.0); // GL NDC (y up)
    vec3 camera = frame.cameraFog.xyz;
    vec3 P = wp.xyz / wp.w;
    vec3 ray = P - camera;
    float dist = depth >= 1.0 ? 1e5 : length(ray);
    vec3 dir = ray / max(length(ray), 1e-4);
    vec3 sunDir = normalize(frame.sunDirInt.xyz), sunColor = frame.sunColorExp.rgb;
    float sunIntensity = frame.sunDirInt.w, ambient = frame.groundAmb.w;
    int steps = int(env.fogParams.w), fogCount = int(env.compParams.z);
    if (env.waterAbsorption.w > 0.5) {
        vec3 T = exp(-env.waterAbsorption.rgb * min(dist, 200.0) * 1.6);
        hdr = hdr * T + env.waterScatter.rgb * (frame.skyZenith.rgb + frame.skyHorizon.rgb) * ambient * 2.2 * (1.0 - T);
    } else {
        // Ray-marched in-scattering with sun shadows (light shafts), then the rest analytically.
        float march = min(dist, env.compParams.x);
        float dt = march / float(steps);
        float t = dt * IGN(gl_FragCoord.xy + fract(env.envGlobal.w * 7.0) * 64.0);
        float mu = dot(dir, sunDir);
        float g = 0.6;
        float phase = (1.0 - g * g) / (4.0 * 3.14159 * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
        vec3 sun = sunColor * sunIntensity * phase * 3.0 * env.fogParams.z;
        vec3 amb = env.fogColorDensity.rgb * (ambient * 0.9 + 0.05);
        vec3 inscatter = vec3(0.0);
        float T = 1.0;
        for (int i = 0; i < steps; ++i) {
            vec3 p = camera + dir * t;
            float d = Density(p);
            if (d > 1e-6) {
                vec3 c = amb;
                for (int k = 0; k < fogCount; ++k) {
                    vec3 inside = min(p - env.fogMin[k].xyz, env.fogMax[k].xyz - p);
                    if (min(inside.x, min(inside.y, inside.z)) > 0.0) c = env.fogVolColor[k].rgb * (ambient * 0.9 + 0.05);
                }
                float st = exp(-d * dt);
                inscatter += T * (c + sun * SunVisibility(p)) * (1.0 - st);
                T *= st;
            }
            t += dt;
        }
        if (dist > march) {
            // Beyond the march: exponential height fog along the remaining path (no shadows).
            vec3 p0 = camera + dir * march;
            float rest = min(dist - march, 20000.0);
            float h0 = max(p0.y - env.fogParams.y, 0.0), k = env.fogParams.x * dir.y;
            float od = abs(k) > 1e-4 ? env.fogColorDensity.w * exp(-h0 * env.fogParams.x) * (1.0 - exp(-k * rest)) / k : env.fogColorDensity.w * exp(-h0 * env.fogParams.x) * rest;
            if (depth >= 1.0) od *= 0.35; // the sky already carries the atmosphere
            float st = exp(-od);
            inscatter += T * (amb + sun) * (1.0 - st);
            T *= st;
        }
        hdr = hdr * T + inscatter;
    }
    vec3 ldr = PresentPost(hdr, uv);
    ldr += (IGN(gl_FragCoord.xy) - 0.5) / 255.0; // dither
    outColor = vec4(ldr, 1.0);
}
