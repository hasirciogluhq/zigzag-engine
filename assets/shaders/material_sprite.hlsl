// Built-in templates `sprite` (fragment_main) and `sprite_lit` (fragment_lit, lit by render2d's 2D lights).
// Vertices are in world space: location 0 float3 position, 1 float2 uv, 2 float4 colour. No object block.
// Depth passes: vertex_main + fragment_depth.
#include "material_common.hlsli"

struct SpriteOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPosition : TEXCOORD0;
    [[vk::location(1)]] float2 uv : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
};

#ifdef ZIGZAG_VERTEX
struct SpriteIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float2 uv : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
};

SpriteOut_t vertex_main(SpriteIn_t input) {
    SpriteOut_t output;
    output.position = mul(viewProjection, float4(input.position, 1.0));
    output.worldPosition = input.position;
    output.uv = input.uv;
    output.color = input.color;
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
// fragment b1
cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 color;        // linear tint
    float alpha_cutoff;  // ZIGZAG_ALPHA_TEST
    float3 unused0;
};

Texture2D<float4> sprite_map : ZIGZAG_MATERIAL_TEXTURE(0);
SamplerState sprite_sampler : ZIGZAG_MATERIAL_SAMPLER(0);

float4 spriteColor(SpriteOut_t input) {
    float4 c = sprite_map.Sample(sprite_sampler, input.uv) * input.color * color;
#ifdef ZIGZAG_ALPHA_TEST
    clip(c.a - alpha_cutoff);
#endif
    return c;
}

float4 fragment_main(SpriteOut_t input) : SV_Target0 {
    return spriteColor(input);
}

void fragment_depth(SpriteOut_t input) {
#ifdef ZIGZAG_ALPHA_TEST
    spriteColor(input);
#endif
}

#ifdef ZIGZAG_SPRITE_LIT
#include "material_light2d.hlsli"

Texture2D<float4> normal_map : ZIGZAG_MATERIAL_TEXTURE(1);
SamplerState normal_sampler : ZIGZAG_MATERIAL_SAMPLER(1);

float4 fragment_lit(SpriteOut_t input) : SV_Target0 {
    float4 c = spriteColor(input);
    float3 n = normalize(normal_map.Sample(normal_sampler, input.uv).xyz * (255.0 / 127.0) - (128.0 / 127.0));
    return float4(c.rgb * evaluateLights2D(input.worldPosition, n), c.a);
}
#endif
#endif
