// Test fixture (src/tests/e2e/window_test.cpp): a custom postfx effect with PostEffectDesc_t::sunShadow and every
// texture and parameter slot of its own in use.
//   red    1 where the sun reaches the surface, 0 in its shadow
//   green  the sun's colour (red channel) times how much it travels down
//   blue   the last parameter times the green of texture 3
#include "postfx_common.hlsli"
#include "postfx_sun.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float lit = postSunLit(postWorldPosition(input.uv, sampleDepth(input.uv)));
    float own = postParams[POSTFX_MAX_PARAMS - 2].x * postTexture3.SampleLevel(postTexture3Sampler, input.uv, 0.0).g;
    return postOutput(float4(lit, postSunColor.r * -postSunDirection.y, own, 1.0));
}
#endif
