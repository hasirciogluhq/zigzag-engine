// Test fixture (src/tests/e2e/postfx_test.cpp): images kept from frame to frame.
//   count   last frame's count + parameter 0
//   main    red: this frame's count, green: last frame's, blue: 1 when it is valid
#include "postfx_common.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_inputs.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_count(PostVertexOut_t input) : SV_Target0 {
    return postKept0.SampleLevel(postKept0Sampler, input.uv, 0.0) + postParams[0].x;
}

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    return postOutput(float4(postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0).r,
                             postKept0.SampleLevel(postKept0Sampler, input.uv, 0.0).r, postHistoryValid() ? 1.0 : 0.0, 1.0));
}
#endif
