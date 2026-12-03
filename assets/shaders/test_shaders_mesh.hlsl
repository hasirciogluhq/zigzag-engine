// Test fixture for src/tests/e2e/shaders_test.cpp. Not used by the engine.
// vertex_mesh (SKINNED: two more inputs and a bone block), fragment_lit (two blocks, two textures), fragment_unlit.
#include "test_shaders_common.hlsli"

#ifdef ZIGZAG_VERTEX
// vertex slot 1: 64 bytes
cbuffer DrawUniforms_t : register(b1, space1) {
    float4x4 model;
};

struct VertexIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float2 uv : TEXCOORD2;
#ifdef SKINNED
    [[vk::location(3)]] float4 joints : TEXCOORD3;
    [[vk::location(4)]] float4 weights : TEXCOORD4;
#endif
};

#ifdef SKINNED
// vertex slot 2: 8192 bytes
cbuffer BoneUniforms_t : register(b2, space1) {
    float4x4 bones[TEST_MAX_BONES];
};
#endif
#endif

struct MeshOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPosition : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float2 uv : TEXCOORD2;
};

#ifdef ZIGZAG_VERTEX
MeshOut_t vertex_mesh(VertexIn_t input) {
    float4 position = float4(input.position, 1.0);
    float4 normal = float4(input.normal, 0.0);
#ifdef SKINNED
    uint4 j = uint4(input.joints * 255.0 + 0.5);
    float4x4 skin = bones[j.x] * input.weights.x + bones[j.y] * input.weights.y + bones[j.z] * input.weights.z +
                    bones[j.w] * input.weights.w;
    position = mul(skin, position);
    normal = mul(skin, normal);
#endif
    float4 world = mul(model, position);
    MeshOut_t output;
    output.position = mul(viewProjection, world);
    output.worldPosition = world.xyz;
    output.normal = normalize(mul(model, normal).xyz);
    output.uv = input.uv;
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
// fragment slot 1: 48 bytes
cbuffer MaterialUniforms_t : register(b1, space3) {
    float4 baseColor;
    float4 emissive;
    float4 materialParams;
};

Texture2D<float> shadowMap : register(t0, space2);
SamplerState shadowSampler : register(s0, space2);
Texture2D<float4> baseTexture : register(t1, space2);
SamplerState baseSampler : register(s1, space2);

float4 fragment_lit(MeshOut_t input) : SV_Target0 {
    float4 texel = baseTexture.Sample(baseSampler, input.uv);
    float shadow = shadowMap.Sample(shadowSampler, input.uv);
    float ndl = max(dot(normalize(input.normal), normalize(sunDirection.xyz)), 0.0);
    float3 color = baseColor.rgb * texel.rgb * (sunColor.rgb * ndl * shadow + skyColor.rgb * params2.y);
    for (int i = 0; i < min(int(params2.x), TEST_MAX_LIGHTS); ++i) {
        color += lights[i].colorIntensity.rgb / (1.0 + length(lights[i].positionRange.xyz - input.worldPosition));
    }
    return float4(color + emissive.rgb * materialParams.x, baseColor.a * texel.a);
}

float4 fragment_unlit(MeshOut_t input) : SV_Target0 {
    float4 texel = baseTexture.Sample(baseSampler, input.uv);
    return float4(baseColor.rgb * texel.rgb + emissive.rgb, baseColor.a * texel.a);
}
#endif
