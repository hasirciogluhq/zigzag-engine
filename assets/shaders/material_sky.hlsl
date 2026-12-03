// Built-in template `sky`: a full-screen triangle (no vertex input, draw(3, 1, 0)) showing lighting.dll's sky in
// the view direction of each pixel (fragment_sky of the old scene shader). Colour pass only.
#include "material_common.hlsli"

struct SkyOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
SkyOut_t vertex_main(uint vertexId : SV_VertexID) {
    float2 p = float2(float((vertexId << 1) & 2u), float(vertexId & 2u));
    SkyOut_t output;
    output.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    output.uv = float2(p.x, 1.0 - p.y);
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
#include "lighting.hlsli"

// fragment b1
cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 tint;  // linear, multiplies the sky
};

float4 fragment_main(SkyOut_t input) : SV_Target0 {
    float2 ndc = float2(input.uv.x * 2.0 - 1.0, 1.0 - input.uv.y * 2.0);
    float4 farP = mul(invViewProjection, float4(ndc, 1.0, 1.0));
    float4 nearP = mul(invViewProjection, float4(ndc, 0.0, 1.0));
    float3 dir = normalize(farP.xyz / farP.w - nearP.xyz / nearP.w);
    return float4(evaluateSky(dir) * tint.rgb, 1.0);
}
#endif
