// Post processing inputs of the final pass (set 2): the bloom result and the auto exposure state. Include after raster_common.glsl.
// frame.shadowParams.z = bloom intensity, .w = auto exposure on (the exposure multiplier lives in exposureState[0]).
#ifndef RASTER_POST_GLSL
#define RASTER_POST_GLSL
layout(set = 2, binding = 13) uniform sampler2D bloomImage;
layout(std430, set = 2, binding = 14) buffer ExposureData { float exposureState[4]; }; // 0 exposure, 1 average luminance, 2 initialised

vec3 PresentPost(vec3 hdr, vec2 uv) {
    hdr += texture(bloomImage, uv).rgb * frame.shadowParams.z;
    float expo = frame.sunColorExp.w;
    if (frame.shadowParams.w > 0.0) expo *= exposureState[0];
    return pow(ACES(hdr * expo), vec3(1.0 / 2.2));
}
#endif
