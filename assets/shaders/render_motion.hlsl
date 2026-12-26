// render.dll: the motion of everything that stands still, for post effects with EPostNeed::kMotion. A full-screen draw over the
// view's motion image; the things that moved themselves are drawn over it (material_fallback.hlsl).
//
// fragment t0  the view's depth image (0..1), point sampling
//          b0  CameraMotion_t
#include "motion_common.hlsli"

struct FullscreenOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
FullscreenOut_t vertex_main(uint id : SV_VertexID) {
    float2 p = float2(float((id << 1) & 2u), float(id & 2u));
    FullscreenOut_t output;
    output.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    output.uv = float2(p.x, 1.0 - p.y);
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
Texture2D<float4> drawnDepth : register(t0, space2);
SamplerState drawnDepthSampler : register(s0, space2);

cbuffer CameraMotion_t : register(b0, space3) {
    float4x4 toPrevious;     // clip position of this frame, as drawn -> of the last frame, without its jitter
    float4x4 skyToPrevious;  // the same for a point infinitely far away: only the turning of the camera
    float4 jitterUv;         // xy: how far this picture was moved
};

float4 fragment_main(FullscreenOut_t input) : SV_Target0 {
    float depth = drawnDepth.SampleLevel(drawnDepthSampler, input.uv, 0.0).r;
    float4 clipPosition = float4(input.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0);
    float4 previous = depth < 1.0 ? mul(toPrevious, clipPosition) : mul(skyToPrevious, clipPosition);
    return float4(motionOf(input.uv - jitterUv.xy, previous), 0.0, 1.0);
}
#endif
