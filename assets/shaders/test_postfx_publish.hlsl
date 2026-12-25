// Test fixture (src/tests/e2e/postfx_test.cpp): passes of a custom postfx effect that makes images for others.
#include "postfx_common.hlsli"
#include "postfx_passes.hlsli"

#ifdef ZIGZAG_FRAGMENT
// Filled by the pass's setup function, in place of the parameters. Larger than they are.
cbuffer TestBlock_t : register(b1, space3) {
    float4 testBlock[200];
};

float4 fragment_value(PostVertexOut_t input) : SV_Target0 {
    return postParams[0].xxxx;
}

float4 fragment_block(PostVertexOut_t input) : SV_Target0 {
    return testBlock[0] + testBlock[199];
}

float4 fragment_add_one(PostVertexOut_t input) : SV_Target0 {
    return postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0) + 1.0;
}

// The first two images the pass lists.
float4 fragment_pair(PostVertexOut_t input) : SV_Target0 {
    return postOutput(float4(postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0).r,
                             postPass1.SampleLevel(postPass1Sampler, input.uv, 0.0).r, 0.0, 1.0));
}

// The picture's red and the width it is drawn at.
float4 fragment_scene(PostVertexOut_t input) : SV_Target0 {
    return postOutput(float4(sampleInput(input.uv).r, postSize.x, 0.0, 1.0));
}
#endif
