// Test fixture (src/tests/e2e/window_test.cpp): shows what an effect reads of the motion image.
//   parameter 0   0: the motion in pixels    1: the same, read by the compute pre-pass
//                 2: how far it is from the motion worked out here from the depth and the matrices, in pixels
//                 3: the picture as it is
#include "postfx_compute.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_motion.hlsli"
#include "postfx_view.hlsli"

#ifdef POST_ENTRY_compute_motion
POST_IMAGE(postMotion, 0)

[numthreads(8, 8, 1)]
void compute_motion(uint3 id : SV_DispatchThreadID) {
    postTarget[id.xy] = postMotion.Load(int3(id.xy, 0)) + 0.0 * postMotion.SampleLevel(postMotionSampler, postSize.zw, 0.0);
}
#endif

#ifdef ZIGZAG_FRAGMENT
// As docs/postfx.md says: both projections contain the jitter of their own frame.
float2 fromMatrices(float2 uv) {
    float4 clipPosition = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), sampleDepth(uv), 1.0);
    float4 seen = mul(postInverseProjection, clipPosition);
    float4 world = mul(postInverseView, float4(seen.xyz / seen.w, 1.0));
    float4 before = mul(postPreviousProjection, mul(postPreviousView, world));
    float2 previousUv = before.xy / before.w * float2(0.5, -0.5) + 0.5;
    return (uv - postJitter.xy * postSize.zw) - (previousUv - postJitter.zw * postSize.zw);
}

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float2 motion = sampleMotion(input.uv);
    int mode = (int)postParams[0].x;
    if (mode == 0) {
        return postOutput(float4(motion * postSize.xy, 0.0, 1.0));
    }
    if (mode == 1) {
        return postOutput(float4(postPass0.Load(int3(input.position.xy, 0)).rg * postSize.xy, 0.0, 1.0));
    }
    if (mode == 2) {
        return postOutput(float4(abs(motion - fromMatrices(input.uv)) * postSize.xy, sampleDepth(input.uv) < 1.0 ? 1.0 : 0.0, 1.0));
    }
    return postOutput(sampleInput(input.uv));
}
#endif
