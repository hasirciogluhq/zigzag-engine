// The motion image of a view: where a pixel is on the picture (uv) minus where the same point was one frame ago, both without the
// jitter. Written by render_motion.hlsl (what the camera did) and material_fallback.hlsl (what moved itself), read by post
// effects through "postfx_motion.hlsli".
#ifndef ZIGZAG_MOTION_COMMON_HLSLI
#define ZIGZAG_MOTION_COMMON_HLSLI

float2 motionUv(float4 clipPosition) {
    // A point beside or behind the camera lands far outside of the picture.
    float2 ndc = clipPosition.xy / max(clipPosition.w, 1e-4);
    return ndc * float2(0.5, -0.5) + 0.5;
}

float2 motionOf(float2 uv, float4 previousClipPosition) {
    return clamp(uv - motionUv(previousClipPosition), -2.0, 2.0);
}

#endif
