// Test fixture (src/tests/e2e/postfx_test.cpp): a custom postfx effect, written the way a game writes one.
// Parameters: [0] amount (0 = unchanged, 1 = inverted).
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float3 inverted = 1.0 - saturate(c.rgb);
    return postOutput(float4(lerp(c.rgb, inverted, postParams[0].x), c.a));
}
#endif
