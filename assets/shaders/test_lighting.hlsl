// Test shader for lighting.dll (src/tests/e2e/lighting_test.cpp): positions in world space, one flat grey surface
// facing +Y, lit by evaluateLights. Not used by the engine.
//   vertex_main       vertex b0: the view-projection (camera or shadow view)
//   fragment_shadow   depth only (shadow views)
//   fragment_main     with the define TEST_LIT: lighting.hlsli's block and textures (b2, t8, t9..t11)

#ifdef TEST_LIT
#include "lighting.hlsli"
#endif

struct VertexIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
};

struct VertexOut_t {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
cbuffer TestView_t : register(b0, space1) {
    float4x4 testViewProjection;
};

VertexOut_t vertex_main(VertexIn_t input) {
    VertexOut_t output;
    output.position = mul(testViewProjection, float4(input.position, 1.0));
    output.world = input.position;
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
void fragment_shadow() {
}

#ifdef TEST_LIT
float4 fragment_main(VertexOut_t input) : SV_Target0 {
    float3 normal = float3(0.0, 1.0, 0.0);
    float3 view = float3(0.0, 1.0, 0.0);  // the test camera looks straight down
    float3 color = evaluateLights(input.world, normal, view, float3(0.8, 0.8, 0.8), 0.0, 1.0);
    return float4(saturate(color), 1.0);
}
#endif
#endif
