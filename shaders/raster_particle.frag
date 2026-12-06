#version 460
#extension GL_GOOGLE_include_directive : require
#include "raster_common.glsl"
#include "raster_env.glsl"
layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in int vKind;
layout(location = 3) flat in float vLife;
layout(location = 0) out vec4 outColor;
float LinearDepth(float d) { vec4 v = env.invProj * vec4(0.0, 0.0, d * 2.0 - 1.0, 1.0); return -v.z / v.w; }
void main() {
    vec2 q = vUV * 2.0 - 1.0;
    float shape;
    if (vKind == 0) shape = exp(-q.x * q.x * 6.0) * smoothstep(1.0, 0.6, abs(q.y));
    else if (vKind == 2) shape = smoothstep(1.0, 0.7, length(q)) * smoothstep(0.3, 0.6, length(q)); // ring
    else shape = smoothstep(1.0, 0.0, length(q));
    if (vKind == 4 || vKind == 5 || vKind == 8) shape *= 0.7 + 0.3 * sin(q.x * 7.0 + q.y * 5.0 + vLife * 10.0);
    float a = vColor.a * shape;
    // Soft particles: fade where they touch geometry.
    float sceneZ = LinearDepth(texture(sceneDepth, gl_FragCoord.xy * env.screen.zw).r);
    float z = LinearDepth(gl_FragCoord.z);
    a *= clamp((sceneZ - z) * (vKind <= 2 ? 8.0 : 1.5), 0.0, 1.0);
    if (a < 0.002) discard;
    vec3 light = frame.skyZenith.rgb * frame.groundAmb.w * 2.0 + frame.sunColorExp.rgb * frame.sunDirInt.w * 0.35;
    vec3 color = vColor.rgb * light;
    if (vKind == 6) color = vColor.rgb * 12.0 * vLife; // sparks glow
    outColor = vec4(color * a, a);                      // premultiplied
}
