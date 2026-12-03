// postfx.dll: bloom. A chain of half-size targets: prefilter (threshold) -> downsample ... -> upsample back up, each
// level added onto the next larger one -> composite onto the image.
// [0] threshold (brightest channel above it blooms), [1] intensity, [2] radius (upsample filter size in texels),
// [3].x levels in the chain (set by postfx.dll from postfx_quality).
// t0 is the level being read (its size in postSource); the composite reads the image in t0 and level 0 in t2.
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT

// 13 taps (Jimenez, "Next generation post processing in Call of Duty: Advanced Warfare"): no flicker on small
// bright spots.
float3 downsample13(float2 uv, float2 texel) {
    float3 a = sampleInput(uv + texel * float2(-2.0, -2.0)).rgb;
    float3 b = sampleInput(uv + texel * float2(0.0, -2.0)).rgb;
    float3 c = sampleInput(uv + texel * float2(2.0, -2.0)).rgb;
    float3 d = sampleInput(uv + texel * float2(-2.0, 0.0)).rgb;
    float3 e = sampleInput(uv).rgb;
    float3 f = sampleInput(uv + texel * float2(2.0, 0.0)).rgb;
    float3 g = sampleInput(uv + texel * float2(-2.0, 2.0)).rgb;
    float3 h = sampleInput(uv + texel * float2(0.0, 2.0)).rgb;
    float3 i = sampleInput(uv + texel * float2(2.0, 2.0)).rgb;
    float3 j = sampleInput(uv + texel * float2(-1.0, -1.0)).rgb;
    float3 k = sampleInput(uv + texel * float2(1.0, -1.0)).rgb;
    float3 l = sampleInput(uv + texel * float2(-1.0, 1.0)).rgb;
    float3 m = sampleInput(uv + texel * float2(1.0, 1.0)).rgb;
    return e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
}

float4 fragment_prefilter(PostVertexOut_t input) : SV_Target0 {
    float3 c = min(downsample13(input.uv, postSource.zw), 65000.0);
    float brightest = max(c.r, max(c.g, c.b));
    float3 bright = c * (max(brightest - postParams[0].x, 0.0) / max(brightest, 1e-4));
    return float4(bright, 1.0);
}

float4 fragment_downsample(PostVertexOut_t input) : SV_Target0 {
    return float4(downsample13(input.uv, postSource.zw), 1.0);
}

// 3x3 tent; written with additive blending onto the larger level.
float4 fragment_upsample(PostVertexOut_t input) : SV_Target0 {
    float2 d = postSource.zw * max(postParams[2].x, 0.0);
    float2 uv = input.uv;
    float3 sum = sampleInput(uv + float2(-d.x, -d.y)).rgb;
    sum += sampleInput(uv + float2(0.0, -d.y)).rgb * 2.0;
    sum += sampleInput(uv + float2(d.x, -d.y)).rgb;
    sum += sampleInput(uv + float2(-d.x, 0.0)).rgb * 2.0;
    sum += sampleInput(uv).rgb * 4.0;
    sum += sampleInput(uv + float2(d.x, 0.0)).rgb * 2.0;
    sum += sampleInput(uv + float2(-d.x, d.y)).rgb;
    sum += sampleInput(uv + float2(0.0, d.y)).rgb * 2.0;
    sum += sampleInput(uv + float2(d.x, d.y)).rgb;
    return float4(sum / 16.0, 1.0);
}

// Same strength scale as the renderer's old bloom: intensity 0.35 adds 1.4 x the blurred bright part.
float4 fragment_composite(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float3 bloom = postTexture0.SampleLevel(postTexture0Sampler, input.uv, 0.0).rgb / max(postParams[3].x, 1.0);
    return postOutput(float4(c.rgb + bloom * postParams[1].x * 4.0, c.a));
}

#endif
