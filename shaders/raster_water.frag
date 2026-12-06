// Water shading: refraction of the opaque scene copy, absorption, screen-space reflections, sun glint, foam.
// Screen coordinates are image rows from the top (gl_FragCoord); the OpenGL shader used rows from the bottom, so the
// vertical components of every screen-space offset are mirrored.
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vXZ;
layout(location = 0) out vec4 outColor;

float Noise2(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash12(i), Hash12(i + vec2(1, 0)), u.x), mix(Hash12(i + vec2(0, 1)), Hash12(i + vec2(1, 1)), u.x), u.y);
}
vec2 DetailSlope(vec2 p) {
    float e = 0.05;
    float h = Noise2(p) + 0.5 * Noise2(p * 2.1 + 3.0);
    float hx = Noise2(p + vec2(e, 0)) + 0.5 * Noise2((p + vec2(e, 0)) * 2.1 + 3.0);
    float hz = Noise2(p + vec2(0, e)) + 0.5 * Noise2((p + vec2(0, e)) * 2.1 + 3.0);
    return vec2(hx - h, hz - h) / e;
}
vec3 WaterSky(vec3 d) {
    vec3 s = mix(frame.skyHorizon.rgb, frame.skyZenith.rgb, pow(clamp(d.y, 0.0, 1.0), 0.5));
    return s * 1.6 + frame.sunColorExp.rgb * pow(max(dot(d, normalize(frame.sunDirInt.xyz)), 0.0), 600.0) * frame.sunDirInt.w * 6.0;
}
float LinearDepth(float d) {
    vec4 v = env.invProj * vec4(0.0, 0.0, d * 2.0 - 1.0, 1.0);
    return -v.z / v.w;
}
vec3 SSR(vec3 P, vec3 R, out float hit) {
    hit = 0.0;
    vec3 vp = (env.view * vec4(P, 1.0)).xyz, vr = normalize((env.view * vec4(R, 0.0)).xyz);
    float stepLen = 0.6;
    vec3 q = vp;
    for (int i = 0; i < 40; ++i) {
        q += vr * stepLen;
        stepLen *= 1.08;
        vec4 c = env.proj * vec4(q, 1.0);
        if (c.w <= 0.0) break;
        vec2 uv = c.xy / c.w * 0.5 + 0.5;              // OpenGL convention (y up)
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        vec2 img = vec2(uv.x, 1.0 - uv.y);             // image rows from the top
        float sceneZ = LinearDepth(texture(sceneDepth, img).r);
        float dz = -q.z - sceneZ;
        if (dz > 0.0 && dz < stepLen * 2.5 + 0.3) {
            vec2 fade = smoothstep(vec2(0.0), vec2(0.08), uv) * smoothstep(vec2(1.0), vec2(0.92), uv);
            hit = fade.x * fade.y * (1.0 - float(i) / 40.0);
            return texture(sceneColor, img).rgb;
        }
    }
    return vec3(0.0);
}
void main() {
    WaterBody w = env.water[pc.u.x];
    float uTime = env.envGlobal.w, uRain = env.envGlobal.z, uTurbidity = w.levelTurb.y;
    vec2 uFlow = w.levelTurb.zw;
    bool underwater = env.flags.w > 0.5;
    float ambient = frame.groundAmb.w, sunIntensity = frame.sunDirInt.w;
    vec3 sunColor = frame.sunColorExp.rgb, sunDir = normalize(frame.sunDirInt.xyz);

    vec2 flowUV = vXZ - uFlow * uTime;
    vec2 slope = DetailSlope(flowUV * 1.7 + uTime * 0.08) * 0.35 + DetailSlope(flowUV * 0.6 - uTime * 0.05) * 0.25;
    vec3 N = normalize(vNormal + vec3(-slope.x, 0.0, -slope.y) * 0.25);
    float rippleFade = 1.0 - smoothstep(0.02, 0.08, length(fwidth(vWorldPos.xz)));
    if (uRain > 0.01 && rippleFade > 0.0) N = normalize(N + (RippleNormal(vWorldPos.xz, uTime, 6.0) - vec3(0, 1, 0)) * uRain * rippleFade);
    vec3 V = normalize(frame.cameraFog.xyz - vWorldPos);
    if (underwater) N = -N;
    float NdotV = max(dot(N, V), 0.0);
    float F = 0.02 + 0.98 * pow(1.0 - NdotV, 5.0);
    vec2 screen = gl_FragCoord.xy * env.screen.zw;
    float surfaceZ = LinearDepth(gl_FragCoord.z);
    float sceneZ = LinearDepth(texture(sceneDepth, screen).r);
    float thickness = max(sceneZ - surfaceZ, 0.0);
    vec2 offset = vec2(N.x, -N.z) * 0.04 * clamp(thickness, 0.0, 1.0);
    vec2 ruv = screen + offset;
    float refrZ = LinearDepth(texture(sceneDepth, ruv).r);
    if (refrZ < surfaceZ) { ruv = screen; refrZ = sceneZ; }
    vec3 refracted = texture(sceneColor, ruv).rgb;
    float path = underwater ? 0.0 : max(refrZ - surfaceZ, 0.0) * (0.5 + 0.5 * NdotV) * 0.9;
    vec3 T = exp(-w.absorption.rgb * path * (1.0 + 4.0 * uTurbidity));
    vec3 deep = w.scatter.rgb * (frame.skyZenith.rgb + frame.skyHorizon.rgb) * ambient * 2.2;
    vec3 below = refracted * T + deep * (1.0 - T);
    vec3 R = reflect(-V, N);
    R.y = abs(R.y);
    float ssrHit = 0.0;
    vec3 reflected = env.flags.z > 0.5 ? SSR(vWorldPos, R, ssrHit) : vec3(0.0);
    reflected = mix(WaterSky(R), reflected, ssrHit);
    vec3 H = normalize(V + sunDir);
    float spec = pow(max(dot(N, H), 0.0), 900.0) * 30.0 + pow(max(dot(N, H), 0.0), 120.0) * 0.6;
    vec3 color = mix(below, reflected, underwater ? 0.0 : F) + sunColor * sunIntensity * spec * 0.12 * (underwater ? 0.0 : 1.0);
    float foam = (1.0 - smoothstep(0.0, 0.35, thickness)) * smoothstep(0.35, 0.7, Noise2(vXZ * 3.0 + uTime * 0.4));
    color = mix(color, vec3(0.85, 0.9, 0.92) * (ambient * 1.4 + sunIntensity * 0.25), foam * 0.7 * (underwater ? 0.0 : 1.0));
    if (underwater) color = mix(refracted, deep, 0.3) * (0.4 + 0.6 * (1.0 - F));
    outColor = vec4(color, 1.0);
}
