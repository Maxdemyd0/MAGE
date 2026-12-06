// Environment sky: single-scattering atmosphere, stars, moon with phase, clouds, sun disc (HDR, same maths as the OpenGL path).
#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;

const float PI = 3.14159265;
float Hash(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float Noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = Hash(vec3(i, 1.0)), b = Hash(vec3(i + vec2(1, 0), 1.0)), c = Hash(vec3(i + vec2(0, 1), 1.0)), d = Hash(vec3(i + vec2(1, 1), 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
float Fbm(vec2 p) { float s = 0.0, a = 0.5; for (int i = 0; i < 5; ++i) { s += a * Noise(p); p = p * 2.03 + 11.7; a *= 0.5; } return s; }

vec3 Scatter(vec3 dir, vec3 L, float intensity) {
    const float Re = 6360e3, Ra = 6420e3, Hr = 8000.0, Hm = 1200.0;
    const vec3 bR = vec3(5.8e-6, 13.5e-6, 33.1e-6);
    float bM = 21e-6 * env.skyA.w;
    vec3 o = vec3(0.0, Re + max(frame.cameraFog.y, 1.0), 0.0);
    float b = dot(o, dir), c = dot(o, o) - Ra * Ra, t = -b + sqrt(max(b * b - c, 0.0));
    float ds = t / 10.0, mu = dot(dir, L);
    float pR = 3.0 / (16.0 * PI) * (1.0 + mu * mu);
    float g = 0.76, pM = 3.0 / (8.0 * PI) * ((1.0 - g * g) * (1.0 + mu * mu)) / ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
    vec3 sumR = vec3(0.0), sumM = vec3(0.0);
    float odR = 0.0, odM = 0.0;
    for (int i = 0; i < 10; ++i) {
        vec3 p = o + dir * (ds * (float(i) + 0.5));
        float h = length(p) - Re;
        float hr = exp(-h / Hr) * ds, hm = exp(-h / Hm) * ds;
        odR += hr; odM += hm;
        float bl = dot(p, L), cl = dot(p, p) - Ra * Ra, tl = -bl + sqrt(max(bl * bl - cl, 0.0));
        float dl = tl / 4.0, lR = 0.0, lM = 0.0;
        bool blocked = false;
        for (int j = 0; j < 4; ++j) {
            vec3 q = p + L * (dl * (float(j) + 0.5));
            float hl = length(q) - Re;
            if (hl < 0.0) { blocked = true; break; }
            lR += exp(-hl / Hr) * dl; lM += exp(-hl / Hm) * dl;
        }
        if (blocked) continue;
        vec3 att = exp(-(bR * (odR + lR) + bM * 1.1 * (odM + lM)));
        sumR += att * hr; sumM += att * hm;
    }
    return intensity * (sumR * bR * pR + sumM * bM * pM);
}
vec3 Stars(vec3 dir) {
    float uTime = env.skyB.x;
    float a = uTime * 7.2921e-5; // sidereal rotation
    mat2 r = mat2(cos(a), -sin(a), sin(a), cos(a));
    dir.xy = r * dir.xy;
    vec3 p = dir * 300.0, cell = floor(p);
    float h = Hash(cell);
    if (h < 0.985) return vec3(0.0);
    float d = length(fract(p) - 0.5 - (vec3(Hash(cell + 1.3), Hash(cell + 2.7), Hash(cell + 5.1)) - 0.5) * 0.6);
    float twinkle = 0.7 + 0.3 * sin(uTime * 0.0 + h * 900.0 + uTime * 3.0 * h);
    vec3 tint = mix(vec3(1.0, 0.85, 0.7), vec3(0.75, 0.85, 1.0), Hash(cell + 9.1));
    return tint * smoothstep(0.12, 0.0, d) * (h - 0.985) * 70.0 * twinkle;
}
void main() {
    vec3 uSunDir = normalize(env.sunDirStrength.xyz), uMoonDir = normalize(env.moonDirStrength.xyz), uSunColor = env.sunColorPhase.rgb;
    float uSunStrength = env.sunDirStrength.w, uMoonStrength = env.moonDirStrength.w, uMoonPhase = env.sunColorPhase.w;
    float uStars = env.skyA.x * env.skyB.z, uCloud = env.skyA.y, uCloudDark = env.skyA.z, uLightning = env.skyB.y, uNight = env.skyB.z;
    vec3 uCameraPos = frame.cameraFog.xyz, uSkyZenith = frame.skyZenith.rgb, uSkyHorizon = frame.skyHorizon.rgb;

    vec4 world = frame.invViewProj * vec4(vNdc, 1.0, 1.0);
    vec3 dir = normalize(world.xyz / world.w - uCameraPos);
    vec3 d = normalize(vec3(dir.x, max(dir.y, 0.002), dir.z));
    vec3 sky = Scatter(d, uSunDir, 22.0) * smoothstep(-0.12, 0.02, uSunDir.y);
    sky += Scatter(d, uMoonDir, 22.0 * 2.5e-6 * 400.0) * uMoonStrength;
    sky += vec3(0.0012, 0.0016, 0.003) * uNight; // airglow / light pollution floor
    sky += Stars(dir) * uStars;
    float cm = dot(dir, uMoonDir);
    if (cm > 0.99997) {
        vec3 right = normalize(cross(uMoonDir, vec3(0, 1, 0)) + 1e-5), up = cross(right, uMoonDir);
        vec2 q = vec2(dot(dir, right), dot(dir, up)) / 0.0045;
        float z = sqrt(max(1.0 - dot(q, q), 0.0));
        float lit = smoothstep(-0.05, 0.05, dot(vec3(q, z), vec3(sin(uMoonPhase * 2.0 * PI), 0.0, -cos(uMoonPhase * 2.0 * PI))));
        sky += vec3(0.9, 0.92, 1.0) * lit * 2.5 * (1.0 - 0.9 * uCloud) * smoothstep(-0.02, 0.03, uMoonDir.y);
    }
    vec3 overcast = mix(uSkyHorizon, uSkyZenith, pow(clamp(d.y, 0.0, 1.0), 0.6));
    sky = mix(sky, overcast, pow(uCloud, 1.6));
    float cs = dot(dir, uSunDir);
    sky += uSunColor * smoothstep(0.99995, 0.999985, cs) * 120.0 * uSunStrength * (1.0 - pow(uCloud, 0.6));
    if (dir.y > 0.0) {
        vec3 hit = uCameraPos + dir * ((1800.0 - uCameraPos.y) / dir.y);
        vec2 uv = (hit.xz + env.cloudOffset.xy) / 2600.0;
        float n = Fbm(uv * 3.0);
        float cover = smoothstep(1.0 - uCloud * 0.85 - 0.12, 1.0 - uCloud * 0.85 + 0.25, n);
        float fade = smoothstep(0.0, 0.12, dir.y);
        float light = clamp(dot(uSunDir, vec3(0, 1, 0)) * 0.5 + 0.5, 0.0, 1.0);
        float edge = Fbm(uv * 3.0 + uSunDir.xz * 0.03);
        vec3 sunLit = uSunColor * uSunStrength * (0.6 + 0.8 * clamp(n - edge + 0.5, 0.0, 1.0)) * 0.55;
        vec3 base = mix(vec3(0.75, 0.78, 0.82), vec3(0.22, 0.23, 0.26), uCloudDark) * (uSkyZenith + uSkyHorizon) * 0.9;
        vec3 cloud = base + sunLit * (1.0 - uCloudDark * 0.8) * light + vec3(0.003, 0.004, 0.006) * uMoonStrength * 30.0;
        cloud += vec3(2.0, 2.1, 2.5) * uLightning * (0.5 + n);
        sky = mix(sky, cloud, cover * fade * 0.97);
    }
    sky += vec3(0.6, 0.65, 0.8) * uLightning * 0.4;
    if (dir.y < 0.0) sky = mix(sky, uSkyHorizon * 0.6, smoothstep(0.0, -0.2, dir.y)); // below the horizon
    outColor = vec4(sky, 1.0);
}
