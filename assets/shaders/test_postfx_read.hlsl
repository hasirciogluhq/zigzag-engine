// Test fixture (src/tests/e2e/postfx_test.cpp): a custom postfx effect that reads two images of other effects, in a
// pre-pass and in its own pass (where they are bound at other slots).
//   red    the picture + the first image
//   green  the first image times 2, through the pre-pass
//   blue   the second image
#include "postfx_common.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_inputs.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_double(PostVertexOut_t input) : SV_Target0 {
    return postRead0.SampleLevel(postRead0Sampler, input.uv, 0.0) * 2.0;
}

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float first = postRead0.SampleLevel(postRead0Sampler, input.uv, 0.0).r;
    float doubled = postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0).r;
    float second = postRead1.SampleLevel(postRead1Sampler, input.uv, 0.0).r;
    return postOutput(float4(sampleInput(input.uv).r + first, doubled, second, 1.0));
}
#endif
