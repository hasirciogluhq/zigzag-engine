// Test fixture (src/tests/e2e/postfx_test.cpp): a custom postfx effect with two pre-passes and the view matrices.
//   first   parameter 0 in red
//   second  the first image's red + 0.25, and 1 / its own width in green
//   main    red: the second image's red, green: the eye's x, blue: the second image's green
#include "postfx_common.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_view.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_first(PostVertexOut_t input) : SV_Target0 {
    return float4(postParams[0].x, 0.0, 0.0, 1.0);
}

float4 fragment_second(PostVertexOut_t input) : SV_Target0 {
    return float4(postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0).r + 0.25, postSize.z, 0.0, 1.0);
}

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float2 second = postPass1.SampleLevel(postPass1Sampler, input.uv, 0.0).rg;
    return postOutput(float4(second.r, mul(postInverseView, float4(0.0, 0.0, 0.0, 1.0)).x, second.g, 1.0));
}
#endif
