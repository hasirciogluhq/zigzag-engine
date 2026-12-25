// Test shader for lighting.dll (src/tests/e2e/lighting_test.cpp): one depth texture read in one shader both with the
// comparison sampler and as plain depth. The surface is the ground of test_lighting.hlsl, facing +Y.
//   red    the depth stored in the atlas for this point (lightingShadowDepth)
//   green  the depth of this point itself, as the shadow view sees it
//   blue   lightingSunShadow (the comparison)
#ifdef ZIGZAG_FRAGMENT
#include "lighting.hlsli"

struct VertexOut_t {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
};

float4 fragment_main(VertexOut_t input) : SV_Target0 {
    int first = (int)lightingDirectional[0].coneShadow.z;
    float3 uvz = lightingShadowPosition(first, input.world);
    return float4(lightingShadowDepth(uvz.xy), uvz.z, lightingSunShadow(input.world, float3(0.0, 1.0, 0.0)), 1.0);
}
#endif
